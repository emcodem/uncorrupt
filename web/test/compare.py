"""Helper of engine.mjs. compare.py A B: whether two files hold the same pictures and sound.
compare.py --make IN OUT: the H.264 of IN with AC-3 sound, as an MP4 without its index."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tests"))
from cli import pictures, sound

def compare(a, b):
    import itertools, numpy as np
    n = same = 0
    for x, y in itertools.zip_longest(pictures(a), pictures(b)): n += 1; same += x is not None and y is not None and x.shape == y.shape and bool((x == y).all())
    sa, sb = sound(a), sound(b)
    if sa is None or sb is None: heard = sa is sb; what = "no sound"
    else: heard = sa[:2] == sb[:2] and sa[2].shape == sb[2].shape and bool(np.array_equal(sa[2], sb[2])); what = f"{sa[2].shape[1]} samples at {sa[0]} Hz " + ("the same" if heard else f"DIFFERENT from {sb[2].shape[1]} at {sb[0]} Hz")
    ra, rb = more(a), more(b)                               # further sound tracks
    if ra or rb: heard &= ra == rb; what += f", {len(ra)} more track{'s' * (len(ra) != 1)} " + ("the same" if ra == rb else f"DIFFERENT from {len(rb)}")
    print(f"{same} of {n} pictures the same, {what}")
    return same == n and heard and (n or sa is not None)

def more(path):
    import av
    with av.open(path) as c: count = len(c.streams.audio)
    out = []
    for i in range(1, count):
        with av.open(path) as c: s = c.streams.audio[i]; out.append((s.codec_context.sample_rate, s.codec_context.channels, [(p.pts, bytes(p)) for p in c.demux(s) if p.size]))
    return out

def make(src, to):
    import av, io
    b = io.BytesIO(); i = av.open(src); o = av.open(b, "w", format="mp4")
    v, a = o.add_stream_from_template(i.streams.video[0]), o.add_stream("ac3", rate=48000)
    for p in i.demux():
        if p.dts is None: continue
        if p.stream.type == "video": p.stream = v; o.mux(p)
        else:
            for f in p.decode(): o.mux(a.encode(f))
    o.mux(a.encode(None)); o.close(); d = b.getvalue()
    k = d.index(b"mdat"); open(to, "wb").write(d[k - 4:d.index(b"moov", k) - 4])

if __name__ == "__main__":
    if sys.argv[1] == "--make": make(*sys.argv[2:])
    else: sys.exit(not compare(*sys.argv[1:]))
