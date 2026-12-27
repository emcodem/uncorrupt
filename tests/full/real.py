"""Real recordings of old phones and cameras (corpus/phone_dl, corpus/old_dl), cut at 80% without the index and compared exactly.
From https://samples.ffmpeg.org/mobileVideo_3gp/ and https://github.com/drewnoakes/metadata-extractor-images"""
import glob, json, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import av
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]

def cut(b, share=.8):
    """Index gone and the last fifth of the recording missing; phones may write several stretches of media."""
    p, boxes = 0, []
    while p + 8 <= len(b):
        n = int.from_bytes(b[p:p + 4], "big") or len(b) - p; n = int.from_bytes(b[p + 8:p + 16], "big") if n == 1 else n
        if n < 8: break
        boxes.append((b[p + 4:p + 8], p, min(len(b), p + n))); p += n
    media = [x for x in boxes if x[0] == b"mdat"]; end = media[0][1] + int((media[-1][2] - media[0][1]) * share)
    return b"".join(b[a:min(z, end)] for t, a, z in boxes if t != b"moov" and a < end), end, None

def frames(p, n=None):
    out = []
    with av.open(p) as c:
        try:
            for f in c.decode(video=0):
                out.append((None if f.pts is None else float(f.pts * f.time_base), f.to_ndarray()))
                if n and len(out) >= n: break
        except av.error.FFmpegError: pass
    return out

def packets(p, end=None):
    """Sound packets as stored, those which are complete in the broken file."""
    with av.open(p) as c: return [bytes(k) for k in c.demux(audio=0) if k.size and (end is None or k.pos + k.size <= end)] if c.streams.audio else []

def one(path):
    n = os.path.splitext(os.path.basename(path))[0]; out = f"{ROOT}/out/real_{n}"; os.makedirs(out, exist_ok=True)
    try:
        data, end, _ = cut(open(path, "rb").read())
        with av.open(path) as c:
            sv = next(iter(c.streams.video), None); sa = next(iter(c.streams.audio), None); kind = f"{sv and sv.codec_context.name}+{sa and sa.codec_context.name}"; rate = float(sv.average_rate); snd = sa and (sa.codec_context.name, sa.codec_context.sample_rate, sa.codec_context.channels)
            whole = sum(1 for p in c.demux(sv) if p.size and p.pos + p.size <= end)
    except Exception as e: return n, False, f"cannot prepare: {e!r}"
    if whole < 5: return n, True, f"skipped: {kind}, {whole} pictures"
    f = out + "/broken.bin"; open(f, "wb").write(data); t = time.time()
    try: r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=int(os.environ.get("LIMIT", 50)))
    except subprocess.TimeoutExpired: return n, False, f"{kind} timeout"
    t = time.time() - t
    if r.returncode: return n, False, f"{kind} " + r.stderr.strip()[-160:].replace("\n", " ")
    rep = json.load(open(out + "/report.json")); w, s = rep.get("video"), rep.get("audio")
    if not w: return n, False, f"{kind} {t:.1f}s {rep['status']} {rep['formats']} no video, sound {s and s['codec']}"
    P, Q = frames(path, whole), frames(rep["outputs"][0]); h = {q[1].tobytes() for q in Q}; same = sum(p[1].tobytes() in h for p in P)
    got = s and (s["codec"], s["rate"], s["channels"]); late = max((abs((q[0] or 0) - Q[0][0] - (p[0] or 0) + P[0][0]) for p, q in zip(P, Q)), default=0) if P and Q else None
    ok = same >= .97 * len(P) and (got == snd or not packets(path, end)) and late is not None and late < .25
    return n, bool(ok), f"{kind} {t:.1f}s {w['width']}x{w['height']}, exact pictures {same}/{len(P)} (got {len(Q)}), fps {w['fps']}/{rate:.3f}, timing off by {'?' if late is None else f'{late:.2f} s'}, sound {got} want {snd}, {s['samples'] / s['rate'] if s else 0:.1f} s"

if __name__ == "__main__":
    fs = sorted(glob.glob(ROOT + "/corpus/phone_dl/*.3g*") + glob.glob(ROOT + "/corpus/phone_dl/*.3G*") + [x for x in glob.glob(ROOT + "/corpus/old_dl/*") if os.path.getsize(x) < 2e7]); fs = list(dict.fromkeys(map(os.path.normcase, fs))); good = 0
    fs = [f for f in fs if not sys.argv[1:] or any(a.lower() in os.path.basename(f) for a in sys.argv[1:])]
    with ThreadPoolExecutor(4) as ex:
        for n, ok, m in ex.map(one, fs): good += ok; print("PASS" if ok else "FAIL", n, m, flush=True)
    print(good, "of", len(fs)); sys.exit(good != len(fs))
