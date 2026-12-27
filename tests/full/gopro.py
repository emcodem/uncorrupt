"""Card pulled while recording: the file stops mid-frame and never gets its moov. Graded against the originals."""
import glob, json, os, struct, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

def cut(b, share=.8):
    p = 0; boxes = []
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8])
        if n == 1: n = struct.unpack(">Q", b[p + 8:p + 16])[0]
        n = n or len(b) - p
        boxes.append((t, p, n)); p += n
    m = next(x for x in boxes if x[0] == b"mdat")
    head = b"".join(b[p:p + n] for t, p, n in boxes if p < m[1] and t != b"moov")
    end = m[1] + int(m[2] * share) + 1
    return head + b[m[1]:end], end, [x[0].decode("latin1") for x in boxes]

def one(path):
    import av, numpy as np
    n = os.path.splitext(os.path.basename(path))[0]; out = f"{ROOT}/out/gopro_{n}"; os.makedirs(out, exist_ok=True)
    data, end, boxes = cut(open(path, "rb").read()); f = f"{out}/broken.mp4"; open(f, "wb").write(data)
    t = time.time()
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=110)
    t = time.time() - t
    if r.returncode: return n, False, " / ".join(r.stderr.strip().splitlines()[-3:])
    rep = json.load(open(out + "/report.json"))
    if rep["status"] != "recovered" or "video" not in rep: return n, False, f"{t:.1f}s {rep['status']} {rep['formats']}"
    a = av.open(path); sv = a.streams.video[0]
    whole = sum(1 for p in a.demux(sv) if p.size and p.pos + p.size <= end)
    a = av.open(path); fa = [x for x, _ in zip(a.decode(video=0), range(whole))]
    b = av.open(rep["outputs"][0]); fb = list(b.decode(video=0)); ex = []; ok = True
    A = [x.to_ndarray() for x in fa[:120]]; B = [x.to_ndarray() for x in fb[:120]]   # raw samples, no range conversion
    if A[0].shape != B[0].shape: ok = False; ex.append(f"size {B[0].shape} vs {A[0].shape}")
    else:
        h = A[0].shape[0] * 2 // 3; e = [np.mean([np.abs(p[s].astype(int) - q[s]).mean() for p, q in zip(A, B)]) for s in (np.s_[:h], np.s_[h:])]
        ok &= max(e) < .05; ex.append(f"error luma {e[0]:.3f} chroma {e[1]:.3f}")
    ok &= len(fb) >= whole - 1; ex.append(f"frames {len(fb)}/{whole}")
    fps = float(sv.average_rate); ok &= abs(rep["video"]["fps"] - fps) < .005; ex.append(f"fps {rep['video']['fps']}/{fps:.3f}")
    ex.append(f"range {fb[0].color_range}/{fa[0].color_range}"); ok &= fb[0].color_range == fa[0].color_range
    au = rep.get("audio"); want = whole / fps * 48000
    ok &= bool(au) and au["rate"] == 48000 and abs(au["samples"] - want) < 48000 * .3
    ex.append(f"audio {au and (au['rate'], au['channels'], au['samples'], au['clean'])} want ~{want:.0f}")
    return n, bool(ok), f"{t:.1f}s " + ", ".join(ex) + "\n      ? " + "; ".join(rep["uncertain"]) + f"  qp{rep['video']['config']['init_qp']} boxes {boxes}"

if __name__ == "__main__":
    fs = sorted(x for x in glob.glob(f"{ROOT}/corpus/gopro_dl/*.mp4") if not sys.argv[1:] or os.path.basename(x)[:-4] in sys.argv[1:])
    with ThreadPoolExecutor(4) as ex: res = list(ex.map(one, fs))
    for n, ok, m in res: print("PASS" if ok else "FAIL", n, m)
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
