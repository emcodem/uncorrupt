"""Settings from a working file of the same camera or program. A hint, not a promise: they are only used if the broken file reads with them."""
import re
from dataclasses import dataclass
import av
from . import h264, hevc
from .bits import Bits
from .h264 import SC

def sets(extra, codec):
    """Parameter sets from avcC, hvcC or a plain start-code stream."""
    if extra[:1] != b"\1": return [u for u in re.split(rb"\0*\0\0\1", extra) if u]
    out = []
    if codec == "h264":
        p = 5
        for mask in (31, 255):
            n = extra[p] & mask; p += 1
            for _ in range(n): k = int.from_bytes(extra[p:p + 2], "big"); out.append(extra[p + 2:p + 2 + k]); p += 2 + k
    else:
        p = 23
        for _ in range(extra[22]):
            n = int.from_bytes(extra[p + 1:p + 3], "big"); p += 3
            for _ in range(n): k = int.from_bytes(extra[p:p + 2], "big"); out.append(extra[p + 2:p + 2 + k]); p += 2 + k
    return out

def rbsp(u): return u.replace(b"\0\0\3", b"\0\0")

# ---- H.264

def scaling(r, sizes):
    for n in sizes:
        if not r.u(1): continue
        last = nxt = 8
        for _ in range(n):
            if nxt: nxt = (last + r.se()) % 256
            last = nxt or last

def avc_sps(u):
    b = rbsp(u); r = Bits(b); r.u(8); profile = r.u(8); r.u(16); o = dict(id=r.ue(), chroma=1, depth=8, separate=0)
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
        o["chroma"] = r.ue()
        if o["chroma"] == 3: o["separate"] = r.u(1)
        o["depth"] = 8 + r.ue(); r.ue(); r.u(1)
        if r.u(1): scaling(r, [16] * 6 + [64] * (6 if o["chroma"] == 3 else 2))
    o["log2_frame_num"] = r.ue() + 4; o["poc_type"] = r.ue(); o["log2_poc"] = 4
    if o["poc_type"] == 0: o["log2_poc"] = r.ue() + 4
    elif o["poc_type"] == 1:
        r.u(1); r.se(); r.se()
        for _ in range(r.ue()): r.se()
    o["max_refs"] = r.ue(); r.u(1); o["width_mbs"] = r.ue() + 1; h = r.ue() + 1; f = o["frame_mbs_only"] = r.u(1); o["height_mbs"] = h * (2 - f)
    if not f: r.u(1)
    r.u(1); l = rt = t = bt = 0; o["crop_at"] = r.p
    if r.u(1): l, rt, t, bt = r.ue(), r.ue(), r.ue(), r.ue()
    cw, ch = {0: (1, 1), 1: (2, 2), 2: (2, 1), 3: (1, 1)}[o["chroma"]]
    o["unit"] = (cw, ch * (2 - f)); o["cropped"] = any((l, rt, t, bt))
    o["crop_right"], o["crop_bottom"] = (l + rt) * cw, (t + bt) * ch * (2 - f)
    return None if r.over else o

