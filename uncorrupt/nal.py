"""Find H.264 or HEVC NAL units in arbitrary bytes: start codes, or length-prefixed units mixed with other data."""
from collections import Counter
from bisect import bisect_left
from math import log2
import numpy as np
from .bits import Bits

# nal type -> must nal_ref_idc be zero (True), non-zero (False), or either (None)
TYPES = {1: None, 5: False, 6: True, 7: False, 8: False, 9: True, 10: True, 11: True, 12: True}
PLAIN = {6, 9, 10, 11, 12}

def valid_header(h):
    if h & 0x80 or (h & 31) not in TYPES: return False
    rule = TYPES[h & 31]
    return rule is None or rule == (h >> 5 == 0)

HEADER_OK = np.array([valid_header(h) for h in range(256)])

def slice_start(b):
    """(first_mb, slice_type, pps_id) or None."""
    r = Bits(b[1:24])
    mb, st, pps = r.ue(), r.ue(), r.ue()
    if r.over or mb > 36864 or st > 9 or pps > 255: return None
    if b[0] & 31 == 5 and st % 5 not in (2, 4): return None
    return mb, st, pps

def signature(b):
    """What stays the same between units of one stream."""
    if b[0] & 31 in (1, 5):
        s = slice_start(b)
        return s and (b[0], s[1], s[2], s[0] == 0)
    return (b[0],)

class AVC:
    header_ok = HEADER_OK; aud = 6; sig = staticmethod(signature)
    vcl = staticmethod(lambda h: h & 31 in (1, 5))
    key = staticmethod(lambda h: h & 31 == 5)
    delimiter = staticmethod(lambda h: h & 31 == 9)
    second_ok = None

def hevc_signature(b):
    t = b[0] >> 1
    if t >= 32: return (b[0], b[1])
    r = Bits(b[2:16]); first = r.u(1)
    if 16 <= t < 24: r.u(1)
    pps = r.ue()
    return None if r.over or pps > 63 else (b[0], b[1], pps, bool(first))

class HEVC:
    header_ok = np.array([h & 0x81 == 0 and h >> 1 in {*range(10), *range(16, 22), *range(32, 41)} for h in range(256)])
    second_ok = np.array([1 <= h <= 7 for h in range(256)]); aud = 7; sig = staticmethod(hevc_signature)
    vcl = staticmethod(lambda h: h >> 1 < 32)
    key = staticmethod(lambda h: 16 <= h >> 1 < 24)
    delimiter = staticmethod(lambda h: h >> 1 == 35)

def annexb(data):
    a = np.frombuffer(data, np.uint8)
    p = np.flatnonzero((a[:-3] == 0) & (a[1:-2] == 0) & (a[2:-1] == 1))
    ends = np.append(p[1:], len(data))
    out = []
    for s, e in zip(p.tolist(), ends.tolist()):
        n = data[s + 3:e].rstrip(b"\0")
        if n: out.append((s, e, n))
    return out

def fill(data, units, codec, accept):
    """Second look at the space between known units: take whatever the finished settings can read."""
    a = np.frombuffer(data, np.uint8); n = len(a); out = list(units); p = 0
    z = np.flatnonzero((a[:n - 5] == 0) & codec.header_ok[a[4:n - 1]])
    if codec.second_ok is not None: z = z[codec.second_ok[a[z + 5]]]
    e = z + 4 + (a[z + 1].astype(np.int64) << 16 | a[z + 2].astype(np.int64) << 8 | a[z + 3])
    ok = (e > z + 6) & (e <= n); z, e = z[ok], e[ok]
    for s, t in [(u[0], u[1]) for u in units] + [(n, n)]:
        i = np.searchsorted(z, p)
        while i < len(z) and z[i] < s:
            q, r = int(z[i]), int(e[i]); u = data[q + 4:r].rstrip(b"\0") if r - q > 6 else b""
            if len(u) > 2 and q >= p and r <= s and codec.vcl(u[0]) and codec.sig(u[:40]) and accept(u): out.append((q, r, u)); p = r
            i += 1
        p = max(p, t)
    return sorted(out, key=lambda x: x[0])

