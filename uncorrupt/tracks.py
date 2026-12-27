"""Formats whose frames describe themselves: ProRes, and whatever sits in Matroska/WebM blocks."""
import fractions, io, re
from collections import Counter, defaultdict
import av, av.logging
import numpy as np

class Track:
    def __init__(s, codec, packets, **kw):
        s.codec, s.packets, s.kw = codec, packets, kw          # packets: [(bytes, seconds, keyframe)]

ENCODER = {"prores": "prores_ks", "vp9": "libvpx-vp9", "vp8": "libvpx", "av1": "libsvtav1", "opus": "libopus", "mp3": "libmp3lame", "mjpeg": "mjpeg"}

def template(t, fmt):
    """An opened one-frame file of the same kind, whose stream settings the muxer can copy."""
    b = io.BytesIO()
    with av.open(b, "w", format=fmt) as o:
        if "width" in t.kw:
            s = o.add_stream(ENCODER[t.codec], rate=25); s.width, s.height, s.pix_fmt = t.kw["width"], t.kw["height"], t.kw["pix_fmt"]
            f = av.VideoFrame(s.width, s.height, s.pix_fmt)
            for p in f.planes: p.update(bytes(p.buffer_size))
        else:
            s = o.add_stream(ENCODER[t.codec], rate=t.kw["rate"], layout="stereo" if t.kw["channels"] == 2 else "mono")
            f = av.AudioFrame.from_ndarray(np.zeros((1, 4800 * t.kw["channels"]), np.int16), "s16", s.layout.name); f.rate = t.kw["rate"]
        o.mux(s.encode(f)); o.mux(s.encode(None))
    b.seek(0)
    return av.open(b)

def write(path, tracks):
    fmt = "mov" if any(t.codec == "prores" for t in tracks) else "matroska"
    with av.open(path, "w", format=fmt) as out:
        todo, keep = [], []
        for t in tracks:
            src = template(t, fmt); keep.append(src)
            st = out.add_stream_from_template(src.streams[0])
            tb = fractions.Fraction(1, 90000 if "width" in t.kw else t.kw["rate"])
            ts = sorted(x[1] for x in t.packets); step = max(1, round((ts[-1] - ts[0]) / max(1, len(ts) - 1) / tb))
            for b, s, k in t.packets:
                p = av.Packet(b); p.stream, p.time_base, p.is_keyframe = st, tb, k
                p.pts = p.dts = round(s / tb); p.duration = step; todo.append((s, p))
        for _, p in sorted(todo, key=lambda x: x[0]): out.mux(p)

def prores_units(d):
    """[(start, end, frame)] - every frame starts with its size and 'icpf'."""
    out = []
    for m in re.finditer(rb"icpf", d):
        p = m.start() - 4
        n = int.from_bytes(d[max(0, p):p + 4], "big")
        if p < 0 or n < 100 or p + n > len(d): continue
        h, w, hh = int.from_bytes(d[p + 8:p + 10], "big"), int.from_bytes(d[p + 16:p + 18], "big"), int.from_bytes(d[p + 18:p + 20], "big")
        if 20 <= h <= 200 and 16 <= w <= 16384 and 16 <= hh <= 16384 and (not out or p >= out[-1][1]): out.append((p, p + n, d[p:p + n]))
    return out

def prores_info(f):
    w, h, fl = int.from_bytes(f[16:18], "big"), int.from_bytes(f[18:20], "big"), f[20]
    return dict(width=w, height=h, pix_fmt="yuva444p10le" if f[25] & 15 else "yuv444p10le" if fl >> 6 == 3 else "yuv422p10le"), f[21] & 15

FRAME_RATES = {1: 24000 / 1001, 2: 24, 3: 25, 4: 30000 / 1001, 5: 30, 6: 50, 7: 60000 / 1001, 8: 60, 9: 100, 10: 120000 / 1001, 11: 120}

def vint(d, p):
    if p >= len(d) or not d[p]: return 0, 0
    k = 9 - d[p].bit_length()
    return int.from_bytes(d[p:p + k], "big") & ((1 << 7 * k) - 1), k

