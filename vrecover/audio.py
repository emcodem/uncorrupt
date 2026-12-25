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

PCM = {"s16le": 2, "s16be": 2, "s24le": 3, "s24be": 3, "f32le": 4, "f32be": 4, "s32le": 4, "s32be": 4}      # bytes per sample

def width(name): return PCM[name.removeprefix("pcm_")]

def pcm16(d, name):
    """Samples as 16 bit; of longer whole numbers the top two bytes."""
    name = name.removeprefix("pcm_"); w = PCM[name]; little = name.endswith("le")
    d = d[:len(d) // w * w]
    if name[0] == "f":
        x = np.nan_to_num(np.frombuffer(d, "<f4" if little else ">f4").astype(np.float64), nan=0, posinf=0, neginf=0)
        return (np.clip(x, -1, 1) * 32767).astype(np.int16)
    a = np.frombuffer(d, np.uint8).reshape(-1, w)
    return (a[:, w - 2:] if little else a[:, :2]).copy().view("<i2" if little else ">i2").ravel().astype(np.int16)

def rough(d, name, ch):
    """Step size between neighbours relative to loudness: well under 1 for sound read the right way, above 1 for anything else."""
    if len(d) < 32 * PCM[name] * ch: return None
    if name[0] == "f":
        f = np.abs(np.frombuffer(d[:len(d) // 4 * 4], "<f4" if name.endswith("le") else ">f4"))
        if not np.isfinite(f).all() or (f > 4).any() or ((f > 0) & (f < 1e-12)).mean() > .01: return None
    if name[0] == "s" and PCM[name] == 4:                # floats and pairs of 16-bit samples also look like slow 32-bit sound
        e = name[-2:]; low = np.frombuffer(d[:len(d) // 4 * 4], "<i2" if e == "le" else ">i2")[0 if e == "le" else 1::2].astype(float)
        if rough(d, "f32" + e, ch) is not None or low.std() > 8 and np.abs(low[ch:] - low[:-ch]).mean() < .7 * np.abs(low - low.mean()).mean(): return None
    x = pcm16(d, name).astype(float); y = x[:len(x) // ch * ch].reshape(-1, ch)
    if len(y) < 32 or y.std() < 8: return None
    step = np.abs(np.diff(y, axis=0)).mean() / (np.abs(y - y.mean(0)).mean() + 1)
    if ch == 1:                                          # two equal channels read as one move only at every second step
        e = np.abs(np.diff(x)); a, b = e[::2].mean(), e[1::2].mean()
        if min(a, b) < .5 * max(a, b): return 1 + step
    return step

def sounds(b):
    """Whether a few bytes read as smooth sound, which coded pictures never do."""
    b = b[:4096]
    return any((r := rough(b[k:], n, c)) is not None and r < .35 for n in ("s16le", "s16be", "s24le", "s24be", "f32le") for c in (1, 2) for k in range(PCM[n]))

def find_pcm(runs):
    """Sample format and channels, by vote over pieces spread through the file."""
    runs = [r for r in runs if len(r) >= 256]            # shorter pieces are headers
    if sum(map(len, runs)) < 4096: return None
    pieces = [r[i:i + 24576] for r in runs[:: max(1, len(runs) // 24)] for i in range(0, len(r), max(24576, len(r) // 240 * 24))][:48]
    best = []
    for name in PCM:
        for ch in (1, 2):
            v = [x for x in (rough(p, name, ch) for p in pieces) if x is not None]
            if len(v) > .3 * len(pieces): best.append((float(np.median(v)), name, ch))
    if not best: return None
    s, name, ch = min(best)
    # sound at low rates is rough even when read right, but still far smoother than read any other way
    other = min((x for x, n, _ in best if n != name), default=9)
    return dict(codec="pcm_" + name, channels=ch, rates=[48000, 44100, 32000, 96000, 22050, 16000, 8000], clean=1 - s, runs=runs) if s < 0.5 or s < .8 and s < .7 * other else None

def interleaved(sizes, aud, look=100):
    """Recorders store each stretch of sound next to its pictures, so sound bytes per picture over the first
    pictures = rate x channels x sample size / frame rate. sizes: sound bytes before each picture.
    Returns ranked (error, rate, fps, channels); damage further on does not matter."""
    out = []
    v = np.array(sizes, float)
    if len(v) < 12: return []
    ends = np.flatnonzero(v > 0)
    if len(ends) < 3: return []
    # whole periods only: from one stretch of sound to the last one within reach
    near = ends[ends < ends[0] + look]; near = near if len(near) > 2 else ends[:3]
    a, b = near[0], near[-1]
    per = v[a:b].sum() / (b - a)
    for c in (1, 2):
        for i, r in enumerate(aud["rates"]):
            for j, f in enumerate(FPS):
                e = abs(log(per / width(aud["codec"]) / c / (r / f)))
                out.append((e + (.02 if c != aud["channels"] else 0) + .0004 * i + .0006 * j, r, f, c, e))
    return sorted(out)

def exact_fps(sizes, aud, rate, fps):
    """30 or 29.97: a thousandth only shows over the whole length, as a staircase of pictures against sound."""
    near = [f for f in FPS if abs(f / fps - 1) < .002]
    if len(near) < 2 or len(sizes) < 60: return fps
    k = 1024 * width(aud["codec"]) * aud["channels"]; total = 0; pts = []
    for i, n in enumerate(sizes):
        if n: pts.append((i, total / k)); total += n
    if len(pts) < 20: return fps
    return next(f for _, _, f in staircase(pts, [rate]) if f in near)

def versions(aud, ranked, limit=4):
    """Ways to play the sound that the file does not rule out, best first: [(rate, channels)]."""
    good = [(x[1], x[3]) for x in ranked if x[4] < .012]
    more = [(r, aud["channels"]) for r in aud["rates"][:3]] if not good else []
    return list(dict.fromkeys(good + more))[:limit]

def rates(samples, pictures, allowed):
    """Samples per picture pins down (sample rate, frame rate) as a pair, assuming equal durations."""
    out = []
    for i, r in enumerate(allowed):
        for j, f in enumerate(FPS):
            e = abs(log(samples / pictures / (r / f)))
            out.append((e + 0.0004 * i + 0.0006 * j, r, f, e))
    return sorted(out)[:4]