def length_prefixed(data, codec=AVC, max_size=8 << 20, drop=None):
    """Best non-overlapping set of [u32 length][NAL] units, by dynamic programming over candidates."""
    a = np.frombuffer(data, np.uint8)
    n = len(a)
    if n < 8: return []
    zero = np.flatnonzero((a[:n - 4] == 0) & codec.header_ok[a[4:]])
    if codec.second_ok is not None: zero = zero[zero + 5 < n]; zero = zero[codec.second_ok[a[zero + 5]]]
    size = (a[zero + 1].astype(np.int64) << 16) | (a[zero + 2].astype(np.int64) << 8) | a[zero + 3]
    ok = (size >= 2) & (size <= max_size) & (zero + 4 + size <= n)
    pos, end = zero[ok], (zero + 4 + size)[ok]
    full = np.flatnonzero(a[1:]) + 1 if (a[end - 1] == 0).any() else None
    last = end.copy()                                      # where the unit's own bytes stop: some cameras pad with zeros
    if full is not None:
        z = np.flatnonzero(a[end - 1] == 0); last[z] = full[np.searchsorted(full, end[z]) - 1] + 1
        follows = np.isin(end, pos) | (end == n) | np.isin(pos, end)      # padding only counts next to other units
        ok = (last == end) | (end - last <= 64) & (last > pos + 6) & follows
        pos, end, last = pos[ok], end[ok], last[ok]
    # 00 00 00 / 00 00 01 / 00 00 02 can never occur inside a unit
    bad = np.flatnonzero((a[:-2] == 0) & (a[1:-1] == 0) & (a[2:] < 3))
    ok = np.searchsorted(bad, pos + 4) == np.searchsorted(bad, np.maximum(last - 2, pos + 4))
    pos, end = pos[ok].tolist(), end[ok].tolist()
    cands = []
    for p, e in zip(pos, end):
        s = codec.sig(data[p + 4:min(e, p + 40)])
        if s and (not codec.delimiter(data[p + 4]) or e - p == codec.aud): cands.append((p, e, s))     # delimiters are 2 bytes
    if drop: cands = [c for c in cands if not drop(data[c[0] + 4:min(c[1], c[0] + 1028)])]
    if not cands: return []
    starts = {p for p, _, _ in cands}; ends = {e for _, e, _ in cands}
    chained = Counter(s for p, e, s in cands if e in starts)
    seen = Counter(s for _, _, s in cands)
    common = seen
    total = sum(chained.values()) + 1
    pps = None
    for _ in range(2):
        best, take = {}, {}
        nxt_score, nxt_pos = 0.0, None
        order = [p for p, _, _ in cands]
        for p, e, s in reversed(cands):
            i = bisect_left(order, e)
            after = best[order[i]] if i < len(order) else 0.0
            w = -8 + 10 * (e in starts) + 14 * min(1, 4 * chained[s] / total) + min(14, 2 * log2(seen[s] or 0.5))
            w += min(400 if e in starts else 40, (e - p) / 4096)                    # skipping it would leave that much unexplained
            if codec.vcl(s[0]) and not s[3]: w += 8 if p in ends and e not in starts else -4     # does not start a picture; the last slice right behind another is no chance match
            # a keyframe using the stream's own pps: rare signature, but ~1 in 2M by chance
            if pps is not None and codec.key(s[0]) and s[3] and s[2] == pps: w += 8 + max(0, min(14, 2 * log2(common[s])) - min(14, 2 * log2(seen[s] or 0.5)))
            # rare picture types of a known stream
            if pps is not None and codec.vcl(s[0]) and not codec.key(s[0]) and s[3] and s[2] == pps and common[s] >= 4: w += 5 + 2 * log2(common[s]) - min(14, 2 * log2(seen[s] or 0.5))
            w -= 0 if codec.vcl(s[0]) or e in starts else 12
            t = w + after
            if t > nxt_score: best[p], take[p] = t, (True, i)
            else: best[p], take[p] = nxt_score, (False, None)
            nxt_score = best[p]
        out, i = [], 0
        while i < len(cands):
            p, e, s = cands[i]
            yes, j = take[p]
            if yes: out.append((p, e, s)); i = j
            else: i += 1
        chained = Counter(s for _, _, s in out)              # second pass: learned signatures
        total = sum(chained.values()) + 1
        seen = chained
        use = Counter(s[2] for _, _, s in out if codec.vcl(s[0]))
        pps = use.most_common(1)[0][0] if use else None
    return [(p, e, data[p + 4:e].rstrip(b"\0")) for p, e, _ in out]