def shown(u, width, height):
    """Some cameras tell only the container that less is to be shown, e.g. 854 of 864 columns: write that into the sps."""
    s = avc_sps(u)
    if not s or s["cropped"]: return u
    right, low = s["width_mbs"] * 16 - width, s["height_mbs"] * 16 - height
    if not (0 <= right < 16 and 0 <= low < 32 and right + low) or right % s["unit"][0] or low % s["unit"][1]: return u
    b = rbsp(u); bits = "".join(f"{x:08b}" for x in b).rstrip("0")[:-1]; w = h264.BitWriter()
    w.u(1, 1); w.ue(0); w.ue(right // s["unit"][0]); w.ue(0); w.ue(low // s["unit"][1])
    out = h264.BitWriter(); at = s["crop_at"]; out.b = [int(x) for x in bits[:at]] + w.b + [int(x) for x in bits[at + 1:]]
    return out.rbsp()

def avc_pps(u):
    r = Bits(rbsp(u)); r.u(8); o = dict(pps_id=r.ue(), sps=r.ue(), cabac=r.u(1), poc_delta=r.u(1))
    if r.ue(): return None                               # slice groups: nobody uses them
    o |= dict(nref0=r.ue() + 1, nref1=r.ue() + 1, weighted_pred=r.u(1), weighted_bipred=r.u(2), init_qp=26 + r.se()); r.se()
    o |= dict(chroma_qp=r.se(), deblock_ctl=r.u(1), constrained_intra=r.u(1))
    return None if r.over else o

@dataclass(frozen=True)
class Avc(h264.Config):
    poc_delta: int = 0
    raw: bytes = b""                                     # the original parameter sets, used as they are
    def headers(c): return c.raw

def avc(us):
    raw = b"".join(SC + u for u in us); sps = {s["id"]: s for u in us if u[0] & 31 == 7 and (s := avc_sps(u))}; out = {}
    for u in us:
        if u[0] & 31 != 8 or not (p := avc_pps(u)) or p["sps"] not in sps: continue
        known = Avc.__dataclass_fields__
        out[p["pps_id"]] = Avc(raw=raw, **{k: v for k, v in (sps[p["sps"]] | p).items() if k in known})
    return out

# ---- HEVC

def tier(r, sub):
    r.u(88); r.u(8); fl = [(r.u(1), r.u(1)) for _ in range(sub)]
    if sub: r.u(2 * (8 - sub))
    for a, b in fl: r.u(88 * a); r.u(8 * b)

def hevc_scaling(r):
    for size in range(4):
        for _ in range(0, 6, 3 if size == 3 else 1):
            if not r.u(1): r.ue(); continue
            if size > 1: r.se()
            for _ in range(min(64, 1 << 4 + 2 * size)): r.se()

def ref_sets(r, n):
    """How many pictures each stored list uses."""
    size, used = [], []
    for i in range(n):
        if i and r.u(1):
            r.u(1); r.ue(); k = u = 0
            for _ in range(size[-1] + 1):
                a = r.u(1); u += a
                if a or r.u(1): k += 1
            size.append(k); used.append(u); continue
        neg, pos = r.ue(), r.ue(); u = 0
        if neg + pos > 16: r.over = True; return used
        for _ in range(neg + pos): r.ue(); u += r.u(1)
        size.append(neg + pos); used.append(u)
    return used

def hevc_sps(u):
    r = Bits(rbsp(u)); r.u(20); sub = r.u(3); r.u(1); tier(r, sub); r.ue(); f, H = {}, {}
    c = f["chroma_format"] = r.ue()
    if c == 3: r.u(1)
    f["width"], f["height"] = r.ue(), r.ue(); crop = (0, 0, 0, 0)
    if r.u(1): crop = [r.ue() for _ in range(4)]
    cw, ch = {0: (1, 1), 1: (2, 2), 2: (2, 1), 3: (1, 1)}.get(c, (1, 1))
    f["bit_depth"] = 8 + r.ue(); r.ue(); H["poc"] = r.ue() + 4
    for _ in range(sub + 1 if r.u(1) else 1): r.ue(); r.ue(); r.ue()
    a = f["log2_min_cb"] = r.ue() + 3; f["log2_ctb"] = a + r.ue(); b = f["log2_min_tb"] = r.ue() + 2; f["log2_max_tb"] = b + r.ue()
    f["depth_inter"], f["depth_intra"] = r.ue(), r.ue()
    if r.u(1) and r.u(1): hevc_scaling(r)
    f["amp"], H["sao"], f["pcm"] = r.u(1), r.u(1), r.u(1)
    if f["pcm"]: f["pcm_bits_luma"], f["pcm_bits_chroma"] = r.u(4) + 1, r.u(4) + 1; k = f["pcm_log2_min"] = r.ue() + 3; f["pcm_log2_max"] = k + r.ue(); r.u(1)
    n = H["nsets"] = r.ue()
    if n > 64: return None
    H["curr_of"] = dict(enumerate(ref_sets(r, n))); H["rps_bits"] = (n - 1).bit_length() if n else 0
    H["lt"] = r.u(1); H["lt_sps"] = 0
    if H["lt"]:
        H["lt_sps"] = r.ue()
        for _ in range(H["lt_sps"]): r.u(H["poc"]); r.u(1)
    H["tmvp"] = r.u(1); strong = r.u(1)
    return None if r.over else (f, H, dict(crop_right=(crop[0] + crop[1]) * cw, crop_bottom=(crop[2] + crop[3]) * ch, strong_intra=strong))

def hevc_pps(u):
    r = Bits(rbsp(u)); r.u(16); f, H = {}, {}; pid = r.ue(); r.ue()
    H["dependent"], H["output"], H["extra"], f["sign_hiding"], H["cabac_init"] = r.u(1), r.u(1), r.u(3), r.u(1), r.u(1)
    f["n0"], f["n1"], f["init_qp"] = r.ue() + 1, r.ue() + 1, 26 + r.se(); r.u(1)
    f["transform_skip"], f["cu_qp_delta"] = r.u(1), r.u(1); f["qp_delta_depth"] = r.ue() if f["cu_qp_delta"] else 0
    cb, cr = r.se(), r.se(); H["chroma_off"], H["wp"], H["wb"], f["transquant_bypass"], tiles, H["wpp"] = (r.u(1) for _ in range(6))
    if tiles:
        x, y = r.ue(), r.ue()
        if not r.u(1):
            for _ in range(min(64, x + y)): r.ue()
        r.u(1)
    H["lf"] = r.u(1); H["override"] = off = 0
    if r.u(1):
        H["override"], off = r.u(1), r.u(1)
        if not off: r.se(); r.se()
    if r.u(1): hevc_scaling(r)
    H["lists_mod"] = r.u(1); merge = r.ue() + 2
    return None if r.over else (pid, f, H, dict(chroma_qp=cb, chroma_cr=cr, deblock_off=off, merge_level=merge, tiles=tiles))

class Hevc(hevc.Config):
    raw = b""; unreadable = False
    def headers(c): return c.raw
    def intact(c, u): return 1 if c.unreadable else super().intact(u)

def hevc_configs(us):
    raw = b"".join(SC + u for u in us); sps = next((s for u in us if hevc.kind(u) == 33 and (s := hevc_sps(u))), None); out = {}
    for u in us:
        if not sps or hevc.kind(u) != 34 or not (p := hevc_pps(u)): continue
        pid, f, H, more = p; tiles = more.pop("tiles")
        out[pid] = Hevc(sps[0] | f, sps[1] | H | dict(addr=0, n0=f["n0"], n1=f["n1"]), raw=raw, pps_id=pid, unreadable=bool(tiles), **sps[2], **more)
    return out

# ---- the file

class Reference:
    video = audio = None
    def __init__(s, path):
        with av.open(path) as c:
            for st in c.streams:
                k = st.codec_context
                if k is None: continue
                extra = bytes(k.extradata or b"")
                if st.type == "video" and not s.video:
                    s.video = dict(codec=k.name, fps=float(st.average_rate or 0), extradata=extra, width=k.width, height=k.height, configs={})
                    if k.name in ("h264", "hevc") and extra:
                        us = sets(extra, k.name)
                        if k.name == "h264": us = [shown(u, k.width, k.height) if u[0] & 31 == 7 else u for u in us]
                        s.video["configs"] = avc(us) if k.name == "h264" else hevc_configs(us)
                if st.type == "audio" and not s.audio: s.audio = dict(codec=k.name, rate=k.sample_rate, channels=k.layout.nb_channels, extradata=extra)

    def config(s, codec, units):
        """The settings if this stream was made with them, else None. units: slices of the broken file."""
        if not s.video or s.video["codec"] != codec or not s.video["configs"] or not units: return None
        from . import infer, search
        def pid(u):
            if codec == "h264": return infer.Slice(u).pps
            r = Bits(u[2:12]); r.u(1 + (hevc.kind(u) in hevc.IRAP)); return r.ue()
        ids = [pid(u) for u in units]; cfg = s.video["configs"].get(max(set(ids), key=ids.count))
        if not cfg: return None
        if codec == "hevc" and not cfg.unreadable:
            some = units[::max(1, len(units) // 24)][:24]
            return cfg if sum(cfg.intact(u) == 1 for u in some) >= .5 * len(some) else None
        pics = search.pictures(units) if codec == "h264" else []
        if codec == "hevc":
            for u in units:
                if cfg.starts(u): pics.append([])
                if pics: pics[-1].append(u)
        keys = [i for i, p in enumerate(pics) if cfg.key(p)][:6] or [0]
        runs = [cfg.judge(pics[i:i + 5]) for i in keys]
        return cfg if sum(v.clean for v in runs) >= .5 * len(runs) else None
