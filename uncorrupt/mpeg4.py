"""MPEG-4 Part 2 (older cameras and phones, DivX, Xvid) without its header.
Pictures start with 00 00 01 B6. Missing are the size, the width of the time field and a few switches."""
import fractions, os, re
from collections import Counter
import av, av.logging
import numpy as np
from .bits import Bits
from .h264 import BitWriter
from .hevc import COMMON

START = re.compile(rb"\x00\x00\x01[\xb6\xb3]")
CROP = {(864, 480): (854, 480), (1920, 1088): (1920, 1080), (640, 368): (640, 360), (432, 240): (426, 240), (960, 544): (960, 540), (320, 192): (320, 180), (160, 128): (160, 120)}

def vops(d):
    """[(start, end)] of each picture with its group header; the end still includes whatever follows."""
    at = [m.start() for m in START.finditer(d)]; out = []; i = 0
    while i < len(at):
        p = at[i]
        if d[p + 3] == 0xB3:
            if i + 1 >= len(at) or at[i + 1] - p > 12: i += 1; continue
            i += 1
        e = at[i + 1] if i + 1 < len(at) else len(d)
        if e - at[i] > 6: out.append((p, e, at[i]))
        i += 1
    return out

def head(d, p, n, inter=0):
    """(type, whole seconds, ticks, coded) of the picture whose start code is at p, for a time field of n bits; None if not legal"""
    r = Bits(d[p + 4:p + 24]); t = r.u(2); s = 0
    if t > 2: return None
    while r.u(1):
        s += 1
        if s > 10: return None
    if not r.u(1): return None
    k = r.u(n)
    if not r.u(1): return None
    if not r.u(1): return t, s, k, 0
    if t == 1: r.u(1)
    r.u(3); r.u(2 * inter)
    if not r.u(5): return None
    if t and not r.u(3) or t == 2 and not r.u(3): return None
    return t, s, k, 1

class Config:
    fmt, codec = "m4v", "mpeg4"
    def __init__(c, **k):
        c.width = c.height = 0; c.bits = 5; c.inter = c.mpeg_quant = c.qpel = 0; c.res = 25; c.resync = 1; c.low_delay = 1
        c.__dict__.update(k)
    def with_(c, **k): return Config(**(c.__dict__ | k))
    def headers(c):
        w = BitWriter(); w.u(1, 0); w.u(8, 17 if c.qpel or c.inter or not c.low_delay else 1); w.u(1, 1); w.u(4, 2); w.u(3, 1); w.u(4, 1)
        w.u(1, 1); w.u(2, 1); w.u(1, c.low_delay); w.u(1, 0); w.u(2, 0); w.u(1, 1); w.u(16, c.res); w.u(1, 1); w.u(1, 0)
        w.u(1, 1); w.u(13, c.width); w.u(1, 1); w.u(13, c.height); w.u(1, 1); w.u(1, c.inter); w.u(1, 1); w.u(2, 0); w.u(1, 0)
        w.u(1, c.mpeg_quant)
        if c.mpeg_quant: w.u(2, 0)
        w.u(1, c.qpel); w.u(1, 1); w.u(1, 1 - c.resync); w.u(1, 0); w.u(1, 0); w.u(1, 0); w.u(1, 0)
        b = w.b + [0]; b += [1] * (-len(b) % 8)              # stuffing of this format: a zero, then ones
        return b"\0\0\1\0\0\0\1\x20" + bytes(int("".join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))

BAD = re.compile(r"slice end not|Error at MB: (\d+)|concealing (\d+) DC|error|invalid|damaged|illegal|overflow|marker|junk bits", re.I)

class Decoder:
    def __init__(s, cfg, strict=False):
        s.c = av.CodecContext.create(cfg.codec, "r"); s.c.thread_count = 1
        if strict: s.c.options = {"bug": "0"}                 # or it silently accepts leftovers from encoders it takes for sloppy
        if cfg.headers(): s.c.extradata = cfg.headers()
    def feed(s, b):
        """(pictures, complaints)"""
        with av.logging.Capture(True) as logs:
            try: f = s.c.decode(av.Packet(b))
            except av.error.FFmpegError: return [], ["refused"]
        return f, [m for _, _, m in logs if BAD.search(m)]

LEFT = re.compile(r"slice end not reached.*\((-?\d+) left|discarding (\d+) junk bits")      # it says it either way, depending on how it takes the encoder

