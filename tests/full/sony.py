"""Sony XAVC S recordings (H.264, 8 bits), card pulled while recording: picture by picture against the originals.

The scaling tables in uncorrupt/known.py were taken from these very clips, so exact pictures prove that they are applied
rightly, not that they fit other recordings. That is what the second round is for: every clip again, but as if its model were
not known. The pictures cannot be right then, and the report has to say so."""
import json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import av, numpy as np
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
MAX = 100 << 20                                          # bytes of media kept, about 8 s of 4K
LOOK = 60                                                # pictures compared; the rest is only counted
#        name    original                                    model
CLIPS = [("a7m3", "old_dl/sony_a7m3.mp4", "ILCE-7M3"), ("a7s", "incoming_sony/ilce7s_zenodo/C0157.MP4", "ILCE-7S"), ("a7s2", "incoming_sony/ilce7sm2_archive/clip.mp4", "ILCE-7SM2")]
WITHOUT = "import sys; from uncorrupt import known; import runpy; del known.SETS[sys.argv.pop(1)]; runpy.run_module('uncorrupt', run_name='__main__')"

def media(b):
    p = 0
    while b[p + 4:p + 8] != b"mdat": p += int.from_bytes(b[p:p + 4], "big")
    n = int.from_bytes(b[p:p + 4], "big"); return int.from_bytes(b[p + 8:p + 16], "big") if n == 1 else n

def pictures(path, n):
    """The first n pictures by their place in the recording; undecodable ones are missing."""
    out = {}
    with av.open(path) as c: t = sorted(float(p.pts * p.time_base) for p in c.demux(video=0) if p.size); step = (t[-1] - t[0]) / (len(t) - 1)
    with av.open(path) as c:
        c.streams.video[0].codec_context.thread_type = "AUTO"
        for p in c.demux(video=0):
            try: got = p.decode()
            except av.error.FFmpegError: continue
            for x in got:
                i = round((x.time - t[0]) / step)
                if i >= n: return out
                out[i] = x.time - t[0], x.to_ndarray(), x.color_range
    return out

def one(job):
    (n0, path, model), known = job; path = f"{ROOT}/corpus/{path}"; tag = n0 + ("" if known else "_unknown"); out = f"{ROOT}/out/sony_{tag}"; os.makedirs(out, exist_ok=True)
    if not os.path.exists(path): return tag, None, "no such file"
    b = open(path, "rb").read(); data, end, _ = cut(b, min(.8, MAX / media(b))); f = out + "/broken.bin"; open(f, "wb").write(data); del b, data; t = time.time()
    r = subprocess.run([sys.executable, *(["-m", "uncorrupt"] if known else ["-c", WITHOUT, model]), f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=300); t = time.time() - t
    if r.returncode: return tag, False, " / ".join(r.stderr.strip().splitlines()[-3:])
    rep = json.load(open(out + "/report.json")); v, s = rep.get("video"), rep.get("audio")
    if not v: return tag, False, f"{t:.1f}s {rep['status']} {rep['uncertain']}"
    with av.open(path) as c: st = c.streams.video[0]; fps = float(st.average_rate); whole = sum(1 for p in c.demux(st) if p.size and p.pos + p.size <= end)
    with av.open(path) as c: true = b"".join(bytes(p) for p in c.demux(audio=0) if p.size and p.pos + p.size <= end)
    with av.open(rep["outputs"][0]) as c: total = sum(1 for p in c.demux(video=0) if p.size)
    n = min(LOOK, whole); P, Q = pictures(path, n), pictures(rep["outputs"][0], n); both = [(P[i], Q[i]) for i in P if i in Q]; low = P[0][1].shape[0] * 2 // 3
    same = sum(np.array_equal(p[1], q[1]) for p, q in both); late = max(abs(p[0] - q[0]) for p, q in both); rng = both[-1][1][2], both[-1][0][2]
    psnr = [np.mean([min(99, 10 * np.log10(65025 / max(1e-9, ((p[1][k].astype(np.int32) - q[1][k]) ** 2).mean()))) for p, q in both]) for k in (np.s_[:low], np.s_[low:])]
    doubt = [u for u in rep["uncertain"] if "scaling tables" in u]; ok = total >= whole and abs(v["fps"] / fps - 1) < 2e-5 and late < 1.5e-3
    if known: ok &= v.get("tables") == model and same == n and rng[0] == rng[1] and not any("none of" in u for u in doubt) and (n0 != "a7m3" or bool(doubt))      # that one has a single keyframe
    else: ok &= bool(doubt) and same < n
    # sound: every sample in place and nothing after it but the packet that was cut in half
    if true:
        mine = np.zeros((0, 2), "<i2")
        if s:
            with av.open(out + "/audio.wav") as c: mine = np.concatenate([x.to_ndarray().reshape(-1, 2) for x in c.decode(audio=0)])
        want = np.frombuffer(true, ">i2").reshape(-1, 2); k = min(len(want), len(mine)); equal = float((want[:k] == mine[:k]).all(1).mean()) if k else 0
        ok &= bool(s) and (s["codec"], s["rate"], s["channels"]) == ("pcm_s16be", 48000, 2) and equal == 1 and 0 <= len(mine) - len(want) < 1024; snd = f"sound {s and s['codec']} {len(mine)}/{len(want)} samples, {equal:.1%} equal"
    else: ok &= not s; snd = "no sound in the cut" + (", but some was found" if s else "")
    return tag, bool(ok), f"{t:.1f}s tables {v.get('tables', 'none')}, pictures {total}/{whole}, exact {same}/{n}, PSNR {psnr[0]:.1f}/{psnr[1]:.1f} dB, fps {v['fps']}/{fps:.3f}, range {rng[0]}/{rng[1]}, {snd}\n      ? " + "\n      ? ".join(rep["uncertain"])

if __name__ == "__main__":
    use = [(c, k) for k in (True, False) for c in CLIPS if not sys.argv[1:] or c[0] in sys.argv[1:]]; res = []
    with ThreadPoolExecutor(2) as ex:
        for n, ok, m in ex.map(one, use): res.append(ok); print("skip" if ok is None else "PASS" if ok else "FAIL", n, m, flush=True)
    print(sum(x is True for x in res), "of", sum(x is not None for x in res)); sys.exit(False in res)
