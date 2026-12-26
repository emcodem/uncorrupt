"""GoPro cameras (seen from HERO5 to HERO12, Fusion, Max, Karma) put 16 bytes in front of every sample:
"GP", what it is, its size, its duration. So a file without index still tells exactly what lies where."""
import re
from . import nal

VIDEO, SOUND = (1, 2, 3), 0x0400                         # keyframe, further reference picture, other picture
LABEL = re.compile(rb"GP[\x00-\x0f][\x00-\x0f].{12}", re.S)
CLOCKS = (24000, 25000, 30000, 50000, 60000, 90000, 100000, 120000, 240000)

def samples(d):
    """[(kind, start, end, duration, certain)]; certain: the next label follows directly."""
    def label(p):
        if d[p:p + 2] != b"GP" or p + 16 > len(d) or not LABEL.match(d, p): return None
        n = int.from_bytes(d[p + 4:p + 8], "big"); t = int.from_bytes(d[p + 8:p + 12], "big")
        return (int.from_bytes(d[p + 2:p + 4], "big"), p + 16, p + 16 + n, t) if 0 < n < 1 << 26 and t < 1 << 24 else None
    out, p = [], 0
    while (p := d.find(b"GP", p)) >= 0:
        s = label(p)
        if not s: p += 1; continue
        if s[2] <= len(d) and (s[2] == len(d) or label(s[2])): out.append((*s, True)); p = s[2]; continue
        # bytes were lost, or something else was stored in between: up to the next pair of labels that fits
        q = p + 2
        while (q := d.find(b"GP", q)) >= 0 and not ((x := label(q)) and (x[2] >= len(d) or label(x[2]))): q += 1
        end = q if q >= 0 else len(d)
        out.append((s[0], s[1], min(s[2], end), s[3], False)); p = max(p + 16, end if s[2] > end else s[2])
    return out

class Layout:
    """What the labels say about a file, or falsy if it has none."""
    def __init__(s, d):
        s.all = samples(d) if d.count(b"GP\x00\x03") >= 3 else []; sure = [x for x in s.all if x[4]]
        s.ok = len(sure) >= 8 and sum(x[2] - x[1] for x in s.all) > .6 * len(d)
        v = [x[3] for x in sure if x[0] in VIDEO]; s.step = max(set(v), key=v.count) if v else 0
        s.sound = [x for x in s.all if x[0] == SOUND and x[4]]; s.video = [x for x in s.all if x[0] in VIDEO and x[4]]
        s.telemetry = b"".join(d[a:b] for k, a, b, _, sure in s.all if d[a:a + 4] == b"DEVC" and (sure or 8 + d[a + 5] * int.from_bytes(d[a + 6:a + 8], "big") == b - a))
    def __bool__(s): return s.ok
    def units(s, d, codec):
        """Video units of the labelled pictures; whatever no label accounts for (the first picture has none) is searched as usual."""
        def split(a, b):
            p, got = a, []
            while p + 4 < b and (n := int.from_bytes(d[p:p + 4], "big")) and p + 4 + n <= b: got.append((p, p + 4 + n, d[p + 4:p + 4 + n].rstrip(b"\0"))); p += 4 + n
            fine = not d[p:b].strip(b"\0") and got and all(len(u) > 1 and codec.header_ok[u[0]] and (codec.second_ok is None or codec.second_ok[u[1]]) for _, _, u in got)
            return got if fine else None
        parts = [(a, b, split(a, b)) for _, a, b, _, _ in s.video]
        if sum(g is not None for *_, g in parts) < .5 * len(parts): return []              # the other codec
        out, p = [], 0
        for _, a, b, _, _ in [*(x for x in s.all if x[4]), (0, len(d) + 16, 0, 0, 0)]:
            if a - 16 - p > 64: out += [(x + p, y + p, u) for x, y, u in nal.length_prefixed(d[p:a - 16], codec)]
            p = b
        for a, b, g in parts: out += g if g is not None else [(x + a, y + a, u) for x, y, u in nal.length_prefixed(d[a:b], codec)]
        return sorted(out, key=lambda x: x[0])
    def gaps(s, d, starts):
        """Sound as separate pieces, and how many pictures (by where they start) lie before each."""
        from bisect import bisect_left
        return [d[a:b] for _, a, b, _, _ in s.sound], [bisect_left(starts, a) for _, a, _, _, _ in s.sound]
    def fps(s, rate=48000):
        """Picture rate: labels give the duration in ticks, sound against pictures tells how fast those tick."""
        v, n = s.video, s.sound
        if not s.step or len(n) < 8 or len(v) < 8: return None
        lo, hi = max(v[0][1], n[0][1]), min(v[-1][1], n[-1][1]); nv, na = sum(lo <= x[1] <= hi for x in v), sum(x[3] for x in n if lo <= x[1] <= hi)
        real = nv / max(1, na) * rate; f = min((t / s.step for t in CLOCKS), key=lambda f: abs(f / real - 1))
        return f if abs(f / real - 1) < .08 else None
