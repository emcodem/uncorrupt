"""Work out the H.264 parameter-set fields that shape slice headers, from the slice headers alone.

Every hypothesis is scored in bits: how much better does it predict the header bits than chance?
"""
import re
from collections import Counter
from itertools import product
from math import log2, gcd
from . import nal
from .bits import Bits
from .h264 import Config

FAIL = -12.0      # the bits are illegal
GAP = -3.5        # legal but unexpected: pictures may simply be missing here
PROOF = 20        # what a seldom used parameter set id needs, about one in a million by chance

class Slice:
    __slots__ = ("raw", "ref", "idr", "first_mb", "type", "pps", "pos", "bits", "n")
    def __init__(s, unit):
        head = unit[:96].replace(b"\0\0\3", b"\0\0")
        s.raw, s.ref, s.idr = unit, unit[0] >> 5, unit[0] & 31 == 5
        r = Bits(head[1:])
        s.first_mb, t, s.pps = r.ue(), r.ue(), r.ue()
        s.type = "PBIpi"[t % 5]
        s.pos, s.bits, s.n = r.p, r.v, r.n
    def reader(s):
        r = Bits(b""); r.v, r.n, r.p = s.bits, s.n, s.pos
        return r

def entropy_gain(vals, width):
    n = len(vals)
    c = Counter(vals)
    h = -sum(k * log2(k / n) for k in c.values())
    return n * width - h - len(c) * width

def counters(slices, limit=240):
    """Rank (log2_frame_num, frame_mbs_only, poc_type, log2_poc)."""
    pics = [s for s in slices if s.first_mb == 0][:limit]
    res = []
    for fnw, prog in product(range(4, 17), (1, 0)):
        score, prev, states = 0.0, None, []
        for s in pics:
            r = s.reader()
            fn = r.u(fnw)
            field = 0 if prog else r.u(1) and 1 + r.u(1)
            if s.idr: want = (0,); r.ue()
            elif prev is None: want = (fn,)
            else: want = ((prev + 1) % (1 << fnw),) + ((prev,) if field else ())
            score += fnw if fn in want else GAP if fn != prev or field else FAIL      # a frame never repeats the number of a reference
            if fn not in want and not s.ref: prev = (fn - 1) % (1 << fnw)              # one lost reference is one gap, not one per picture
            if not prog: score -= 1
            if s.ref: prev = fn
            states.append((s, r.p))
        res.append((score, dict(log2_frame_num=fnw, frame_mbs_only=prog, poc_type=2, log2_poc=4)))
        for pw in range(4, 17):
            deltas, last, steps, sc = [], 0, 0, score
            for s, p in states:
                r = s.reader(); r.p = p
                v = r.u(pw)
                if s.idr: last = 0; sc += 4 if v == 0 else -4
                d = (v - last + (1 << pw - 1)) % (1 << pw) - (1 << pw - 1)
                if abs(d) > 40 or (d == 0 and not s.idr and prog): sc += FAIL   # reordered too far, or a repeated time
                deltas.append(d); steps = gcd(steps, d); last = v
            sc += entropy_gain(deltas, pw)
            sc += {0: -20 if len(pics) > 3 else 0, 1: 0, 2: 8}.get(steps, -30)
            res.append((sc, dict(log2_frame_num=fnw, frame_mbs_only=prog, poc_type=0, log2_poc=pw)))
    return sorted(res, key=lambda x: -x[0])

