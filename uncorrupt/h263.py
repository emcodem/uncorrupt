"""H.263 (phones of the early 2000s). Every picture states its own size, so only the ends of the pictures and the clock are open."""
import re
from collections import Counter
from . import mpeg4
from .bits import Bits

START = re.compile(rb"\x00\x00[\x80-\x83]")
SIZE = {1: (128, 96), 2: (176, 144), 3: (352, 288), 4: (704, 576), 5: (1408, 1152)}

class Config:
    fmt = codec = "h263"
    def __init__(c, width, height): c.width, c.height, c.sure = width, height, True
    def headers(c): return b""

def head(b):
    """(type, clock, size or None if it is only given now and then) from a picture header; None if not legal"""
    r = Bits(b[:24]); r.u(22); tr = r.u(8)
    if r.u(2) != 2: return None
    r.u(3); f = r.u(3)
    if f in SIZE:
        t = r.u(1); r.u(4)
        return (t, tr, SIZE[f]) if r.u(5) else None
    if f != 7: return None
    full = r.u(3); size = None; f = 0
    if full > 1: return None
    if full:
        f = r.u(3); r.u(11)
        if r.u(4) != 8 or f not in (*SIZE, 6): return None
        size = SIZE.get(f)
    t = r.u(3); r.u(3)
    if r.u(3) != 1 or t > 1: return None
    r.u(1)
    if f == 6:
        r.u(4); w = r.u(9)
        if not r.u(1): return None
        size = (w + 1) * 4, r.u(9) * 4
    return t, tr, size

def solve(d, note=print):
    """Same result as mpeg4.solve: settings, places of the pictures, their headers."""
    at = [(m.start(), h) for m in START.finditer(d) if (h := head(d[m.start():m.start() + 24]))]
    sizes = Counter(h[2] for _, h in at if h[2]).most_common(1)
    if len(at) < 5 or not sizes: return None
    size = sizes[0][0]; at = [(p, h) for p, h in at if h[2] in (size, None)]
    if len(at) < 5: return None
    vs = [(p, e, p) for (p, _), e in zip(at, [p for p, _ in at[1:]] + [len(d)])]; cfg = Config(*size)
    n = min(len(vs), 60); clean = mpeg4.check(cfg, [d[a:b] for a, b, _ in vs[:n]])[0]
    note(f"H.263 {size[0]}x{size[1]}: {clean} of {n} pictures clean")
    return (cfg, vs, [(h[0], 0, h[1], 1) for _, h in at], None) if clean >= .5 * n or len(at) >= 20 and len(at) > .8 * len(START.findall(d)) else None      # that many equal headers are proof enough, however damaged the rest

def times(d, vs, hs, res=None):
    """The clock counts 1/29.97 s and starts over after 256."""
    out, t = [], 0
    for i, h in enumerate(hs):
        if i: t += ((h[2] - hs[i - 1][2]) % 256 or 1)
        out.append(t * 1001 / 30000)
    return out
