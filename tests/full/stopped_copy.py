"""Copies that broke off (Windows over a VPN that went down): the file has its full size, but only zeros from some point on.
python tests/full/stopped_copy.py [--exe FILE] [--out DIR] [-j N] [--part K/N] [names]
Each original is stopped early (after a tenth or so) and late. The result must be the same as from the file cut off at that point,
and hold nearly all pictures and all sound that were copied, but none of the emptiness as silence."""
import argparse, hashlib, json, os, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FILES = """src/x264_default.mp4 src/x264_baseline.mp4 src/cavlc_crf18.mp4 src/qsv.mp4 src/video_only.mp4 src/prores_pcm.mov src/mjpeg_pcm.avi src/mkv_vp9.mkv src/ts_h264.ts src/mpeg2_mp2.mpg
src/flac.flac src/mp3.mp3 src/hevc_qsv.mp4 src/hevc_x265_hdr_4k.mp4 src/hevc_mp4.mp4 sound/sowt_441.mov sound/in24_st.mov sound/twos_mono.mov old/mp4v_441.mp4 old/mp4v_pcm.mov old/alac_st.mov old/amr_122.3gp
phone_dl/call_on_me.3gp gopro_dl/hero5.mp4 gopro_dl/hero6.mp4 old_dl/sony_a7m3.mp4 old_dl/nokia61.mp4 camera_dl/iphone14pro.mov tracks/s16le_st2.mov tracks/aac_st2_60.mp4""".split()
REMUX = {"src/x264_default.mp4": ("front", "+faststart"), "src/hevc_qsv.mp4": ("front", "+faststart"), "src/prores_pcm.mov": ("front", "+faststart"), "sound/sowt_441.mov": ("front", "+faststart"),      # index first, whole
         "src/qsv.mp4": ("fragments", "+frag_keyframe+empty_moov")}
STOPS = {"early": .12, "late": .7}

def truth(path, stop):
    """(pictures, seconds of sound) that lie wholly before the stop"""
    import av
    try: c = av.open(path)
    except av.error.InvalidDataError: return None, None      # those of corpus/tracks have no index themselves
    with c:
        v, a = next(iter(c.streams.video), None), next(iter(c.streams.audio), None); n = 0; s = 0.
        for p in c.demux(*[x for x in (v, a) if x]):
            if p.size and p.pos is not None and p.pos >= 0 and p.pos + p.size <= stop:
                if v and p.stream_index == v.index: n += 1
                elif p.duration: s += float(p.duration * p.time_base)
    return n, s

def packets(path):
    """What a player gets. The files themselves may differ: Matroska has random numbers in its header."""
    import av
    with av.open(path) as c: return [(p.stream_index, p.pts, p.duration, hashlib.md5(bytes(p)).digest()) for p in c.demux() if p.size]

def recover(exe, f, out):
    shutil.rmtree(out, ignore_errors=True); t = time.time()
    r = subprocess.run([exe, f, "-o", out], capture_output=True, text=True, encoding="utf-8", timeout=900); t = time.time() - t
    if r.returncode not in (0, 1): return dict(status=f"exit code {r.returncode} {r.stderr.strip()[-200:]}", uncertain=[]), t, None
    r = json.load(open(out + "/report.json", encoding="utf-8"))
    f = next((x for x in r.get("outputs", []) if "recovered." in x), None)
    return r, t, f and packets(f)

def facts(r):
    v, a = r.get("video") or {}, r.get("audio") or {}; rate = a.get("rate")
    return dict(status=r["status"], pictures=v.get("pictures", 0), fps=v.get("fps"), size=(v.get("width"), v.get("height")), sound=(a.get("codec"), rate, a.get("channels")), secs=round(a.get("samples", 0) / rate, 2) if rate else 0)

def run(job, a):
    name, src, stop, flags = job; work = f"{a.out}/{name}"; os.makedirs(work, exist_ok=True); ext = os.path.splitext(src)[1]; src = f"{ROOT}/corpus/{src}"
    if flags:
        new = f"{work}/original{ext}"
        if not os.path.exists(new): subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", src, "-map", "0:v", "-map", "0:a?", "-c", "copy", "-movflags", flags, new], check=True)
        src = new
    d = open(src, "rb").read(); at = max(65536, int(len(d) * STOPS[stop]) // 4096 * 4096)      # Windows writes whole blocks
    if at >= len(d) - 4096: return name, True, "too short, skipped"
    cut, zero = f"{work}/cut{ext}", f"{work}/zeros{ext}"
    open(cut, "wb").write(d[:at]); open(zero, "wb").write(d[:at] + bytes(len(d) - at))
    (rc, tc, bc), (rz, tz, bz) = recover(a.exe, cut, work + "/from_cut"), recover(a.exe, zero, work + "/from_zeros")
    n, s = truth(src, at); exact = ext not in (".ts", ".mpg"); c, z = facts(rc), facts(rz); bad = []
    if z != c: bad.append("not as from the cut file: " + ", ".join(f"{k} {z[k]} instead of {c[k]}" for k in c if c[k] != z[k]))
    elif bc != bz: bad.append("other packets than from the cut file")
    if exact and n is not None and z["pictures"] > n + 1: bad.append("more pictures than were copied")
    if n and z["pictures"] < .9 * n - 3: bad.append("pictures missing")
    if exact and s and z["secs"] > s + .5: bad.append("more sound than was copied")
    if s and z["secs"] < .9 * s - .5: bad.append("sound missing")
    if not any("empty" in x for x in rz["uncertain"]): bad.append("nothing said about the empty part")
    return name, not bad, "; ".join(bad + [f"copied {n} pictures, {s or 0:.2f} s; got {z['status']} {z['pictures']}, {z['secs']} s of {z['sound']}; {tz:.1f} s (cut {tc:.1f} s)"])

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--out", default=f"{ROOT}/out/stopped_copy"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out = os.path.abspath(a.out).replace("\\", "/"); os.environ.setdefault("UNCORRUPT_THREADS", "3"); jobs = []
    for f in FILES:
        base = os.path.splitext(os.path.basename(f))[0]
        for s in STOPS:
            jobs.append((f"{base}_{s}", f, s, None))
            if f in REMUX: jobs.append((f"{base}_{REMUX[f][0]}_{s}", f, s, REMUX[f][1]))
    jobs = [j for j in jobs if not a.names or any(j[0].startswith(x) for x in a.names)]; k, n = map(int, a.part.split("/")); jobs = jobs[k - 1::n]
    with ThreadPoolExecutor(a.j) as ex: res = []; [(res.append(r), print("PASS" if r[1] else "FAIL", r[0], r[2], flush=True)) for r in ex.map(lambda j: run(j, a), jobs)]
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
