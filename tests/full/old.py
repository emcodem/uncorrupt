"""Formats of older cameras and phones: MPEG-4 Part 2 pictures; Apple Lossless and AMR sound. Cut at 80% without the index, compared exactly."""
import json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import av, numpy as np
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
from sound import TONES
H, M, A = ["libx264"], ["mpeg4", "-b:v", "3M"], ["aac"]
#        name        type   size       fps           video                                             sound                         rate   ch
CASES = [("mp4v", "mp4", "640x480", "25", M + ["-g", "25"], A, 48000, 1), ("mp4v_b", "mp4", "1280x720", "30000/1001", M + ["-g", "30", "-bf", "2"], A, 48000, 2),
         ("mp4v_qpel", "mp4", "352x288", "15", M + ["-g", "60", "-flags", "+qpel"], A, 48000, 1), ("mp4v_inter", "mp4", "720x576", "25", M + ["-g", "12", "-flags", "+ildct+ilme", "-mpeg_quant", "1"], A, 48000, 1),
         ("mp4v_amr", "3gp", "176x144", "15", ["mpeg4", "-b:v", "300k", "-g", "30"], ["libopencore_amrnb", "-b:a", "12.2k"], 8000, 1), ("mp4v_pcm", "mov", "640x480", "30", M, ["pcm_s16le"], 44100, 1), ("mp4v_441", "mp4", "854x480", "30", M, A, 44100, 2),
         ("alac_st", "mov", "640x480", "30000/1001", H, ["alac"], 48000, 2), ("alac_mono", "mov", "640x480", "25", H, ["alac"], 44100, 1), ("alac_24", "mov", "640x480", "24", H, ["alac", "-sample_fmt", "s32p"], 48000, 2),
         ("amr_122", "3gp", "640x480", "25", H, ["libopencore_amrnb", "-b:a", "12.2k"], 8000, 1), ("amr_475", "3gp", "640x480", "15", H, ["libopencore_amrnb", "-b:a", "4.75k"], 8000, 1), ("amr_wide", "3gp", "640x480", "30", H, ["libvo_amrwbenc", "-b:a", "23.85k"], 16000, 1)]
OPEN = {"mp4v_inter": "mpeg_quant=1"}                    # two quantiser types decode equally well: the report must offer the other one

def sound(p, ch, end=None):
    out = []
    with av.open(p) as c:
        for f in c.decode(audio=0):
            x = f.to_ndarray(); x = x if f.format.is_planar else x.reshape(-1, ch).T
            out.append((np.clip(x, -1, 1) * 32767).astype(np.int16) if x.dtype.kind == "f" else (x >> 16).astype(np.int16) if x.dtype == np.int32 else x)
    return np.concatenate(out, 1)

def one(c):
    n, ext, size, fps, v, a, rate, ch = c; src, out = f"{ROOT}/corpus/old/{n}.{ext}", f"{ROOT}/out/old_{n}"; os.makedirs(out, exist_ok=True); os.makedirs(os.path.dirname(src), exist_ok=True)
    if not os.path.exists(src):
        r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s={size}:r={fps}:d=8,noise=alls=6:allf=t", "-f", "lavfi", "-i", f"aevalsrc='{TONES.split('|')[0] if ch == 1 else TONES}':s={rate}:d=8", "-c:v", *v, "-c:a", *a, src], capture_output=True, text=True)
        if r.returncode: return n, False, r.stderr[-200:]
    data, end, _ = cut(open(src, "rb").read()); f = out + "/broken.bin"; open(f, "wb").write(data); t = time.time()
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=100)
    if r.returncode: return n, False, r.stderr[-300:]
    rep = json.load(open(out + "/report.json")); asked = ""
    if n in OPEN and any("--set " + OPEN[n] in u for u in rep["uncertain"]):
        asked = f", offered {OPEN[n]}"; r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out, "--set", OPEN[n]], cwd=ROOT, capture_output=True, text=True, timeout=100); rep = json.load(open(out + "/report.json"))
    w, s = rep.get("video"), rep.get("audio"); t = time.time() - t
    if not w or not s: return n, False, f"{rep['status']} video {bool(w)} sound {bool(s)}"
    with av.open(src) as c: st = c.streams.video[0]; whole = sum(1 for p in c.demux(st) if p.size and p.pos + p.size <= end); want = float(st.average_rate); name = c.streams.audio[0].codec_context.name
    with av.open(src) as x, av.open(rep["outputs"][0]) as y: P = [f for f, _ in zip(x.decode(video=0), range(whole))]; Q = list(y.decode(video=0))
    same = sum(p.to_ndarray().shape == q.to_ndarray().shape and np.array_equal(p.to_ndarray(), q.to_ndarray()) for p, q in zip(P, Q))
    T, G = sound(src, ch), sound(out + "/audio.wav", s["channels"]); at = None
    if len(G) == ch:
        k = G[:, 9000:9400]; at = next((i for i in np.flatnonzero((T[:, :T.shape[1] - 400] == k[:, :1]).all(0)) if (T[:, i:i + 400] == k).all()), None)
    secs = G.shape[1] / s["rate"]; got = (s["codec"], s["rate"], s["channels"])
    ok = same >= whole - 4 and abs(w["fps"] / want - 1) < 3e-4 and got == (name, rate, ch) and abs(secs - whole / want) < .35 and (at is not None or name == "aac")
    return n, bool(ok), f"{t:.1f}s {w['width']}x{w['height']}, exact pictures {same}/{whole}, fps {w['fps']}/{want:.3f}, sound {got}, {secs:.2f} of {whole / want:.2f} s, samples {'equal' if at is not None else 'not compared' if name == 'aac' else 'differ'}{asked}"

if __name__ == "__main__":
    use = [c for c in CASES if not sys.argv[1:] or c[0] in sys.argv[1:]]; good = 0
    with ThreadPoolExecutor(4) as ex:
        for n, ok, m in ex.map(one, use): good += ok; print("PASS" if ok else "FAIL", n, m, flush=True)
    print(good, "of", len(use)); sys.exit(good != len(use))
