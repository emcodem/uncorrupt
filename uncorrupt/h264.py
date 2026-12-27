"""H.264: synthetic parameter sets, and a decoder used as judge."""
import re
from dataclasses import dataclass, replace
import av, av.logging

SC = b"\0\0\0\1"

class BitWriter:
    def __init__(s): s.b = []
    def u(s, n, v): s.b += [(v >> i) & 1 for i in range(n - 1, -1, -1)]
    def ue(s, v): n = (v + 1).bit_length(); s.u(2 * n - 1, v + 1)
    def se(s, v): s.ue(2 * v - 1 if v > 0 else -2 * v)
    def rbsp(s):
        b = s.b + [1]; b += [0] * (-len(b) % 8)
        raw = bytes(int("".join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))
        return re.sub(rb"\0\0(?=[\0-\3])", b"\0\0\3", raw)

@dataclass(frozen=True)
class Config:
    width_mbs: int = 80
    height_mbs: int = 45
    log2_frame_num: int = 4
    poc_type: int = 0
    log2_poc: int = 6
    frame_mbs_only: int = 1
    cabac: int = 1
    init_qp: int = 26
    t8x8: int = 1
    deblock_ctl: int = 1
    weighted_pred: int = 0
    weighted_bipred: int = 0
    nref0: int = 1
    nref1: int = 1
    chroma_qp: int = 0
    constrained_intra: int = 0
    pps_id: int = 0
    max_refs: int = 16
    crop_bottom: int = 0  # luma lines
    crop_right: int = 0
    reorder: int = 4
    fps: float = 0
    scaling: int = 0      # 1: the standard's default scaling matrices
    full_range: int = 0
    more_pps: tuple = ()  # further ids in use, taken to mean the same settings
    lists: tuple = ()     # eight scaling lists of the camera, None where the rule for missing ones applies

    def sps(c):
        w = BitWriter()
        for v in (100, 0, 52): w.u(8, v)
        w.ue(0); w.ue(1); w.ue(0); w.ue(0); w.u(1, 0); w.u(1, int(bool(c.scaling or c.lists)))
        for l in c.lists:
            w.u(1, int(bool(l)))
            for a, b in zip((8, *l), l) if l else (): w.se(b - a)
        if c.scaling and not c.lists: w.u(8, 0)
        w.ue(c.log2_frame_num - 4); w.ue(c.poc_type)
        if c.poc_type == 0: w.ue(c.log2_poc - 4)
        elif c.poc_type == 1: w.u(1, 1); w.se(0); w.se(0); w.ue(0)
        w.ue(c.max_refs); w.u(1, 1)
        w.ue(c.width_mbs - 1); w.ue(c.height_mbs // (2 - c.frame_mbs_only) - 1)
        w.u(1, c.frame_mbs_only)
        if not c.frame_mbs_only: w.u(1, 1)
        w.u(1, 1)
        crop = c.crop_bottom or c.crop_right
        w.u(1, int(bool(crop)))
        if crop: w.ue(0); w.ue(c.crop_right // 2); w.ue(0); w.ue(c.crop_bottom // (2 * (2 - c.frame_mbs_only)))
        # VUI: only timing and the reorder depth; without the latter decoders drop early B-frames
        w.u(1, 1); w.u(2, 0); w.u(1, 1); w.u(3, 5); w.u(1, c.full_range); w.u(1, 0); w.u(1, 0); w.u(1, int(c.fps > 0))
        if c.fps: w.u(32, 1001); w.u(32, round(c.fps * 2002)); w.u(1, 1)
        w.u(3, 0); w.u(1, 1); w.u(1, 1); w.ue(0); w.ue(0); w.ue(16); w.ue(16); w.ue(c.reorder); w.ue(c.max_refs)
        return b"\x67" + w.rbsp()

    def pps(c):
        w = BitWriter()
        w.ue(c.pps_id); w.ue(0); w.u(1, c.cabac); w.u(1, 0); w.ue(0)
        w.ue(c.nref0 - 1); w.ue(c.nref1 - 1); w.u(1, c.weighted_pred); w.u(2, c.weighted_bipred)
        w.se(c.init_qp - 26); w.se(0); w.se(c.chroma_qp)
        w.u(1, c.deblock_ctl); w.u(1, c.constrained_intra); w.u(1, 0)
        w.u(1, c.t8x8); w.u(1, 0); w.se(c.chroma_qp)
        return b"\x68" + w.rbsp()

    def headers(c): return SC + c.sps() + b"".join(SC + replace(c, pps_id=i).pps() for i in (c.pps_id, *c.more_pps))
    def with_(c, **k): return replace(c, **k)
    fmt = "h264"
    def complete(c, run):
        """False when the frame counter shows that a reference picture is missing in between."""
        from .infer import Slice
        m, last = 1 << c.log2_frame_num, None
        for p in run[:-1]:
            s = Slice(p[0]); n = s.reader().u(c.log2_frame_num)
            if last is not None and (n - last) % m > 1: return False
            if s.ref: last = n
        return judge(c, run).clean                       # flipped bits show up here
    def judge(c, pics, **k): return judge(c, pics, **k)
    def key(c, p): return p[0][0] & 31 == 5
    def starts(c, u): return u[0] & 31 in (1, 5) and u[1] >= 128

@dataclass
class Verdict:
    frames: int = 0
    bad_frames: int = 0
    concealed: int = 0
    errors: int = 0
    total: int = 0
    images: list = None
    log: list = None
    @property
    def clean(v): return v.frames > 0 and not (v.bad_frames or v.concealed or v.errors)
    @property
    def decoded(v): return max(0, v.total - v.concealed) if v.frames else 0

CONCEAL = re.compile(r"concealing (\d+) DC")

def judge(cfg, pictures, keep=False, log=False):
    """Decode pictures (each a list of NAL units) and report how it went."""
    c = av.CodecContext.create("h264", "r")
    c.thread_count = 1
    c.extradata = cfg.headers()
    v = Verdict(images=[], log=[])
    with av.logging.Capture(True) as logs:
        for p in [*pictures, None]:
            try: out = c.decode(av.Packet(b"".join(SC + n for n in p)) if p is not None else None)
            except av.error.FFmpegError: v.errors += 1; continue
            for f in out:
                v.frames += 1
                v.total += cfg.width_mbs * cfg.height_mbs
                v.bad_frames += bool(f.decode_error_flags or f.is_corrupt)
                if keep: v.images.append(f)
    for _, _, m in logs:
        k = CONCEAL.search(m)
        if k: v.concealed += int(k[1])
        elif "error" in m or "invalid" in m or "overread" in m or "negative" in m: v.errors += 1
    if log: v.log = [m.strip() for _, _, m in logs]
    return v
