"""Parse every HEVC slice with its real parameters: each must end exactly on its stop bit."""
import os, re, subprocess, sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))); sys.path.insert(0, ROOT)
D = f"{ROOT}/corpus/hevc"
X = lambda p: ["-c:v", "libx265", "-x265-params", "log-level=error:pools=2:" + p]
CASES = {  # name: (size, rate, arguments)
 "x265_default": ("1280x720", 30, X("keyint=30")), "x265_ultrafast": ("854x480", 25, X("keyint=25") + ["-preset", "ultrafast"]),
 "x265_slower": ("640x360", 24, X("keyint=24") + ["-preset", "slower"]), "x265_nowpp": ("1280x720", 30, X("keyint=30:wpp=0")),
 "x265_ctu32": ("720x1280", 30, X("keyint=30:ctu=32:wpp=0:sao=0")), "x265_10bit": ("960x540", 25, X("keyint=25") + ["-pix_fmt", "yuv420p10le"]),
 "x265_422": ("640x360", 25, X("keyint=25:wpp=0") + ["-pix_fmt", "yuv422p10le"]), "x265_444": ("640x360", 25, X("keyint=25:wpp=0") + ["-pix_fmt", "yuv444p"]),
 "x265_tskip": ("640x360", 25, X("keyint=25:tskip=1:signhide=0:cu-lossless=1:rd=6")), "x265_slices": ("1280x720", 25, X("keyint=25:slices=4")),
 "x265_hdr_4k": ("3840x2160", 30, X("keyint=30") + ["-pix_fmt", "yuv420p10le", "-t", "2"]),
 "nvenc": ("1920x1080", 30, ["-c:v", "hevc_nvenc", "-g", "30"]), "qsv": ("1280x720", 30, ["-c:v", "hevc_qsv", "-g", "30", "-pix_fmt", "nv12"]),
 "mediafound": ("1024x576", 25, ["-c:v", "hevc_mf", "-pix_fmt", "nv12"]), "nvenc_10bit": ("1280x720", 30, ["-c:v", "hevc_nvenc", "-g", "30", "-pix_fmt", "p010le"]),
}

def make(n):
    os.makedirs(D, exist_ok=True); f = f"{D}/{n}.mp4"
    if os.path.exists(f): return
    size, rate, args = CASES[n]
    pix = [] if "-pix_fmt" in args else ["-pix_fmt", "yuv420p"]
    r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s={size}:r={rate}:d=3,noise=alls=10:allf=t", "-f", "lavfi", "-i", "sine=440:r=48000:d=3",
                        *pix, *args, "-c:a", "aac", "-shortest", f], capture_output=True, text=True)
    if r.returncode:
        if os.path.exists(f): os.remove(f)
        return r.stderr.strip()[-200:]

def headers(f, frames):
    """Every header field ffmpeg can trace, one dict per NAL unit."""
    t = subprocess.run(["ffmpeg", "-hide_banner", "-v", "trace", "-i", f, "-map", "0:v", "-c", "copy", "-frames:v", str(frames), "-bsf:v", "trace_headers", "-f", "null", "-"], capture_output=True, text=True).stderr
    out = []; cur = None
    for l in t.splitlines():
        m = re.search(r"\] (\d+)\s+(\S+)\s+([01]+) = (-?\d+)", l)
        if "trace_headers" not in l or not m: continue
        if m[2] == "forbidden_zero_bit": cur = {"_end": 0}; out.append(cur)
        if cur is None: continue
        cur.setdefault(m[2], int(m[4])); cur["_end"] = int(m[1]) + len(m[3])
    return out

