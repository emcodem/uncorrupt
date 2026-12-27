"""Quick evidence for formats that identify themselves. Returns [(share of data explained, name, ffmpeg demuxer or None)]."""
import re
from collections import Counter
import numpy as np

def _chain(d, pat, size, least=8):
    """Bytes covered by runs of frames that each end where the next one starts, and where they lie."""
    got = p = 0; lo = hi = None
    while m := pat.search(d, p):
        q, n = m.start(), 0
        while q + 8 <= len(d) and pat.match(d, q) and (k := size(d, q)) > 0: q += k; n += 1
        if n >= least: got += min(q, len(d)) - m.start(); lo = m.start() if lo is None else lo; hi = min(q, len(d)); p = max(q, m.start() + 1)
        else: p = m.start() + 1
    return got, lo or 0, hi or len(d)

BR1 = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0]
BR2 = [0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0]
SR = [44100, 48000, 32000, 0]
AC3 = [32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640]
def _mpa(table):
    def f(d, p):
        b, s = table[d[p + 2] >> 4], SR[d[p + 2] >> 2 & 3]
        return 144000 * b // s + (d[p + 2] >> 1 & 1) if b and s else 0
    return f
def _adts(d, p): n = (d[p + 3] & 3) << 11 | d[p + 4] << 3 | d[p + 5] >> 5; return n if n > 7 else 0
def _ac3(d, p):
    c, f = d[p + 4] >> 6, d[p + 4] & 63
    if c > 2 or f > 37: return 0
    b = AC3[f >> 1]
    return 2 * (2 * b, 320 * b // 147 + (f & 1), 3 * b)[c]

def probe(data, limit=16 << 20):
    d = data[:limit]; n = max(1, len(d)); a = np.frombuffer(d, np.uint8); out = []
    for stride in (188, 192, 204):
        if n > stride * 20:
            # lost bytes shift the raster, so look at it in pieces
            part = min(n // stride, 100) * stride
            s = np.mean([(a[i:i + part].reshape(-1, stride) == 0x47).mean(0).max() for i in range(0, n - part + 1, part)])
            if s > 0.8: out.append((float(s), "MPEG-TS", "mpegts"))
    for name, fmt, pat, size in (("MP3", "mp3", rb"\xff[\xfa\xfb]", _mpa(BR1)), ("MP2", "mp3", rb"\xff[\xfc\xfd]", _mpa(BR2)),
                                 ("AAC (ADTS)", "aac", rb"\xff[\xf0\xf1\xf8\xf9]", _adts), ("AC-3", "ac3", rb"\x0b\x77", _ac3)):
        got, lo, hi = _chain(d, re.compile(pat, re.S), size)
        dense = got / (hi - lo)                          # a clear block of it between unrelated data counts too
        out.append((got / n, name, fmt) if got < 30000 or dense < .8 or got > .8 * n else (.95 * dense, name, fmt, lo, hi))
    out.append((_chain(d, re.compile(rb"\xa3[\x10-\xff]", re.S), _simpleblock)[0] / n, "Matroska/WebM blocks", None))
    out.append((_chain(d, re.compile(rb"0[0-9](?:dc|db|wb)"), lambda d, p: 8 + (k := int.from_bytes(d[p + 4:p + 8], "little")) + (k & 1))[0] / n, "AVI chunks", "avi-chunks"))
    f = flac_frames(d)
    if len(f) > 8: out.append(((f[-1] - f[0]) / n, "FLAC", "flac") if f[-1] - f[0] < 30000 or (f[-1] - f[0]) / len(f) > 40000 else (.95, "FLAC", "flac", f[0], min(n, f[-1] + 2 * (f[-1] - f[0]) // len(f))))
    def spread(pat):                                    # share of the file lying between first and last hit
        p = [m.start() for m in re.finditer(pat, d, re.S)]
        return (p[-1] - p[0]) / n if len(p) > 3 else 0, len(p)
    for name, fmt, pat, density in (("Ogg", "ogg", rb"OggS\0", 100000),
            ("ProRes", None, rb"icpf", 12 << 20), ("MJPEG", "mjpeg", rb"\xff\xd8\xff[\xdb\xe0\xe1\xc0\xc4\xfe]", 2 << 20),
            
            ("MPEG program stream", "mpeg", rb"\x00\x00\x01\xba", 100000)):
        s, k = spread(pat)
        if s > 0.3 and n / k < density: out.append((s * 0.95, name, fmt))
    codes = Counter(d[m.end()] for m in re.finditer(rb"\x00\x00\x01(?=.)", d[:-1], re.S))
    total = sum(codes.values())
    if total > 8 and not any(x[1] in ("MPEG-TS", "MPEG program stream") and x[0] > .3 for x in out):
        if codes[0xB3] and codes[0] and sum(codes[i] for i in range(1, 0xB0)) > .7 * total: out.append((.9, "MPEG-1/2 video", "mpegvideo"))
        elif sum(codes[i] for i in (0x65, 0x67, 0x68, 0x41, 0x61, 0x01, 0x06, 0x09, 0x21, 0x25, 0x27, 0x28)) > .9 * total: out.append((.9, "H.264 (start codes)", "h264"))
        elif sum(codes[i] for i in (0x40, 0x42, 0x44, 0x26, 0x28, 0x2A, 0x02, 0, 0x4E, 0x46)) > .9 * total and len(re.findall(rb"\x00\x00\x01[^\x00\x01][\x01-\x07]|\x00\x00\x01[\x00\x02][\x01-\x07][\x80-\xff]", d)) > .5 * total: out.append((.85, "HEVC (start codes)", "hevc"))
    out.append((_hevc(a, d) / n, "HEVC (length-prefixed)", None))
    return sorted([x for x in out if x[0] > .1], reverse=True)

def _simpleblock(d, p):
    b = d[p + 1]; k = 9 - b.bit_length()
    return 1 + k + (int.from_bytes(d[p + 1:p + 1 + k], "big") & ((1 << 7 * k) - 1))

def _crc8(b):
    c = 0
    for x in b:
        c ^= x
        for _ in range(8): c = (c << 1 ^ (7 if c & 128 else 0)) & 255
    return c

def flac_frames(d):
    """Frame headers carry their own CRC, so matches are certain."""
    out = []
    for m in re.finditer(rb"\xff[\xf8\xf9][\x10-\xef][\x00-\xaf]", d, re.S):
        p = m.start(); bs, sr = d[p + 2] >> 4, d[p + 2] & 15
        if p + 16 > len(d) or sr == 15 or d[p + 3] & 1: continue
        u = d[p + 4]; k = 1 if u < 128 else 8 - (u ^ 255).bit_length()
        q = p + 4 + k + (bs == 6) + 2 * (bs == 7) + (sr == 12) + 2 * (sr in (13, 14))
        if q < len(d) and k < 8 and _crc8(d[p:q]) == d[q]: out.append(p)
    return out

def flac_file(d):
    """Put a synthetic STREAMINFO in front of the first intact frame."""
    p = flac_frames(d)[0]; h = d[p:p + 4]
    rate = {1: 88200, 2: 176400, 3: 192000, 4: 8000, 5: 16000, 6: 22050, 7: 24000, 8: 32000, 9: 44100, 10: 48000, 11: 96000}.get(h[2] & 15, 44100)
    ch = h[3] >> 4; ch = 2 if ch > 7 else ch + 1
    bps = {1: 8, 2: 12, 4: 16, 5: 20, 6: 24}.get(h[3] >> 1 & 7, 16)
    info = b"\x00\x10\xff\xff" + bytes(6) + (rate << 44 | (ch - 1) << 41 | (bps - 1) << 36).to_bytes(8, "big") + bytes(16)
    return b"fLaC\x80\0\0\x22" + info + d[p:]

_MARK = re.compile(rb"\xff[^\0\xff\xd0-\xd7]", re.S)

def jpeg_end(d, p):
    """End of the JPEG picture at p, following its segments, or 0."""
    p += 2
    while p + 4 <= len(d) and d[p] == 0xFF:
        t = d[p + 1]
        if t == 0xD9: return p + 2
        if t == 0xFF: p += 1; continue
        if t < 0xC0 or 0xD0 <= t <= 0xD8: return 0
        p += 2 + int.from_bytes(d[p + 2:p + 4], "big")
        if t == 0xDA:                                    # coded data: a marker in there is always real
            m = _MARK.search(d, p)
            if not m: return 0
            p = m.start()
    return p + 2 if d[p:p + 2] == b"\xff\xd9" else 0

def avi_chunks(d):
    out = []; pat = re.compile(rb"0[0-9](?:dc|db|wb)"); p = 0
    while m := pat.search(d, p):
        q = m.start(); k = int.from_bytes(d[q + 4:q + 8], "little"); e = q + 8 + k + (k & 1)
        if e <= len(d) and (e == len(d) or pat.match(d, e) or d[e:e + 4] in (b"idx1", b"ix00", b"ix01", b"JUNK", b"LIST")):
            out.append((d[q + 2:q + 4], d[q + 8:q + 8 + k])); p = e
        else: p = q + 1
    return out

def _hevc(a, d):
    """Length-prefixed HEVC: two-byte NAL header with layer 0, temporal id 1."""
    n = len(a)
    if n < 64: return 0
    t = (a[4:n - 1] >> 1); types = np.isin(t, [0, 1, 8, 9, 16, 17, 18, 19, 20, 21, 32, 33, 34, 35, 39, 40])
    z = np.flatnonzero((a[:n - 5] == 0) & types & (a[4:n - 1] & 0x81 == 0) & (a[5:] > 0) & (a[5:] < 8))
    end = z + 4 + (a[z + 1].astype(int) << 16 | a[z + 2].astype(int) << 8 | a[z + 3])
    ok = (end <= n) & (end > z + 6)
    z, end = z[ok], end[ok]
    ok = a[end - 1] != 0
    vcl = a[z + 4] >> 1 < 32
    ok &= ~vcl | (a[z + 6] >= 128)                       # first slice of a picture
    ok &= vcl | (end - z < 4096)
    z, end = z[ok], end[ok]
    bad = np.flatnonzero((a[:-2] == 0) & (a[1:-1] == 0) & (a[2:] < 3))
    ok = np.searchsorted(bad, z + 4) == np.searchsorted(bad, np.maximum(end - 2, z + 4))
    z, end = z[ok], end[ok]
    if len(z) < 8: return 0
    sig = a[z + 4].astype(int) << 16 | a[z + 5].astype(int) << 8 | a[z + 6]
    v, inv, c = np.unique(sig, return_inverse=True, return_counts=True)
    got = p = 0; hits = 0
    for s, e, k in zip(z.tolist(), end.tolist(), c[inv].tolist()):
        if s >= p and k >= 4: got += e - s; p = e; hits += 1
    return got if hits >= 8 else 0
