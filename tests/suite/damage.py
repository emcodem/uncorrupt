"""What happens to a recording. Every damage takes the bytes of the healthy file and returns (broken, left):
what the program gets, and what of the recording is in it as it was. Both are the same unless the damage changes every byte
around, as a transfer in text mode does. All of them do the same thing each time."""
import random, struct

def boxes(b):
    """(name, place, size) of the boxes an MP4, MOV or 3GP consists of; nothing for other files"""
    p = 0; out = []
    if b[4:8] not in (b"ftyp", b"wide", b"mdat", b"moov"): return out
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8])
        if n == 1: n = struct.unpack(">Q", b[p + 8:p + 16])[0]
        n = min(n or len(b), len(b) - p)
        if n < 8: break
        out.append((t, p, n)); p += n
    return out

def _no_index(b): return b"".join(b[p:p + n] for t, p, n in boxes(b) if t != b"moov") or b
def _same(f): return lambda b: (lambda x: (x, x))(f(b))
def _random(b): return random.Random(len(b))

def _holes(b):
    a, r, k = bytearray(b), _random(b), min(16384, len(b) // 100)
    for _ in range(6): q = r.randrange(len(a) - k); a[q:q + k] = r.randbytes(k)
    return bytes(a)

def _bits(b):
    a, r = bytearray(b), _random(b)
    for _ in range(5): a[r.randrange(len(a))] ^= 1 << r.randrange(8)
    return bytes(a)

def _swapped(b):
    c = [b[i:i + 32768] for i in range(0, len(b), 32768)]; i = len(c) // 3; c[i], c[i + 2] = c[i + 2], c[i]
    return b"".join(c)

def _payload(b): return next((b[p + 8:p + n] for t, p, n in boxes(b) if t == b"mdat"), b)
def _hole(b, k=50000): q = len(b) // 2; k = min(k, len(b) // 10); return b[:q] + bytes(k) + b[q + k:]
def _empty_from(share): return lambda b: (lambda q: b[:q] + bytes(len(b) - q))(int(len(b) * share) // 4096 * 4096)      # Windows writes whole blocks

def _half_index(b):
    """The index lies behind the pictures, and both were cut"""
    x = {t: b[p:p + n] for t, p, n in boxes(b)}; m = x[b"mdat"]
    return m[:len(m) // 2] + bytes(5000) + x[b"moov"][:max(2000, len(x[b"moov"]) // 2)]

DAMAGE = {
    "none": _same(lambda b: b),
    "no_index": _same(_no_index),
    "cut": _same(lambda b: _no_index(b)[:int(len(b) * .8) + 1]),                       # camera lost power: no index, ends within a picture
    "payload": _same(_payload),                                                       # nothing left that tells the kind of file
    "start_missing": _same(lambda b: _no_index(b)[len(b) // 8 + 1:]),
    "middle_only": _same(lambda b: _no_index(b)[int(len(b) * .2) + 1:int(len(b) * .8) + 1]),
    "hole": _same(lambda b: _hole(_no_index(b))),
    "holes": _same(lambda b: _holes(_no_index(b))),                                    # filled with something else
    "bytes_lost": _same(lambda b: (lambda d, q: d[:q] + d[q + 4097:])(_no_index(b), len(b) // 2)),
    "bit_errors": _same(lambda b: _bits(_no_index(b))),
    "swapped": _same(lambda b: _swapped(_no_index(b))),                                # blocks of the disk in the wrong order
    "junk_around": _same(lambda b: (lambda r: r.randbytes(200001) + _no_index(b) + r.randbytes(100003))(_random(b))),
    "copy_stopped": _same(_empty_from(.7)),                                            # full size, but empty from there on
    "half_index": _same(_half_index),
    "text_mode": lambda b: (lambda d: (d.replace(b"\n", b"\r\n"), d))(_no_index(b)),    # sent as text: a carriage return before every line feed
}

def foreign_index(b, other):
    """An index of another recording in front of these pictures"""
    d = b"".join(other[p:p + n] for t, p, n in boxes(other) if t == b"moov") + _no_index(b); return d, d

def pieces(b, original, seconds):
    """Pictures of so many seconds, then the sound of every track in one piece, as cameras do it. FFmpeg writes them closer together."""
    import av
    with av.open(original) as c: P = [(p.dts * p.time_base, p.stream.index, bytes(p)) for p in c.demux() if p.size]
    P.sort(key=lambda p: (int(p[0] / seconds + 1e-6), p[1])); first = next(p for t, p, n in boxes(b) if t == b"mdat")
    d = b[:first] + b"\x7f\xff\xff\xffmdat" + b"".join(p[2] for p in P); d = d[:int(len(d) * .8) + 1]; return d, d

def nothing(kind):
    """Files with no video or sound in them"""
    import zlib
    r = random.Random(3); words = "".join(r.choice("abcdefgh \n") for _ in range(1 << 20)).encode()
    return dict(random=lambda: r.randbytes(2 << 20), zeros=lambda: bytes(1 << 20), text=lambda: words, packed=lambda: zlib.compress(words), empty=lambda: b"")[kind]()