def _tail(s, k, cabac, wp, wb, dbc, n0, n1):
    """Parse the rest of a slice header. Returns (bits proven, {field: (value, bits used)}) or None if illegal."""
    r = s.reader()
    f = {}
    def rec(name, read, *a):
        p = r.p; v = read(*a); f[name] = (v, r.p - p); return v
    r.u(k["log2_frame_num"])
    field = not k["frame_mbs_only"] and r.u(1)
    if field: r.u(1)
    if s.idr: r.ue()
    if k["poc_type"] == 0: r.u(k["log2_poc"])
    if k.get("poc_delta") and not field and k["poc_type"] == 0: r.se()      # only known from a reference file
    t = s.type
    if t == "B": rec("direct", r.u, 1)
    if t in "PB":
        if rec("override", r.u, 1):
            n0 = rec("n0", r.ue) + 1
            if t == "B": n1 = rec("n1", r.ue) + 1
            if n0 > 32 or n1 > 32: return None
        for l in range(1 + (t == "B")):
            if rec(f"reorder{l}", r.u, 1):
                for _ in range(34):
                    op = r.ue()
                    if op == 3: break
                    if op > 2 or r.over: return None
                    r.ue()
                else: return None
        if (t == "P" and wp) or (t == "B" and wb):
            if rec("wluma", r.ue) > 7 or rec("wchroma", r.ue) > 7: return None
            for l, n in enumerate((n0, n1)[:1 + (t == "B")]):
                for i in range(n):
                    for m in (2, 4):
                        if rec(f"w{l}.{m}", r.u, 1):
                            for _ in range(m // 2 if m == 2 else 2):
                                if abs(r.se()) > 128 or abs(r.se()) > 128: return None
    if s.ref:
        if s.idr: rec("idrmark", r.u, 2)
        elif rec("mmco", r.u, 1):
            for _ in range(35):
                op = r.ue()
                if op == 0: break
                if op > 6 or r.over: return None
                if op != 5: r.ue()
                if op == 3: r.ue()
            else: return None
    if cabac and t != "I" and rec("cabac_idc", r.ue) > 2: return None
    p = r.p
    q = r.se()
    if abs(q) > 51: return None
    f["qp"] = (q, r.p - p)
    if dbc:
        d = rec("deblock", r.ue)
        if d > 2: return None
        if d != 1 and (abs(rec("alpha", r.se)) > 6 or abs(rec("beta", r.se)) > 6): return None
    if r.over: return None
    if cabac:
        pad = -r.p % 8
        if r.u(pad) != (1 << pad) - 1: return None
        return pad, f
    return 0, f

def _score(ss, k, *a):
    """Bits explained over all slices of one type: proven padding plus predictable fields."""
    from collections import defaultdict
    score, fields = 0.0, defaultdict(list)
    for s in ss:
        r = _tail(s, k, *a)
        if r is None: score += FAIL; continue
        score += r[0]
        for name, v in r[1].items(): fields[name].append(v)
    for vs in fields.values():
        n, c = len(vs), Counter(v for v, _ in vs)
        used = sum(b for _, b in vs)
        h = -sum(m * log2(m / n) for m in c.values())
        score += used - h - sum(1 + 2 * log2(1 + abs(v)) for v in c)
    return score

def tails(slices, k, limit=240):
    """Rank the picture-parameter fields visible in slice headers, given the counters."""
    by = {t: [s for s in slices[:limit] if s.type == t] for t in "IPB"}
    opts = []
    for cabac, dbc in product((1, 0), (1, 0)):
        i = _score(by["I"], k, cabac, 0, 0, dbc, 1, 1)
        ps = [(_score(by["P"], k, cabac, 0, 0, dbc, 1, 1), dict(weighted_pred=0))]
        if by["P"]: ps += [(_score(by["P"], k, cabac, 1, 0, dbc, n, 1) - 1, dict(weighted_pred=1, nref0=n)) for n in range(1, 7)]
        bs = [(_score(by["B"], k, cabac, 0, 0, dbc, 1, 1), dict(weighted_bipred=0))]
        if by["B"]: bs += [(_score(by["B"], k, cabac, 0, 1, dbc, n, m) - 1, dict(weighted_bipred=1, nref1=m)) for n in range(1, 5) for m in (1, 2)]
        p, b = max(ps, key=lambda x: x[0]), max(bs, key=lambda x: x[0])
        opts.append((i + p[0] + b[0], dict(cabac=cabac, deblock_ctl=dbc) | p[1] | b[1]))
    return sorted(opts, key=lambda x: -x[0])

def consistent(pics, cfg):
    """Drop chance matches: illegal headers, or odd pictures without which the counters run more smoothly."""
    k = cfg.__dict__; m = 1 << cfg.log2_frame_num
    ss = [Slice(p[0]) for p in pics]
    kind = Counter((s.raw[0], s.type, s.pps) for s in ss)
    fn = []
    for s in ss: r = s.reader(); fn.append(r.u(cfg.log2_frame_num))
    out = []; prev = None
    for i, s in enumerate(ss):
        if _tail(s, k, cfg.cabac, cfg.weighted_pred, cfg.weighted_bipred == 1, cfg.deblock_ctl, cfg.nref0, cfg.nref1) is None: continue
        rare = kind[s.raw[0], s.type, s.pps] <= max(2, len(ss) // 100)
        if rare and not s.idr and prev is not None and i + 1 < len(ss):
            fits = lambda a, b: b == 0 or (b - a) % m <= 1
            if not fits(prev, fn[i]) and fits(prev, fn[i + 1]): continue
        out.append(pics[i]); prev = fn[i] if s.ref else prev
    return out

def readable(u, cfg):
    """Could this be a slice of the solved stream? For units the scanner was not sure about."""
    if len(u) < 6 or u[-1] == 0 or re.search(rb"\0\0[\0-\2]", u) or nal.slice_start(u) is None: return False
    s = Slice(u)
    return s.pps in (cfg.pps_id, *cfg.more_pps) and _tail(s, cfg.__dict__, cfg.cabac, cfg.weighted_pred, cfg.weighted_bipred == 1, cfg.deblock_ctl, cfg.nref0, cfg.nref1) is not None

def missing(before, after, cfg):
    """Of the units added in a second look, keep those that close a jump in the frame counter."""
    old = {id(u[2]) for u in before}; m = 1 << cfg.log2_frame_num
    def num(u): s = Slice(u); return s, s.reader().u(cfg.log2_frame_num)
    seq = [(e, *num(e[2])) for e in after if e[2][0] & 31 in (1, 5)]; drop = set(); last = None
    for i, (e, s, n) in enumerate(seq):
        if id(e[2]) not in old:
            nxt = next(((t, k) for f, t, k in seq[i + 1:] if id(f[2]) in old), None)
            step = lambda t, k, prev: 0 if t.idr else (k - prev) % m
            if s.first_mb: fits = last is not None and n == last      # a further slice of the picture before
            elif last is None or nxt is None: fits = s.idr
            else: fits = step(*nxt, last) > 1 and (s.idr or 0 < (n - last) % m < step(*nxt, last)) or s.idr and nxt[1] <= 1 and not nxt[0].idr and (nxt[1] - last) % m > 1
            if not fits: drop.add(id(e)); continue
        if s.ref: last = n
    return [e for e in after if id(e) not in drop]

def _varied(cs):
    return cs[:12] + [c for c in cs[12:] if c[1]['poc_type'] == 2][:3]

def rare_ids(slices, cfg, ids):
    """Those of the seldom used ids that are no chance matches: together their slices must prove PROOF bits, by
    padding, by counters that go on from the picture before, and by repeating the counters of the slice before."""
    k = cfg.__dict__; m = 1 << cfg.log2_frame_num; bits = Counter(); last = prev = None
    for s in slices:
        r = s.reader(); fn = r.u(cfg.log2_frame_num)
        if not cfg.frame_mbs_only and r.u(1): r.u(1)
        if s.idr: r.ue()
        now = s.raw[0], s.type, s.pps, fn, r.u(cfg.log2_poc) if cfg.poc_type == 0 else 0
        if s.pps in ids:
            t = _tail(s, k, cfg.cabac, cfg.weighted_pred, cfg.weighted_bipred == 1, cfg.deblock_ctl, cfg.nref0, cfg.nref1)
            if s.first_mb: fits, gain = now == last, cfg.log2_frame_num + (cfg.log2_poc if cfg.poc_type == 0 else 0)
            else: fits, gain = fn == 0 if s.idr else prev is not None and (fn - prev) % m <= 1, cfg.log2_frame_num - (not s.idr)
            bits[s.pps] += t[0] + gain if t and fits else FAIL
        last = now
        if s.ref: prev = fn
    return tuple(sorted(i for i in ids if bits[i] >= PROOF))

def infer(slices, keep=6):
    """Ranked list of (score, Config) with everything the headers can tell."""
    out = []; ids = Counter(s.pps for s in slices); more = tuple(sorted(i for i, n in ids.items() if i != slices[0].pps and n >= max(3, .05 * len(slices))))[:8]
    for cs, ck in _varied(counters(slices)):
        for ts, tk in tails(slices, ck)[:4]:
            out.append((cs + ts, Config(**ck, **tk, pps_id=slices[0].pps, more_pps=more)))
    out.sort(key=lambda x: -x[0])
    if out and (rare := rare_ids(slices, out[0][1], ids.keys() - {slices[0].pps, *more})): out = [(s, c.with_(more_pps=(more + rare)[:8])) for s, c in out]
    # the POC type is the weakest inference, so always offer both to the decoder
    top = out[:keep]
    if top:
        other = [x for x in out if x[1].poc_type != top[0][1].poc_type and x[1].frame_mbs_only == 1][:2]
        top += [x for x in other if x not in top]
    return top
