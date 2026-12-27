"""Real HEVC recordings (corpus/camera_dl) cut at 80% without their index, compared picture by picture with the original."""
import glob, json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ROOT + "/tests/full")
from gopro import cut
LOOK = 90                                                # pictures compared

def one(path):
    import av, numpy as np
    n = os.path.splitext(os.path.basename(path))[0]; out = f"{ROOT}/out/camera_{n}"; os.makedirs(out, exist_ok=True)
    data, end, _ = cut(open(path, "rb").read()); f = f"{out}/broken.bin"; open(f, "wb").write(data)
    t = time.time()
    try: r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=int(os.environ.get("LIMIT", 150)))
    except subprocess.TimeoutExpired: return n, False, "timeout"
    t = time.time() - t; open(out + "/log.txt", "w", encoding="utf8").write(r.stdout + r.stderr)
    if r.returncode: return n, False, " / ".join(r.stderr.strip().splitlines()[-2:])
    rep = json.load(open(out + "/report.json"))
    if rep["status"] != "recovered" or "video" not in rep: return n, False, f"{t:.1f}s {rep['status']} {[x['name'] for x in rep['formats']]} {rep['uncertain']}"
    with av.open(path) as a:
        sv = a.streams.video[0]; whole = sum(1 for p in a.demux(sv) if p.size and p.pos + p.size <= end)
        fps = float(sv.average_rate); au = [(s.codec_context.sample_rate, s.codec_context.layout.nb_channels, s.codec_context.name) for s in a.streams.audio if s.codec_context]
    a, b = av.open(path), av.open(rep["outputs"][0]); worst = [0, 0]; exact = seen = 0; ok = True; ex = []
    with b: total = sum(1 for p in b.demux(video=0) if p.size)
    b = av.open(rep["outputs"][0])
    for x, y, _ in zip(a.decode(video=0), b.decode(video=0), range(min(LOOK, whole - 8))):
        p, q = x.to_ndarray(), y.to_ndarray()
        if p.shape != q.shape or x.format.name.replace("j", "") != y.format.name.replace("j", ""): ok = False; ex.append(f"picture {y.format.name} {q.shape} vs {x.format.name} {p.shape}"); break
        h = p.shape[0] * 2 // 3; d = np.maximum(p, q) - np.minimum(p, q); e = d[:h].mean(), d[h:].mean(); worst = [max(u, v) for u, v in zip(worst, e)]; exact += max(e) == 0; seen += 1
        rng = (y.color_range, x.color_range)
    ok &= seen > 0 and max(worst) < .05 and total >= whole - 2
    if seen: ex.append(f"exact {exact}/{seen}, worst error {worst[0]:.2f}/{worst[1]:.2f}, range {rng[0]}/{rng[1]}")
    ga = rep.get("audio"); ex.append(f"pictures {total}/{whole}, fps {rep['video']['fps']}/{fps:.3f}, audio {ga and (ga['rate'], ga['channels'], ga['codec'], ga['samples'])} vs {au}")
    return n, bool(ok), f"{t:.1f}s " + ", ".join(ex) + "\n      ? " + "; ".join(rep["uncertain"])

if __name__ == "__main__":
    fs = sorted(x for x in glob.glob(f"{ROOT}/corpus/camera_dl/*") if not sys.argv[1:] or os.path.splitext(os.path.basename(x))[0] in sys.argv[1:])
    good = 0
    with ThreadPoolExecutor(2) as ex:
        for n, ok, m in ex.map(one, fs): good += ok; print("PASS" if ok else "FAIL", n, m, flush=True)
    print(good, "of", len(fs)); sys.exit(good != len(fs))