def matroska_blocks(d):
    """{track: [(bytes, milliseconds, keyframe)]}, following blocks wherever they chain."""
    pat = re.compile(rb"[\xa3\xa1][\x10-\xff]|\x1f\x43\xb6\x75", re.S)
    def head(q):
        """(track, payload start, end) of a plausible block at q"""
        if q + 8 > len(d) or d[q] not in (0xA3, 0xA1): return None
        n, k = vint(d, q + 1); s = q + 1 + k; t, tk = vint(d, s)
        if not k or n < 5 or s + n > len(d) or not 1 <= t <= 16 or tk != 1 or d[s + 3] & 0x06: return None
        return t, s + 4, s + n
    def group(q):
        n, k = vint(d, q + 1)
        return d[q:q + 1] == b"\xa0" and k and head(q + 1 + k) is not None
    def follows(q, deep=1):
        h = head(q)
        if h: return not deep or follows(h[2], deep - 1)
        return q == len(d) or group(q) or d[q:q + 4] in (b"\x1f\x43\xb6\x75", b"\x1c\x53\xbb\x6b", b"\x12\x54\xc3\x67")
    # tracks are learned from blocks with a valid successor; damage may hide a successor later
    count, p = Counter(), 0
    while m := pat.search(d, p):
        p = m.start(); h = head(p)
        if h and follows(h[2]): count[h[0]] += 1; p = h[2]
        else: p += 1
    known = {t for t, c in count.items() if c >= max(3, sum(count.values()) // 200)}
    tracks, base, p, used = defaultdict(list), None, 0, 0
    while m := pat.search(d, p):
        p = m.start()
        if d[p] == 0x1F:
            _, k = vint(d, p + 4); q = p + 4 + k; p += 4
            while q < len(d) and d[q] in (0xE7, 0xAB, 0xA7, 0xEC, 0xBF):
                n, k = vint(d, q + 1)
                if not k or n > 64: break
                if d[q] == 0xE7: base = int.from_bytes(d[q + 1 + k:q + 1 + k + n], "big")
                q += 1 + k + n; p = q
            continue
        h = head(p)
        if not h or h[0] not in known or not follows(h[2]) and (h[2] - h[1] > 1 << 20 or any(head(q) and head(q)[0] in known and follows(head(q)[2]) for q in (x.start() for x in pat.finditer(d, p + 1, h[2])))): p += 1; continue
        t, s, e = h
        tracks[t].append((d[s:e], base, int.from_bytes(d[s - 3:s - 1], "big", signed=True), bool(d[s - 1] & 0x80)))
        used += e - s; p = e
    out = {}
    for t, bs in tracks.items():
        # blocks before the first cluster header only know their relative time
        first = next((b for _, b, _, _ in bs if b is not None), None)
        out[t] = [(x, (b if b is not None else 0) + ms, k) for x, b, ms, k in bs]
        if first is not None and bs[0][1] is None:
            lead = [ms for _, b, ms, _ in bs if b is None]
            out[t] = [(x, (b if b is not None else first - max(lead) - 1) + ms, k) for x, b, ms, k in bs]
    return out, used

def try_decode(name, packets, extradata=None):
    """(share decoded without complaint, first good frame)"""
    c = av.CodecContext.create(name, "r"); c.thread_count = 1
    if extradata: c.extradata = extradata
    good, frame = 0, None
    with av.logging.Capture(True) as logs:
        for b in packets:
            n = len(logs)
            try: fs = c.decode(av.Packet(b))
            except av.error.FFmpegError: continue
            if len(logs) == n: good += 1
            frame = frame or next(iter(fs), None)
    return good / max(1, len(packets)), frame

def identify(packets):
    """Name the codec of one track from its frames."""
    keys = [i for i, x in enumerate(packets) if x[2]][:5] or [0]
    return next((t for k in dict.fromkeys(keys) if (t := _identify(packets, k))), None)     # one bad packet must not decide

def _identify(packets, key):
    b = [x[0] for x in packets]
    v = lambda c: (lambda r: r[0] > .8 and r[1] is not None and Track(c, packets[key:], width=r[1].width, height=r[1].height, pix_fmt=r[1].format.name))(try_decode(c, b[key:key + 30]))
    k = b[key]
    if len(k) > 10 and k[0] >> 6 == 2 and b"\x49\x83\x42" in k[:6]: return v("vp9")
    if len(k) > 10 and k[3:6] == b"\x9d\x01\x2a": return v("vp8")
    if k[0] in (0x0A, 0x12) and (t := v("av1")): return t
    if k[:2] in (b"\xff\xfb", b"\xff\xfa", b"\xff\xf3"):
        r, f = try_decode("mp3", b[:30])
        if f: return Track("mp3", packets, rate=f.sample_rate, channels=f.layout.nb_channels)
    # Opus packets carry no marker, but one stream keeps the same mode byte and always decodes
    toc = Counter(x[0] & 0xFC for x in b if x).most_common(1)[0]
    if toc[1] > .5 * len(b) and np.mean([len(x) for x in b]) < 2000:
        ch = 2 if toc[0] & 4 else 1
        head = b"OpusHead\x01" + bytes((ch, 0x38, 1)) + (48000).to_bytes(4, "little") + b"\0\0\0"
        r, f = try_decode("opus", b[:60], head)
        if r > .95 and f: return Track("opus", packets, rate=48000, channels=ch)
    return None
