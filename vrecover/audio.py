"""Audio without headers: raw AAC (no ADTS) and PCM, plus working out rate and frame rate together."""
import re
from collections import Counter
from math import log
import av, av.logging
import numpy as np

NONZERO = re.compile(rb"[^\0]")
RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000]
FAMILIES = [(48000, 44100), (32000,), (24000, 22050), (16000, 12000, 11025), (96000, 88200), (64000,), (8000,)]
FPS = [30, 25, 24, 60, 50, 30000 / 1001, 24000 / 1001, 60000 / 1001, 15, 20, 12]

class Aac:
    """Raw AAC decoder that can also tell where a frame ends."""
    def __init__(s, rate, ch):
        s.c = av.CodecContext.create("aac", "r"); s.c.thread_count = 1
        s.c.extradata = ((2 << 11) | (RATES.index(rate) << 7) | (ch << 3)).to_bytes(2, "big")
    def feed(s, b):
        """(decoded frames, frames that came out before any error, clean)"""
        n = s.c.frame_num
        with av.logging.Capture(True) as logs:
            try: f = s.c.decode(av.Packet(b)); return f, len(f), bool(f) and not logs
            except av.error.FFmpegError:
                k = s.c.frame_num - n; s.c.flush_buffers(); return [], k, False
    def length(s, d, p):
        """Exact size of the frame at p, or 0."""
        hi = min(len(d) - p, 2048)
        if hi < 6 or not s.feed(d[p:p + hi])[1]: return 0
        lo = 5
        while hi - lo > 1:
            m = (lo + hi) // 2
            if s.feed(d[p:p + m])[1]: hi = m
            else: lo = m
        return hi
    def walk(s, d, lead):
        """Frames inside a gap that also holds other things. Returns [(start, end)]."""
        out, p = [], 0
        while p < len(d) - 5:
            if d[p] == 0 and d[p:p + 6] == bytes(6):           # empty space, not sound
                m = NONZERO.search(d, p); p = max(p + 1, m.start() - 2) if m else len(d); continue
            q, run = p, []
            while d[q:q + 1] and d[q] in lead and (n := s.length(d, q)): run.append((q, q + n)); q += n
            # one long frame that ends exactly on its end marker is proof enough; short ones need company
            if len(run) >= 3 or run and (sum(b - a for a, b in run) >= 100 or run[0][0] == 0 or out and run[0][0] - out[-1][1] <= 4 or q == len(d)): out += run; p = q
            else:
                p += 1
                p = min((x for x in (d.find(bytes((b,)), p) for b in lead) if x >= 0), default=len(d))
        return out

def split_aac(gap, dec, lead, whole=True):
    if whole and len(gap) < 1 << 20:
        f, n, clean = dec.feed(gap)
        if clean: return [gap], n
    w = dec.walk(gap, lead)
    return [gap[a:b] for a, b in w], len(w)