def truth(sps, pps, h):
    g = lambda d, k, v=0: d.get(k, v)
    n = 1 + (h["slice_type"] == 0)
    over = g(h, "num_ref_idx_active_override_flag")
    c = 2 if h["slice_type"] != 0 else 1
    return dict(start=(h["_end"] + 7) // 8, slice_type=h["slice_type"], qp=26 + pps["init_qp_minus26"] + h["slice_qp_delta"],
        sao_luma=g(h, "slice_sao_luma_flag"), sao_chroma=g(h, "slice_sao_chroma_flag"),
        width=sps["pic_width_in_luma_samples"], height=sps["pic_height_in_luma_samples"],
        log2_min_cb=(a := sps["log2_min_luma_coding_block_size_minus3"] + 3), log2_ctb=a + sps["log2_diff_max_min_luma_coding_block_size"],
        log2_min_tb=(b := sps["log2_min_luma_transform_block_size_minus2"] + 2), log2_max_tb=b + sps["log2_diff_max_min_luma_transform_block_size"],
        depth_intra=sps["max_transform_hierarchy_depth_intra"], depth_inter=sps["max_transform_hierarchy_depth_inter"],
        chroma_format=sps["chroma_format_idc"], bit_depth=8 + sps["bit_depth_luma_minus8"], amp=sps["amp_enabled_flag"], pcm=sps["pcm_enabled_flag"],
        sign_hiding=pps["sign_data_hiding_enabled_flag"], transform_skip=pps["transform_skip_enabled_flag"], cu_qp_delta=pps["cu_qp_delta_enabled_flag"],
        qp_delta_depth=g(pps, "diff_cu_qp_delta_depth"), transquant_bypass=pps["transquant_bypass_enabled_flag"], wpp=pps["entropy_coding_sync_enabled_flag"],
        cabac_init_flag=g(h, "cabac_init_flag"), nref0=1 + (h if over else pps).get("num_ref_idx_l0_active_minus1" if over else "num_ref_idx_l0_default_active_minus1", 0),
        nref1=1 + (h if over else pps).get("num_ref_idx_l1_active_minus1" if over else "num_ref_idx_l1_default_active_minus1", 0),
        max_merge=5 - g(h, "five_minus_max_num_merge_cand"), mvd_l1_zero=g(h, "mvd_l1_zero_flag"), first_ctu=g(h, "slice_segment_address"))

def packets(f):
    import av
    with av.open(f) as c:
        for p in c.demux(video=0):
            b = bytes(p); q = 0
            while q + 4 <= len(b): k = int.from_bytes(b[q:q + 4], "big"); yield b[q + 4:q + 4 + k]; q += 4 + k

def check(n):
    f = n if os.path.exists(n) else f"{D}/{n}.mp4"         # real recordings are given by path
    e = f != n and make(n); n = os.path.basename(n)
    if e: return n, None, "not encoded: " + e
    from uncorrupt import core
    hs = headers(f, 24)
    sps = next(h for h in hs if h["nal_unit_type"] == 33); pps = next(h for h in hs if h["nal_unit_type"] == 34)
    sl = [h for h in hs if h["nal_unit_type"] < 32 and "slice_type" in h]
    us = [u for u in packets(f) if u[0] >> 1 & 63 < 32][:len(sl)]
    st = {0: "END", 1: "illegal", 2: "overrun", 3: "limit", 4: "picture full"}; good = Counter(); all_ = Counter(); why = []
    for h, u in zip(sl, us):
        r = u.replace(b"\0\0\3", b"\0\0"); t = truth(sps, pps, h)
        c, s, b, total, *_ = core.parse(r, core.params([t]))[0]
        k = "BPI"[h["slice_type"]]; all_[k] += 1; ok = s == 0 and b == total; good[k] += ok
        if not ok and len(why) < 2: why.append(f"{k} {len(u)} bytes: {c} blocks, {st[s]}, bit {b} of {total}")
    return n, good == all_ and bool(all_), " ".join(f"{k} {good[k]}/{v}" for k, v in all_.items()) + f"  ctb {1 << t['log2_ctb']} wpp {t['wpp']} depth {t['depth_intra']}/{t['depth_inter']} tiles {pps.get('tiles_enabled_flag')} " + "; ".join(why)

if __name__ == "__main__":
    with ThreadPoolExecutor(3) as ex: res = list(ex.map(check, sys.argv[1:] or CASES))
    for n, ok, m in res: print("skip" if ok is None else "PASS" if ok else "FAIL", f"{n:15}", m)
    sys.exit(any(r[1] is False for r in res))
