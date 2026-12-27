"""Recover corpus files and grade the output against the healthy originals: python tests/full/check.py [-j N] [names]"""
import glob, json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE)); sys.path.insert(0, ROOT)
DETECT = {}      # name: format that need only be identified
CUT = {"mkv_vp9", "ts_h264", "mpeg2_mp2", "mjpeg_pcm", "mp3", "ac3", "flac"}                 # start is missing: compare durations only

def frames(c, stream):
    """Like players do, skip packets that were cut in half."""
    import av
    for p in c.demux(stream):
        try: yield from p.decode()
        except av.error.FFmpegError: pass

def grade(name):
    import av, numpy as np
    src = glob.glob(f"{ROOT}/corpus/src/{name}.*")[0]; out = f"{ROOT}/out/{name}"
    rep = json.load(open(f"{out}/report.json")); msg = []; ok = True
    if name in DETECT:
        names = [f["name"] for f in rep["formats"]]
        return any(DETECT[name] in n for n in names[:2]), f"identified {names}"
    if rep["status"] != "recovered": return False, rep["status"] + " " + str(rep["formats"]) + rep.get("error", "")
    a, b = av.open(src), av.open(rep["outputs"][0])
    if a.streams.video:
        if not b.streams.video: return False, "no video"
        sa, sb = a.streams.video[0], b.streams.video[0]
        fa = [f.to_ndarray(format="yuv420p") for f in frames(a, sa)]
        fb = [(f.to_ndarray(format="yuv420p"), f.time) for f in frames(b, sb)]
        msg.append(f"frames {len(fb)}/{len(fa)}")
        if name in CUT: ok &= len(fb) >= .7 * len(fa)        # resumes at the next keyframe
        else:
            fps = rep["video"]["fps"]; ok &= len(fa) == len(fb)
            msg.append(f"fps {fps}/{float(sa.average_rate):.2f}")
            if "audio" in rep: ok &= abs(fps - float(sa.average_rate)) < .01
            if fa[0].shape != fb[0][0].shape: return False, f"size {fb[0][0].shape} vs {fa[0].shape}"
            h = fa[0].shape[0] * 2 // 3
            y = np.mean([np.abs(p[:h].astype(int) - q[:h]).mean() for p, (q, _) in zip(fa, fb)])
            c = np.mean([np.abs(p[h:].astype(int) - q[h:]).mean() for p, (q, _) in zip(fa, fb)])
            ok &= y < .05 and c < .05; msg.append(f"error luma {y:.3f} chroma {c:.3f}")
    a, b = av.open(src), av.open(rep["outputs"][0])
    if a.streams.audio:
        if not b.streams.audio: return False, " ".join(msg) + " no audio"
        sa, sb = a.streams.audio[0], b.streams.audio[0]
        ok &= sa.rate == sb.rate and sa.channels == sb.channels
        na, nb = (sum(f.samples for f in frames(c, c.streams.audio[0])) for c in (a, b))
        ok &= abs(na - nb) < (.2 * na if name in CUT else 4096)
        msg.append(f"audio {sb.rate}/{sa.rate} Hz {sb.channels}/{sa.channels} ch samples {nb}/{na}")
    return bool(ok), ", ".join(msg)

def damaged():
    """(name, bytes, check on report) - real damage, and data in which nothing must be found."""
    import random, zlib
    rnd = random.Random(1); read = lambda n: open(f"{ROOT}/corpus/broken/{n}.bin", "rb").read()
    n = read("nvenc"); q = len(n)
    size = lambda w, h, k, hz=48000, fps=30: lambda r: r.get("audio", {}).get("rate") == hz and r["video"]["fps"] == fps and r["status"] == "recovered" and (r["video"]["width"], r["video"]["height"]) == (w, h) and r["video"]["pictures"] >= k
    none = lambda r: r["status"] == "nothing found"
    text = "".join(rnd.choice("abcdefgh \n") for _ in range(3 << 20)).encode()
    return {"dmg_zeroed": (n[:q // 3] + bytes(100000) + n[q // 3 + 100000:], size(1920, 1080, 100)),
            "dmg_noise": (n[:q // 2] + rnd.randbytes(150000) + n[q // 2 + 150000:], size(1920, 1080, 95)),
            "dmg_bytes_lost": (n[:q // 3] + n[q // 3 + 77777:], size(1920, 1080, 100)),
            "dmg_mid_piece": (read("x264_default")[3000001:9000001], size(1280, 720, 5)),
            "dmg_junk_around": (rnd.randbytes(300001) + read("x264_nosei") + rnd.randbytes(200003), size(854, 480, 95, 44100, 25)),
            "none_random": (rnd.randbytes(6 << 20), none), "none_zeros": (bytes(1 << 20), none),
            "none_text": (text, none), "none_deflate": (zlib.compress(text), none)}

def run_damaged(name):
    data, check = damaged()[name]
    os.makedirs(f"{ROOT}/out/{name}", exist_ok=True); f = f"{ROOT}/out/{name}/input.bin"; open(f, "wb").write(data)
    t = time.time()
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", f"{ROOT}/out/{name}"], cwd=ROOT, capture_output=True, text=True, timeout=100)
    if r.returncode: return name, False, ' / '.join(r.stderr.strip().splitlines()[-3:])
    rep = json.load(open(f"{ROOT}/out/{name}/report.json")); v = rep.get("video", {})
    return name, check(rep), f"{time.time() - t:.1f}s {rep['status']} {v.get('width')}x{v.get('height')} fps {v.get('fps')} pictures {v.get('pictures')} audio {rep.get('audio')} {[f['name'] for f in rep['formats']]}"

def run(name):
    t = time.time()
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f"{ROOT}/corpus/broken/{name}.bin", "-o", f"{ROOT}/out/{name}"], cwd=ROOT, capture_output=True, text=True, timeout=100)
    t = time.time() - t
    if r.returncode: return name, False, ' / '.join(r.stderr.strip().splitlines()[-3:])
    g = subprocess.run([sys.executable, __file__, "--grade", name], capture_output=True, text=True, timeout=100)
    ok = g.returncode == 0
    q = "; ".join(json.load(open(f"{ROOT}/out/{name}/report.json"))["uncertain"])
    return name, ok, f"{t:.1f}s {g.stdout.strip() or ' / '.join(g.stderr.strip().splitlines()[-3:])}" + (f"\n        uncertain: {q}" if q else "")

if __name__ == "__main__":
    if sys.argv[1:2] == ["--grade"]:
        ok, m = grade(sys.argv[2]); print(m); sys.exit(not ok)
    names = sys.argv[1:] or sorted(f[:-4] for f in os.listdir(f"{ROOT}/corpus/broken")) + list(damaged())
    with ThreadPoolExecutor(4) as ex: res = list(ex.map(lambda n: (run_damaged if n[:4] in ("dmg_", "none") else run)(n), names))
    for n, ok, m in res: print("PASS" if ok else "FAIL", n, m)
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
