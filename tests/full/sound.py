"""Raw sound between pictures: files cut at 80% without their index. Format, rate, channels, picture rate and the samples must match."""
import json, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
import av, numpy as np
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
from uncorrupt.audio import pcm16
H, P, J = ["libx264"], ["prores_ks", "-profile:v", "0"], ["mjpeg", "-pix_fmt", "yuvj420p"]
#        name           picture     fps      sound      rate  channels
CASES = [("twos_mono", H, "25", "pcm_s16be", 48000, 1), ("twos_st", H, "30000/1001", "pcm_s16be", 48000, 2), ("sowt_441", H, "30000/1001", "pcm_s16le", 44100, 2),
         ("sowt_30", H, "30", "pcm_s16le", 48000, 2), ("sowt_32k", H, "25", "pcm_s16le", 32000, 1), ("in24_st", H, "24", "pcm_s24le", 48000, 2), ("in24_be", H, "50", "pcm_s24be", 48000, 2),
         ("fl32", H, "25", "pcm_f32le", 48000, 2), ("in32", H, "25", "pcm_s32le", 48000, 2), ("prores24", P, "24000/1001", "pcm_s24le", 48000, 2), ("mjpeg", J, "30", "pcm_s16le", 44100, 1), ("low_8k", J, "15", "pcm_s16le", 8000, 1)]
UNDECIDABLE = {"low_8k"}
TONES = "(.25*sin(440*2*PI*t)*sin(3*t)+.12*sin(1230*2*PI*t)+.02*(random(0)-.5))|(.2*sin(97*2*PI*t)+.15*sin(2100*2*PI*t)*sin(5*t)+.02*(random(1)-.5))"

def one(c):
    n, v, fps, snd, rate, ch = c
    src, out = f"{ROOT}/corpus/sound/{n}.mov", f"{ROOT}/out/sound_{n}"; os.makedirs(out, exist_ok=True); os.makedirs(os.path.dirname(src), exist_ok=True)
    if not os.path.exists(src):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s=640x480:r={fps}:d=8", "-f", "lavfi", "-i", f"aevalsrc='{TONES.split('|')[0] if ch == 1 else TONES}':s={rate}:d=8", "-c:v", *v, "-c:a", snd, src], check=True)
    data, end, _ = cut(open(src, "rb").read()); f = out + "/broken.bin"; open(f, "wb").write(data)
    r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=80)
    if r.returncode: return n, False, r.stderr[-200:]
    rep = json.load(open(out + "/report.json")); a, w = rep.get("audio") or {}, rep.get("video") or {}
    got = (a.get("codec"), a.get("rate"), a.get("channels")); num, _, den = fps.partition("/"); want = int(num) / int(den or 1)
    offered = [(x["rate"], x["channels"]) for x in rep.get("choices", {}).get("sound", [])]
    right = got == (snd, rate, ch); info = f"{got[0]} {got[1]} Hz {got[2]} ch, {w.get('pictures')} pictures at {w.get('fps')}/{want:.3f}, offered {offered}"
    if not right:                                        # 8 kHz at 15 fps and 16 kHz at 30 fps are the same bytes: enough to offer it
        return n, n in UNDECIDABLE and (rate, ch) in offered, info + ("  (right one is offered)" if (rate, ch) in offered else "")
    with av.open(src) as c: true = b"".join(bytes(p) for p in c.demux(audio=0) if p.size and p.pos + p.size <= end)
    true = pcm16(true, snd).reshape(-1, ch)
    with av.open(out + "/audio.wav") as c: mine = np.concatenate([x.to_ndarray().reshape(-1, ch) for x in c.decode(audio=0)])
    # sound before the first usable picture is left out, and a few bytes may be lost at each end
    probe = mine[2000:2400]; at = next((i for i in np.flatnonzero((true[:len(true) - 400] == probe[0]).all(1)) if (true[i:i + 400] == probe).all()), None)
    if at is None: return n, False, info + ", samples differ"
    k = min(len(true) - at, len(mine) - 2000); same = (true[at:at + k] == mine[2000:2000 + k]).all(1).mean()
    ok = same > .99 and len(mine) > .97 * len(true) and abs(w["fps"] / want - 1) < 2e-4
    return n, bool(ok), info + f", samples equal {same:.1%}, {len(mine) / len(true):.1%} of the length"

if __name__ == "__main__":
    use = [c for c in CASES if not sys.argv[1:] or c[0] in sys.argv[1:]]; good = 0
    with ThreadPoolExecutor(4) as ex:
        for n, ok, m in ex.map(one, use): good += ok; print("PASS" if ok else "FAIL", n, m, flush=True)
    print(good, "of", len(use)); sys.exit(good != len(use))
