import fractions, os
import av
import numpy as np
from .h264 import SC
from .infer import Slice

def order(pics, cfg):
    """Presentation index per picture, from its order count within each group."""
    pts, base, group = [0] * len(pics), 0, []
    def flush():
        nonlocal base
        for r, (_, i) in enumerate(sorted(group)): pts[i] = base + r
        base += len(group); group.clear()
    high, m = 0, 1 << cfg.log2_poc
    for i, p in enumerate(pics):
        s = Slice(p[0])
        if s.idr: flush(); high = 0
        if cfg.poc_type != 0: group.append((i, i)); continue
        r = s.reader(); r.u(cfg.log2_frame_num)
        if not cfg.frame_mbs_only and r.u(1): r.u(1)
        if s.idr: r.ue()
        v = r.u(cfg.log2_poc)
        poc = high + (v - high + m // 2) % m - m // 2
        if s.ref: high = poc
        group.append((poc, i))
    flush()
    return pts

def write(path, cfg, pics, fps, pcm=None, rate=0):
    fps = fractions.Fraction(fps).limit_denominator(1001)
    pts = cfg.order(pics) if cfg.fmt == "hevc" else order(pics, cfg)
    delay = max(i - p for i, p in enumerate(pts))
    cfg = cfg.with_(reorder=max(0, min(delay, cfg.max_refs)))
    raw = path + "." + cfg.fmt
    with open(raw, "wb") as f:
        f.write(cfg.headers()); f.write(b"".join(SC + n for p in ([p for p in pics if cfg.fmt == "hevc" and cfg.key(p) and all(cfg.intact(u) == 1 for u in p)][:1] or pics[:3]) for n in p))
    try:
        with av.open(raw, format=cfg.fmt) as src, av.open(path, "w") as out:
            vs = out.add_stream_from_template(src.streams.video[0])
            tb = 1 / fps
            packets = []
            for i, p in enumerate(pics):
                k = av.Packet((cfg.headers() if cfg.key(p) else b"") + b"".join(SC + n for n in p))
                k.stream, k.time_base, k.pts, k.dts, k.duration = vs, tb, pts[i] + delay, i, 1
                k.is_keyframe = cfg.key(p)
                packets.append(((i - delay) / fps, 0, k))
            if pcm is not None:
                a = out.add_stream("flac", rate=rate, layout="stereo" if len(pcm) == 2 else "mono")
                n = 0
                for j in range(0, pcm.shape[1], 4096):
                    f = av.AudioFrame.from_ndarray(pcm[:, j:j + 4096].T.reshape(1, -1).copy(), "s16", a.layout.name)
                    f.rate, f.pts, f.time_base = rate, n, fractions.Fraction(1, rate)
                    n += f.samples
                    packets += [(fractions.Fraction(n, rate), 1, q) for q in a.encode(f)]
                packets += [(fractions.Fraction(n, rate), 1, q) for q in a.encode(None)]
                shift = fractions.Fraction(delay) / fps      # keep both tracks starting together
                for _, t, q in packets:
                    if t: q.pts += int(shift / q.time_base); q.dts = q.pts
            for _, _, k in sorted(packets, key=lambda x: (x[0], x[1])): out.mux(k)
    finally: os.remove(raw)

def wav(path, pcm, rate):
    import wave
    with wave.open(path, "wb") as w:
        w.setnchannels(len(pcm)); w.setsampwidth(2); w.setframerate(rate); w.writeframes(pcm.T.astype("<i2").tobytes())

def png(path, rgb):
    c = av.CodecContext.create("png", "w")
    c.height, c.width = rgb.shape[:2]; c.pix_fmt = "rgb24"; c.time_base = fractions.Fraction(1, 25)
    ps = c.encode(av.VideoFrame.from_ndarray(np.ascontiguousarray(rgb), "rgb24")) + c.encode(None)
    open(path, "wb").write(b"".join(bytes(p) for p in ps))