def find_aac(gaps):
    """Raw AAC frames chain exactly, so only the right table family gets through whole gaps."""
    use = [g for g in gaps if len(g) >= 6]
    if not use: return None
    # mono frames start with 0x00/01, stereo with 0x20/21; other data may come first in a gap
    first = Counter(g[0] & 0xfe for g in use)
    best = None
    for ch, b in sorted(((1, 0), (2, 0x20)), key=lambda x: -first[x[1]]):
        lead = {b, b | 1}
        test = [g[:12000] for g in sorted(use, key=lambda g: g[0] not in lead)[:40]]
        if len(use) < 4:                                 # one large piece may start with something else entirely
            test = [max((g[i:i + 12000] for i in range(k, len(g), step)), key=lambda x: sum(len(y) for y in split_aac(x, Aac(48000, ch), lead)[0])) for g in use for step in [max(12000, len(g) // 30)] for k in [0]]
        size, res = sum(map(len, test)), []
        for i, f in enumerate(FAMILIES):
            dec = Aac(f[0], ch)
            res.append((sum(len(x) for g in test for x in split_aac(g, dec, lead)[0]), -i, f))
        if best is None or max(res)[0] / size > best[0]: best = max(res)[0] / size, ch, lead, res
        if best[0] > .8: break
    share, ch, lead, res = best
    if share < .2: return None
    got, _, fam = max(res)
    dec, runs, counts = Aac(fam[0], ch), [], []
    for g in gaps:
        r, n = split_aac(g, dec, lead) if len(g) >= 6 else ([], 0)
        runs += r; counts.append(n)
    return dict(codec="aac", channels=ch, rates=[r for c, _, f in res if c >= .98 * got for r in f],
                clean=sum(map(len, runs)) / max(1, sum(map(len, gaps))), runs=runs, counts=counts)

def aac(runs, rate, ch):
    dec = Aac(rate, ch)
    out = []
    for r in runs:
        for f in dec.feed(r)[0]:
            x = f.to_ndarray()                           # damaged frames can claim another channel count
            out.append(x if len(x) == ch else np.repeat(x[:1], ch, 0))
    return out

def staircase(points, allowed):
    """Writers add sound whenever it falls behind the picture, so (pictures, audio frames) is a digital line
    whose slope is known far more precisely than a ratio of totals. Returns ranked (spread, rate, fps)."""
    x, y = np.array(points, float)[10 if len(points) > 60 else 0:].T      # recorders stumble at the start
    out = []
    for i, r in enumerate(allowed):
        for j, f in enumerate(FPS):
            e = y - x * r / f / 1024
            step = np.abs(np.diff(e))
            cuts = np.flatnonzero(step > max(1.2, 1.5 * np.percentile(step, 95))) + 1     # lost data or a recorder hiccup
            seg = [q for q in np.split(e, cuts) if len(q) > 20] or [e]
            w = np.array([len(q) for q in seg], float)
            spread = float((w * [np.ptp(q) for q in seg]).sum() / w.sum())
            out.append((spread + .02 * i + (.05 if f % 1 else 0) + .02 * (j > 2), r, f))
    return sorted(out)

def roughly(points, allowed):
    """Phones let the frame rate wander, so no exact line fits: the common pair nearest to the average slope."""
    x, y = np.array(points, float).T
    slope = np.polyfit(x, y, 1)[0] * 1024 if len(x) > 8 else 0
    if slope <= 0: return None
    return min(((abs(log(slope / (r / f))) + .01 * i, r, f) for i, r in enumerate(allowed[:2]) for f in (30, 60, 25, 50, 24, 120, 240)), key=lambda q: q[0])

def pcm16(d, name):
    """Samples as 16 bit; of 24-bit sound the top two bytes."""
    if "24" in name:
        a = np.frombuffer(d[:len(d) // 3 * 3], np.uint8).reshape(-1, 3)
        return (a[:, 1:] if name.endswith("le") else a[:, :2]).copy().view("<i2" if name.endswith("le") else ">i2").ravel().astype(np.int16)
    return np.frombuffer(d[:len(d) // 2 * 2], "<i2" if name.endswith("le") else ">i2").astype(np.int16)

def find_pcm(runs):
    d = max(runs, key=len, default=b"")
    d = d[:1 << 18]
    if len(d) < 4096: return None
    best = []
    for name, width, dt in (("s16le", 2, "<i2"), ("s16be", 2, ">i2"), ("s24le", 3, None), ("s24be", 3, None)):
        x = pcm16(d[:len(d) // 48 * 48], name).astype(float)
        for ch in (1, 2):
            y = x.reshape(-1, ch)
            if y.std() < 8: continue
            best.append((np.abs(np.diff(y, axis=0)).mean() / (np.abs(y - y.mean(0)).mean() + 1), name, ch))
    if not best: return None
    s, name, ch = min(best)
    return dict(codec="pcm_" + name, channels=ch, rates=[48000, 44100, 32000, 96000], clean=1 - s, runs=runs) if s < 0.5 else None

def rates(samples, pictures, allowed):
    """Samples per picture pins down (sample rate, frame rate) as a pair, assuming equal durations."""
    out = []
    for i, r in enumerate(allowed):
        for j, f in enumerate(FPS):
            e = abs(log(samples / pictures / (r / f)))
            out.append((e + 0.0004 * i + 0.0006 * j, r, f, e))
    return sorted(out)[:4]
