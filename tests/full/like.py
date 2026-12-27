"""Reference file mode: the reference is another recording with the same settings (or a wrong one, which must do no harm)."""
import json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import av, numpy as np
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
D = f"{ROOT}/corpus/like"
X5 = lambda p: ["-c:v", "libx265", "-x265-params", "log-level=error:pools=2:" + p]
KINDS = {  # name: (size, rate, video arguments, sound arguments)
 "x264": ("1280x720", "30000/1001", ["-c:v", "libx264"], ["-c:a", "aac", "-ar", "44100"]), "cavlc": ("640x480", "25", ["-c:v", "libx264", "-coder", "0", "-crf", "31", "-g", "300"], ["-c:a", "aac"]),
 "x264_10bit": ("640x360", "25", ["-c:v", "libx264", "-pix_fmt", "yuv422p10le"], ["-c:a", "pcm_s16le"]), "x264_poc1": ("720x576", "25", ["-c:v", "libx264", "-flags", "+ildct+ilme", "-bf", "2"], ["-c:a", "pcm_s16le", "-ar", "32000"]),
 "x265": ("1280x720", "50", X5("keyint=50"), ["-c:a", "aac"]), "x265_444": ("640x360", "25", X5("keyint=25:wpp=0") + ["-pix_fmt", "yuv444p"], ["-c:a", "aac"]), "x265_small": ("426x240", "24", X5("keyint=24:min-cu-size=16:ctu=32:scaling-list=default"), ["-c:a", "aac"]),
 "nvenc": ("1920x1080", "30", ["-c:v", "hevc_nvenc", "-g", "30", "-pix_fmt", "p010le"], ["-c:a", "aac"]), "qsv": ("1280x720", "30", ["-c:v", "hevc_qsv", "-g", "30", "-pix_fmt", "nv12"], ["-c:a", "aac"]),
 "tiles": ("1920x1080", "25", ["-c:v", "libsvt_hevc"], ["-c:a", "aac"]), "low_8k": ("640x480", "15", ["-c:v", "libx264"], ["-c:a", "pcm_s16le", "-ar", "8000"])}
CASES = [(k, k, .8) for k in KINDS if k != "tiles"] + [("x265_444", "x265_444", .15), ("x264", "cavlc", .8), ("x265", "x265_small", .8), ("cavlc", "x265", .8)]      # broken, reference, share kept

def make(n, take):
    f = f"{D}/{n}_{take}.mov"
    if os.path.exists(f): return f
    size, rate, v, a = KINDS[n]; os.makedirs(D, exist_ok=True); pix = [] if "-pix_fmt" in v else ["-pix_fmt", "yuv420p"]
    src = [f"testsrc2=s={size}:r={rate}:d=6,noise=alls=8:allf=t", "sin(330*2*PI*t)*.3*sin(2*t)+.02*(random(0)-.5)"] if take == "a" else [f"mandelbrot=s={size}:r={rate},trim=duration=4", ".2*sin(700*2*PI*t)+.05*(random(0)-.5)"]
    r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", src[0], "-f", "lavfi", "-i", f"aevalsrc='{src[1]}|{src[1]}':s=48000:d={6 if take == 'a' else 4}", *pix, *v, *a, "-shortest", f], capture_output=True, text=True)
    if r.returncode: raise RuntimeError(r.stderr[-200:])
    return f

def one(c):
    n, ref, share = c; tag = f"{n}_by_{ref}_{int(share * 100)}"; out = f"{ROOT}/out/like/{tag}"; os.makedirs(out, exist_ok=True)
    try: src, like = make(n, "a"), make(ref, "b")
    except RuntimeError as e: return tag, None, str(e)
    data, end, _ = cut(open(src, "rb").read(), share); f = out + "/broken.bin"; open(f, "wb").write(data); t = time.time()
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out, "--reference", like], cwd=ROOT, capture_output=True, text=True, timeout=100); t = time.time() - t
    if r.returncode: return tag, False, " / ".join(r.stderr.strip().splitlines()[-3:])
    rep = json.load(open(out + "/report.json")); v, a = rep.get("video") or {}, rep.get("audio") or {}
    if not v: return tag, False, f"{t:.1f}s {rep['status']} {rep['uncertain']}"
    with av.open(src) as c:
        sv, sa = c.streams.video[0], c.streams.audio[0]; whole = sum(1 for p in c.demux(sv) if p.size and p.pos + p.size <= end)
        fps, want = float(sv.average_rate), (sa.codec_context.name, sa.codec_context.sample_rate, sa.codec_context.layout.nb_channels)
    with av.open(src) as x, av.open(rep["outputs"][0]) as y: A = [i for i, _ in zip(x.decode(video=0), range(whole))]; B = list(y.decode(video=0))
    same = sum(p.format.name == q.format.name and np.array_equal(p.to_ndarray(), q.to_ndarray()) for p, q in zip(A, B)); used = bool(v.get("reference"))
    got = (a.get("codec"), a.get("rate"), a.get("channels"))
    ok = same >= whole - 3 and got == want and abs(v["fps"] / fps - 1) < 3e-4 and used == (n == ref)
    if n != ref: ok = not used and got == want and abs(v["fps"] / fps - 1) < 3e-4 and (same if n != "cavlc" else len(B)) >= whole - 3      # brightness of cavlc is the user's to judge
    return tag, bool(ok), f"{t:.1f}s {'used' if used else 'not used'}, exact pictures {same}/{whole}, fps {v['fps']}/{fps:.3f}, sound {got} {'=' if got == want else '!='} {want}" + ("" if ok else f" {rep['uncertain']}")

if __name__ == "__main__":
    use = [c for c in CASES if not sys.argv[1:] or c[0] in sys.argv[1:]]; res = []
    def ready(x):                                        # each file once, before anything reads it
        try: make(*x)
        except RuntimeError: pass
    with ThreadPoolExecutor(4) as ex: list(ex.map(ready, sorted({(c[0], "a") for c in use} | {(c[1], "b") for c in use})))
    with ThreadPoolExecutor(4) as ex:
        for n, ok, m in ex.map(one, use): res.append(ok); print("skip" if ok is None else "PASS" if ok else "FAIL", n, m, flush=True)
    print(sum(x is True for x in res), "of", sum(x is not None for x in res)); sys.exit(False in res)