def ends(cfg, bs, deep=False):
    """True length of each picture: sound often follows it, and the decoder says how much was left when the last block was done.
    What follows is read from the bits alone, so a spoilt earlier picture does not matter."""
    d = Decoder(cfg, True); out = []
    for b in bs:
        _, bad = d.feed(b); k = next((m for x in bad if (m := LEFT.search(x))), None)
        e = max(8, len(b) - int(k[1] or k[2]) // 8) if k else len(b)
        if deep and not bad and len(b) > 24 and not d.feed(b[:-3])[1]:  # said nothing although there is more than the picture: the shortest piece that is whole
            lo, hi = 8, len(b) - 3
            while hi - lo > 1:
                m = (lo + hi) // 2
                if d.feed(b[:m])[1]: lo = m
                else: hi = m
            e = hi
        out.append(e + (b[e:e + 1] == b"\x7f"))                # a whole byte of filling counts as left over
    return out

def check(cfg, bs):
    """(pictures without any complaint once cut to length, the pictures)"""
    d = Decoder(cfg); n = 0; im = []
    for b, e in zip(bs, ends(cfg, bs)):
        f, bad = d.feed(b[:e]); im += f; n += not bad and stuffed(b[:e]) and not (b[e:e + 2] == b"\0\0" and b[e + 2:e + 3] > b"\0")      # a packet marker: it goes on
    return n, im

def stuffed(b):
    """A picture ends with a zero and then ones up to the byte border."""
    return b[-1] != 0xFF

def time_field(d, vs):
    """Width of the time field, and ticks per second, from where the marker bits stay put and how time runs on."""
    best = []
    for n in range(1, 17):
        for inter in (0, 1):
            h = [head(d, v[2], n, inter) for v in vs[:200]]; ok = [x for x in h if x]
            if len(ok) < .8 * len(h): continue
            ks = [x[2] for x in ok if x[0] != 2]; top = max(x[2] for x in ok)
            secs = 0; ts = []
            for x in ok:
                if x[0] != 2: secs += x[1]; ts.append((secs, x[2]))
            # ticks per second is what makes the steps across a second equal to those within
            step = [b[1] - a[1] for a, b in zip(ts, ts[1:]) if a[0] == b[0]]
            back = sum(x < 0 for x in step); st = Counter(x for x in step if x > 0).most_common(1)
            if not st or back > .05 * len(ts): continue
            st = st[0][0]; over = Counter(a[1] + st - b[1] for a, b in zip(ts, ts[1:]) if b[0] == a[0] + 1).most_common(1)
            res = over[0][0] if over and over[0][0] > top else 0
            even = sum(x == st for x in step) / max(1, len(step))
            best.append((len(ok) / len(h) + even + (.5 if res and (res - 1).bit_length() == n else 0) - .02 * inter, n, inter, res or min(65535, top + st)))
    return sorted(best, reverse=True)

def uneven(f):
    """Jump across block-row borders relative to jumps elsewhere: a wrong width shears the picture."""
    y = f.to_ndarray(format="gray").astype(int); a = np.abs(np.diff(y, axis=0)).mean(1); on = a[15::16].mean(); off = np.delete(a, np.s_[15::16]).mean()
    return on / (off + .5)

def leap(im):
    """How little keyframes resemble the picture before them: small errors add up between keyframes and vanish there."""
    g = [f.to_ndarray(format="gray")[::2, ::2].astype(np.int16) for f in im]; at = [i for i, f in enumerate(im) if i and f.pict_type == av.video.frame.PictureType.I]
    v = [np.abs(g[i] - g[i - 1]).mean() for i in at]
    return float(np.mean(v)) if v else None

def grain(im):
    """Fine detail in predicted pictures: reading whole-pixel motion as quarter pixels, or the reverse, leaves torn edges everywhere."""
    v = []
    for f in im:
        if f.pict_type != av.video.frame.PictureType.P: continue
        y = f.to_ndarray(format="gray").astype(np.int16); v.append(np.abs(4 * y[1:-1, 1:-1] - y[:-2, 1:-1] - y[2:, 1:-1] - y[1:-1, :-2] - y[1:-1, 2:]).mean())
    return float(np.mean(v)) if v else 0

def solve(d, note=print):
    vs = vops(d)
    if len(vs) < 5: return None
    fields = time_field(d, vs)
    if not fields: return None
    usual = {(-(-w // 16), -(-h // 16)) for w, h in COMMON}; usual |= {(h, w) for w, h in usual} | {(22, 18), (11, 9), (22, 15), (20, 11), (27, 15), (26, 15), (8, 6), (10, 8), (44, 36)}
    rare = [(w, h) for w in range(6, 121) for h in range(5, 69) if (w, h) not in usual and 1.15 < w / h < 2.4]
    for score, n, inter, res in fields[:3]:
        hs = [head(d, v[2], n, inter) for v in vs]; keys = [i for i, h in enumerate(hs) if h and h[0] == 0 and h[3]]
        if not keys: continue
        base = Config(bits=n, res=res if (res - 1).bit_length() == n else (1 << n) - 1 or 1, inter=inter, low_delay=int(not any(h and h[0] == 2 for h in hs))); few = [d[vs[i][0]:vs[i][1]] for i in keys[:6]]
        def fits(size, bs, **k):
            c = base.with_(width=size[0] * 16, height=size[1] * 16, **k)
            return sum(check(c, [b])[0] for b in bs)
        for sizes in (sorted(usual), rare):
            # quantiser tables change values, not how the bits are read, so sizes can be tested first
            good = [(fits(z, few), z) for z in sizes if fits(z, few[:1]) or fits(z, few[1:2])]; top = max((x[0] for x in good), default=0)
            if top >= max(1, .7 * len(few)): break
        else: continue
        # too small a size can go unnoticed when pictures are cut into packets, too large a one never does
        area = {max(z[0] * z[1] for x, z in good if x >= .7 * top)}
        good = [z for z in [*usual, *rare] if z[0] * z[1] in area]
        i = keys[0]; group = [d[a:b] for a, b, _ in vs[i:i + 12]]; found = []
        for z in good:
            for mq in (0, 1):
                for q in (0, 1):
                    c = base.with_(width=z[0] * 16, height=z[1] * 16, mpeg_quant=mq, qpel=q); k, im = check(c, group)
                    if im and k >= .6 * len(group): found.append((k / len(group) - .3 * float(np.mean([uneven(f) for f in im])), k, c))
        if found:
            found.sort(key=lambda x: -x[0]); z = found[0][2]; sure = False
            # quantiser type and quarter pixels: judged at the next keyframes
            same = [x for x in found if (x[2].width, x[2].height) == (z.width, z.height) and x[1] >= found[0][1] - 1]; stop = next((b for a, b in zip(keys, keys[2:]) if a == i), keys[1] if len(keys) > 1 else 0) + 1
            if len(same) > 1 and stop - i < 2:                       # no second keyframe: fine detail tells quarter pixels, and the common quantiser type is the better bet
                long = [d[a:b] for a, b, _ in vs[i:i + 60]]; found = sorted(same, key=lambda x: (x[2].mpeg_quant, grain(check(x[2], long)[1])))
            if len(same) > 1 and 1 < stop - i <= 260:
                long = [d[a:b] for a, b, _ in vs[i:stop]]; ims = [check(x[2], long)[1] for x in same]; g = {}
                for x, im in zip(same, ims): g.setdefault(x[2].qpel, []).append(grain(im))
                q = min(g, key=lambda x: min(g[x]))
                ls = sorted((l, n_) for n_, x in enumerate(same) if x[2].qpel == q and (l := leap(ims[n_])) is not None)
                # one type is far more common, and it takes clear evidence to say which it is
                sure = len(ls) > 1 and ls[1][0] > 1.08 * ls[0][0]
                if not sure: ls = sorted(ls, key=lambda x: same[x[1]][2].mpeg_quant)
                if ls: found = [same[n_] for _, n_ in ls]; note(f"jump at keyframes {[(round(l, 2), same[n_][2].mpeg_quant, same[n_][2].qpel) for l, n_ in ls]}")
            _, k, c = found[0]; c.sure = sure
            note(f"time field {n} bits, {res} ticks a second; {len(found)} settings decode, best {c.width}x{c.height} quant {c.mpeg_quant} qpel {c.qpel}: {k} of {len(group)} pictures clean")
            return c, vs, hs, found
    return None

def times(d, vs, hs, res):
    """Seconds of each picture; B pictures count from the second of the picture before the last one, group headers set the clock."""
    out, base, last = [], 0, 0
    for v, h in zip(vs, hs):
        if v[2] > v[0]:
            r = Bits(d[v[0] + 4:v[2]]); hh, mm = r.u(5), r.u(6); r.u(1); base = last = hh * 3600 + mm * 60 + r.u(6)
        if not h: out.append(None); continue
        t, s, k, _ = h
        if t != 2: last = base; base += s; out.append(base + k / res)
        else: out.append(last + s + k / res)
    # some phones start every keyframe at zero: time never runs backwards, so put the missing seconds in
    seen = [(i, t) for i, t in enumerate(out) if t is not None and hs[i][0] != 2]; step = [b[1] - a[1] for a, b in zip(seen, seen[1:]) if b[1] > a[1]]
    if step and len(step) < len(seen) - 1:
        usual = float(np.median(step)); add = 0; prev = None
        for i, t in enumerate(out):
            if t is None: continue
            late = prev is not None and hs[i][0] != 2 and t + add <= prev
            if late and 0 < t + add + 1 - prev < 2.5 * usual: add += 1; late = False
            if late and prev - t - add > 2: add = prev + usual - t; late = False
            out[i] = prev + usual if late else t + add                 # one odd picture; the next ones carry on as before
            if hs[i][0] != 2: prev = out[i]
    return out

def tails(d, vs, hs, cfg, like=None):
    """Where each picture really ends. The decoder tells for I and P, give or take a misread last block; behind a B picture
    the sound has to show itself."""
    bs = [d[a:b] for a, b, _ in vs]; es = ends(cfg, bs, True); rest = [b[e:] for b, e, h in zip(bs, es, hs) if e < len(b) and h and h[0] != 2]
    if not rest: return es
    from . import audio
    snd = audio.find_aac(rest); top = 2 * max(map(len, rest)) if len(rest) < 4 else int(1.6 * np.percentile([len(r) for r in rest], 90))
    if snd: dec = audio.Aac(snd["rates"][0], snd["channels"]); lead = {r[0] for r in snd["runs"]}
    same = Counter(map(len, rest)).most_common(1)[0]
    for i, (b, h) in enumerate(zip(bs, hs)):
        if snd:
            def chain(p):
                while p < len(b) - 5 and b[p] in lead and (n := dec.length(b, p)): p += n
                return p == len(b)
            told = es[i] < len(b)
            if told and chain(es[i]) or not told and h and h[0] != 2: continue
            # the longest chain of sound that stops exactly at the end
            near = sorted(range(max(8, es[i] - 12), min(len(b), es[i] + 13)), key=lambda p: abs(p - es[i])) if told else range(max(8, len(b) - top), len(b) - 5)
            p = next((p for p in near if b[p] in lead and stuffed(b[:p]) and chain(p)), None)
            if p: es[i] = p
        elif es[i] < len(b) or h and h[0] != 2: continue
        elif same[1] > .5 * len(rest) and stuffed(b[:len(b) - same[0]]): es[i] = len(b) - same[0]
    if not snd:                                              # raw sound comes in pieces of few sizes: put right what is off by a byte or two
        n = Counter(len(b) - e for b, e in zip(bs, es) if e < len(b)); usual = [k for k, c in n.items() if c >= max(3, .1 * sum(n.values()))]
        for i, b in enumerate(bs):
            k = min(usual, key=lambda x: abs(x - len(b) + es[i]), default=None)
            if k and 0 < abs(k - len(b) + es[i]) <= 2: es[i] = len(b) - k
    return es

def write(path, cfg, bs, ts, hs, fps, sound=None):     # .mkv, or .mov for H.263, which has no place in the other
    raw = path + "." + cfg.fmt; tb = fractions.Fraction(1, 90000)
    open(raw, "wb").write(cfg.headers() + b"".join(bs[:12]))
    try:
        with av.open(raw, format=cfg.fmt) as src, av.open(path, "w") as out:
            vs = out.add_stream_from_template(src.streams.video[0]); order = sorted(ts); rank = {t: i for i, t in enumerate(order)}; late = max(i - rank[t] for i, t in enumerate(ts)); ps = []
            for i, (b, t, h) in enumerate(zip(bs, ts, hs)):
                k = av.Packet(b); k.stream, k.time_base, k.is_keyframe = vs, tb, h[0] == 0
                k.pts = round((t - order[0] + late / fps) * 90000); k.dts = min(k.pts, round((order[i] - order[0]) * 90000)); k.duration = round(90000 / fps); ps.append((k.dts / 90000, 0, k))
            if sound:
                pcm, rate = sound; a = out.add_stream("pcm_s16le" if path.endswith(".mov") else "flac", rate=rate, layout="stereo" if len(pcm) == 2 else "mono"); n = 0; qs = []
                for j in range(0, pcm.shape[1], 4096):
                    f = av.AudioFrame.from_ndarray(pcm[:, j:j + 4096].T.reshape(1, -1).copy(), "s16", a.layout.name); f.rate, f.pts, f.time_base = rate, n, fractions.Fraction(1, rate); n += f.samples; qs += a.encode(f)
                for q in qs + a.encode(None): q.pts += round(late / fps / q.time_base); q.dts = q.pts; ps.append((float(q.pts * q.time_base), 1, q))
            for _, _, k in sorted(ps, key=lambda x: x[:2]): out.mux(k)
    finally: os.remove(raw)
