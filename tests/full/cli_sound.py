"""The C++ command line on sound other than AAC, against the originals and the prototype:
python tests/full/cli_sound.py [--exe FILE] [--out DIR] [-j N] [--part K/N] [names]
Files of tests/full/sound.py, old.py and real.py with H.264 pictures, cut at 80% without their index; more of them made here for
what the user can answer; and files without any such sound. Results of the prototype are kept in --out and used again."""
import argparse, glob, json, os, shutil, subprocess, sys, time
from collections import defaultdict
from threading import Lock
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
from real import cut as cut_real
from sound import CASES, H, TONES
from old import CASES as OLD
#        name           fps     sound        rate  channels of the source, options, what is right then: (rate, channels) or None for "asked"
T1, T2 = TONES.split("|")
SAME = f"{T1}+.016*sin(50*2*PI*t)"                       # two microphones that hear nearly the same
PHONE = [("qcelp", "Video_020306_001.3g2"), ("qcelp_2", "650vid.3g2"), ("amr_real", "Kylie_Live.3gp"), ("amr_wide_real", "redhotwb6.6.3gp")]      # recorded sound next to made-up pictures
MADE = [("low_8k", "15", "pcm_s16le", 8000, T1, [], None), ("low_8k", "15", "pcm_s16le", 8000, T1, ["--rate", "8000"], (8000, 1)), ("low_8k", "15", "pcm_s16le", 8000, T1, ["--fps", "15"], (8000, 1)),
        ("near", "25", "pcm_s16le", 48000, T1 + "|" + SAME, [], None), ("near", "25", "pcm_s16le", 48000, T1 + "|" + SAME, ["--channels", "2"], (48000, 2)),
        ("quad", "25", "pcm_s16le", 48000, "|".join((T1, T2, T1, T2)), ["--channels", "4"], (48000, 4)), ("fl32be", "25", "pcm_f32be", 48000, TONES, [], (48000, 2)), ("in32be", "30", "pcm_s32be", 44100, T1, [], (44100, 1)),
        ("wrong_hints", "25", "pcm_s16le", 48000, TONES, ["--rate", "11000", "--fps", "77"], (48000, 2)),
        ("unsolved", "25", "ac3", 48000, TONES, [], "missing")]
NONE = ["video_only"]

LOCKS = defaultdict(Lock)                               # several cases share a source and the prototype's result

def h264(path):
    import av
    try:
        with av.open(path) as c: return bool(c.streams.video) and c.streams.video[0].codec_context.name == "h264"
    except av.error.FFmpegError: return False            # broken from the start, nothing to compare with

def jobs():
    out = {}
    for n, v, *_ in CASES:
        if v is H: out[n] = (f"corpus/sound/{n}.mov", [], 0)
    for c in OLD:
        if c[4] == H: out[c[0]] = (f"corpus/old/{c[0]}.{c[1]}", [], 0)
    for f in sorted(glob.glob(ROOT + "/corpus/phone_dl/*.3[gG]*") + [x for x in glob.glob(ROOT + "/corpus/old_dl/*") if os.path.getsize(x) < 2e7]):
        if h264(f): out["real_" + os.path.basename(f)] = (f, [], 1)
    for n, f in PHONE: out[n] = ((n, "15", "copy", 0, f"{ROOT}/corpus/phone_dl/{f}"), [], 0)
    for n, fps, snd, rate, tones, args, want in MADE: out[" ".join([n, *args]).replace("--", "")] = ((n, fps, snd, rate, tones), args, want)
    out["api"] = ("low_8k", [], "api"); out["api aac"] = ("corpus/broken/cavlc_open28.bin", [], "api")
    return out | {n: (f"corpus/broken/{n}.bin", [], "none") for n in NONE}

def sound(path, end=None):
    """(rate, samples as stored, one row per channel)"""
    import av, numpy as np
    with av.open(path) as c:
        if not c.streams.audio: return None
        s = c.streams.audio[0].codec_context; out = []; ch = s.channels
        for p in c.demux(audio=0):
            if end is not None and p.size and p.pos + p.size > end: continue
            try: fs = p.decode()
            except av.error.FFmpegError: continue
            for f in fs: x = f.to_ndarray(); out.append(x if f.format.is_planar else x.reshape(-1, ch).T)
        return s.rate, np.concatenate(out, 1) if out else np.zeros((ch, 0))

def bits(x, n):
    """Whole numbers of n bits, cut off as the program does."""
    import numpy as np
    if x.dtype.kind == "f": return (np.clip(x, -1, 1).astype(float) * ((1 << n - 1) - 1)).astype(np.int32)
    return (x.astype(np.int64) << 32 - 8 * x.dtype.itemsize >> 32 - n).astype(np.int32)

