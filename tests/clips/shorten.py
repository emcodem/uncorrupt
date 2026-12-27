"""How the camera clips here were cut from whole recordings: python tests/clips/shorten.py IN OUT BYTES
Keeps the index, but only the first BYTES of pictures and sound: a player opens the file and plays up to there."""
import struct, sys

def boxes(b):
    """(name, place, size, size of its header) of the boxes an MP4 or MOV consists of"""
    p = 0
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8]); h = 8
        if n == 1: n, h = struct.unpack(">Q", b[p + 8:p + 16])[0], 16
        n = min(n or len(b), len(b) - p)
        if n < h: return
        yield t, p, n, h; p += n

def shorten(b, keep):
    t, p, n, h = next(x for x in boxes(b) if x[0] == b"mdat"); size = h + keep
    head = struct.pack(">I4sQ", 1, t, size) if h == 16 else struct.pack(">I4s", size, t)
    return b[:p] + head + b[p + h:p + size] + b"".join(b[q:q + k] for u, q, k, _ in boxes(b) if q > p and u == b"moov")

if __name__ == "__main__":
    data = shorten(open(sys.argv[1], "rb").read(), int(sys.argv[3])); open(sys.argv[2], "wb").write(data)