def place(true, mine):
    """(where mine starts in true, share of equal samples from there on)"""
    import numpy as np
    n = mine.shape[1]
    for a in (n // 3, n // 2, n // 5):                   # a piece with something in it
        k = mine[:, a:a + 300]
        if k.shape[1] < 300 or not k.std(): continue
        for i in np.flatnonzero((true[:, :max(0, true.shape[1] - 300)] == k[:, :1]).all(0)):
            if (true[:, i:i + 300] == k).all():
                off = int(i) - a; lo, hi = max(0, -off), min(n, true.shape[1] - off)
                return off, float((true[:, off + lo:off + hi] == mine[:, lo:hi]).all(0).mean())
    return None, 0.

def pictures(path, n=None):
    import av
    out = []
    with av.open(path) as c:
        try:
            for f in c.decode(video=0):
                out.append(f.to_ndarray())
                if n and len(out) >= n: break
        except av.error.FFmpegError: pass
    return out

def compare(src, end, mine, proto, want):
    import av, numpy as np
    bad, msg = [], []; a, b = (json.load(open(f"{d}/report.json", encoding="utf-8")) for d in (mine, proto)); want = json.loads(want)
    if a["status"] != "recovered": return a["status"] == b["status"], f"{a['status']} {a.get('error', '')}, prototype {b['status']}"
    with av.open(src) as c:
        v = c.streams.video[0]; s = c.streams.audio[0].codec_context if c.streams.audio else None; fps = float(v.average_rate)
        whole = sum(1 for p in c.demux(v) if p.size and p.pos + p.size <= int(end)); kind = s and (s.name, s.rate, s.channels)
    if want == "missing": return "video" in a and "audio" not in a and a.get("missing") == "sound", f"{a['status']} sound {a.get('audio')} missing {a.get('missing')}"
    va, vb, sa, sb = a.get("video"), b.get("video"), a.get("audio"), b.get("audio"); got = sa and (sa["codec"], sa["rate"], sa["channels"]); py = sb and (sb["codec"], sb["rate"], sb["channels"])
    offered = {k: x["values"] for k, x in a.get("choices", {}).items() if k in ("rate", "channels", "fps")}
    msg.append(f"{va and va['pictures']} pictures at {va and va['fps']}/{fps:.3f} fps (prototype {vb and vb['fps']}), sound {got}, original {kind}, prototype {py}, offered {offered}")
    if not va: return False, "no pictures; " + msg[0]
    P, Q = pictures(src, whole), pictures(f"{mine}/recovered.mkv"); have = {q.tobytes() for q in Q}; same = sum(p.tobytes() in have for p in P); msg.append(f"exact pictures {same}/{len(P)}")
    if vb and va["pictures"] != vb["pictures"]: bad.append(f"{vb['pictures']} pictures in the prototype")
    if want is None:                                     # the bytes fit several versions: the right one must be offered
        for k, x in (("rate", kind[1]), ("channels", kind[2])):
            if got[1 if k == "rate" else 2] != x and x not in offered.get(k, []): bad.append(f"{k} {x} not offered")
        return not bad, "; ".join(bad + msg)
    ref = sound(src, int(end)) if kind else None
    if not ref or not ref[1].size:
        if got: bad.append("sound that is not there")
        return not bad, "; ".join(bad + msg)
    if isinstance(want, list): kind = (kind[0], *want)
    if got != kind and got != py: bad.append("wrong sound")
    if not got: return False, "; ".join(bad + ["no sound"] + msg)
    if want == 0 and abs(va["fps"] / fps - 1) > 2e-4 or want == 1 and vb and va["fps"] != vb["fps"]: bad.append("picture rate")
    if got[0] == "aac": return not bad, "; ".join(bad + msg)      # compared in cli.py
    full = 32 if got[0][-4:-2] == "32" else 24 if got[0][-4:-2] == "24" or got[0] == "alac" else 16
    for f in ("mkv", "mp4", "mov", "wav"):                      # FFmpeg reads the last frame of an MP4 short if the sound starts late
        r, x = sound(f"{mine}/{'audio' if f == 'wav' else 'recovered'}.{f}"); n = 16 if f == "wav" else min(full, 24) if f == "mp4" else full; n = 24 if n == 32 and x.dtype.kind == "f" else n
        off, eq = place(bits(ref[1], n), bits(x, n)) if len(x) == len(ref[1]) else (None, 0); msg.append(f"{f} {r} Hz: {eq:.2%} of {x.shape[1]} samples equal at {n} bit from {off} on")
        if r != got[1] or eq < .99 or not -(.1 * r if f in ("mp4", "mov") else 1024) <= x.shape[1] - sa["samples"] <= 1024: bad.append(f"sound in {f} (report: {sa['samples']} samples)")
        if want == 0 and x.shape[1] < .97 * ref[1].shape[1]: bad.append(f"{f} too short")
    if sb and py == got:
        r, y = sound(f"{proto}/audio.wav"); po, pe = place(bits(ref[1], 16), bits(y, 16)); msg.append(f"prototype {pe:.2%} of {y.shape[1]} from {po} on")
        if po is not None and off is not None and abs(po - off) > 8: bad.append("starts elsewhere than in the prototype")
    return not bad, "; ".join(bad + msg)

def run(name, job, a):
    src, args, want = job
    if want == "api":                                    # questions with sound samples, late answers, output into memory
        f = os.path.join(ROOT, src)
        if src in jobs(): run(src, jobs()[src], a); f = f"{a.out}/{src}/input.bin"
        r = subprocess.run([os.path.join(os.path.dirname(a.exe), "recover_api_test"), f], capture_output=True, text=True, timeout=300)
        return name, not r.returncode and "asked rate" in r.stdout, "; ".join(x for x in r.stdout.splitlines() + r.stderr.splitlines() if x[:4] != "PASS")
    work = os.path.join(a.out, name.replace(" ", "_")); mine, f = work + "/cpp", work + "/input.bin"; os.makedirs(work, exist_ok=True); shutil.rmtree(mine, ignore_errors=True)
    if isinstance(src, tuple):
        n, fps, snd, rate, tones = src; src = f"{a.out}/{n}.mov"; tmp = f"{work}/source.mov"
        with LOCKS[n]:
          if not os.path.exists(src):
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s=640x480:r={fps}:d=8", *(["-f", "lavfi", "-i", f"aevalsrc='{tones}':s={rate}:d=8"] if rate else ["-i", tones]), "-map", "0:v", "-map", "1:a", "-c:v", *H, "-c:a", snd, "-shortest", tmp], check=True); os.replace(tmp, src)
    else: src = os.path.join(ROOT, src)
    if want == "none": f = src; end = 0
    else: data, end, _ = (cut_real if want == 1 and name[:5] == "real_" else cut)(open(src, "rb").read()); open(f, "wb").write(data)
    t = time.time(); r = subprocess.run([a.exe, f, "-o", mine, "--container", "mkv", "--wav", *args], capture_output=True, text=True, encoding="utf-8", timeout=300); t = time.time() - t
    if r.returncode not in (0, 1): return name, False, f"exit code {r.returncode} {r.stderr.strip()}"
    if want == "none": rep = json.load(open(mine + "/report.json", encoding="utf-8")); return name, "audio" not in rep, f"{t:.1f} s {rep['status']} sound {rep.get('audio')} missing {rep.get('missing')}"
    for e in ("mp4", "mov"):                             # the sound is stored differently in each kind
        q = subprocess.run([a.exe, f, "-o", work + "/other", "--container", e, *args], capture_output=True, text=True, encoding="utf-8", timeout=300)
        if q.returncode != r.returncode: return name, False, f"{e}: exit code {q.returncode} {q.stderr.strip()}"
        if os.path.exists(f"{work}/other/recovered.{e}"): os.replace(f"{work}/other/recovered.{e}", f"{mine}/recovered.{e}")
    first = name.split(" ")[0] if args else name; proto = os.path.join(a.out, first, "py"); s = "kept"
    with LOCKS[first]:
      if not os.path.exists(proto + "/report.json"):
        s = time.time(); p = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", proto], cwd=ROOT, capture_output=True, text=True, timeout=300); s = f"{time.time() - s:.1f} s"
        if p.returncode: return name, False, "prototype: " + p.stderr.strip()[-300:]
    g = subprocess.run([sys.executable, __file__, "--compare", src, str(end), mine, proto, json.dumps(want)], capture_output=True, text=True, timeout=300)
    return name, g.returncode == 0, f"{t:.1f} s (prototype {s}) " + (g.stdout.strip() or g.stderr.strip()[-600:])

if __name__ == "__main__":
    if sys.argv[1:2] == ["--compare"]:
        ok, m = compare(*sys.argv[2:]); print(m); sys.exit(not ok)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--out", default=f"{ROOT}/out/cli_sound"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out = os.path.abspath(a.out); k, n = map(int, a.part.split("/")); os.environ.setdefault("UNCORRUPT_THREADS", "3")
    all_ = jobs(); names = [x for x in all_ if not a.names or any(x.startswith(y) for y in a.names)][k - 1::n]
    with ThreadPoolExecutor(a.j) as ex: res = list(ex.map(lambda x: run(x, all_[x], a), names))
    for x, ok, m in res: print("PASS" if ok else "FAIL", x, m)
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
