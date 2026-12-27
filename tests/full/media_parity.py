"""Compare the C++ layer over FFmpeg (core/media) with the prototype: python tests/full/media_parity.py [-j N] [words in case names]
Needs build_media/, see core/media/CMakeLists.txt; UNCORRUPT_MEDIA_PARITY names another program."""
import os, random, struct, subprocess, sys, tempfile, time, zlib
from concurrent.futures import ProcessPoolExecutor, as_completed
from fractions import Fraction
import av, av.logging
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE)); sys.path.insert(0, ROOT)
from uncorrupt import audio, mux, nal, search
from uncorrupt.h264 import Config, judge
EXE = os.environ.get("UNCORRUPT_MEDIA_PARITY") or os.path.join(ROOT, "build_media", "core", "media", "media_parity" + ".exe" * (os.name == "nt"))
X264 = dict(weighted_pred=1, weighted_bipred=2, nref0=3, chroma_qp=-2)
# settings the prototype finds for these files, and the picture rate
FILES = {"x264_nosei": (Config(54, 30, init_qp=28, crop_right=10, **X264), 25),
         "cavlc_crf31": (Config(50, 38, cabac=0, init_qp=31, crop_bottom=8, **X264), 24),
         "x264_interl": (Config(45, 36, log2_poc=9, frame_mbs_only=0, init_qp=23, **X264 | dict(weighted_pred=0)), 25),
         "x264_slices": (Config(init_qp=23, **X264 | dict(nref0=2)), 30),
         "x264_baseline": (Config(40, 23, poc_type=2, log2_poc=4, cabac=0, init_qp=23, t8x8=0, crop_bottom=8, full_range=1, **X264 | dict(weighted_pred=0)), 30),
         "nvenc": (Config(120, 68, log2_frame_num=8, log2_poc=8, nref0=3, crop_bottom=8), 30),
         "cavlc_mandel": (Config(44, 30, cabac=0, init_qp=21, full_range=1, **X264), 25),
         "aac_only": (None, 0)}

def pack(items): return struct.pack("<I", len(items)) + b"".join(struct.pack("<I", len(x)) + x for x in items)
def run(*a):
    r = subprocess.run([EXE, *map(str, a)], capture_output=True, text=True, timeout=100)
    return r.stdout.splitlines() if r.returncode == 0 else [f"failed {r.returncode}: {(r.stdout + r.stderr).strip()[-300:]}"]

def load(name):
    """Pictures, and the pieces between them."""
    data = open(f"{ROOT}/corpus/broken/{name}.bin", "rb").read()
    if FILES[name][0] is None: return [], [data]
    units = nal.length_prefixed(data); gaps, p = [], 0
    for a, b, _ in units + [(len(data), 0, b"")]:
        if a > p: gaps.append(data[p:a])
        p = b
    return search.pictures([u for _, _, u in units]), gaps

def flat(f):
    """The visible bytes of a decoded picture."""
    return b"".join(np.frombuffer(p, np.uint8).reshape(p.height, -1)[:, :p.width].tobytes() for p in f.planes)

def show(v):
    pixels = 0; words = 0
    for f in v.images: pixels = zlib.crc32(flat(f), pixels)
    for m in v.log: words = zlib.crc32(m.encode() + b"\n", words)
    return f"{v.frames} {v.bad_frames} {v.concealed} {v.errors} {v.total} {len(v.images)} {pixels:08x} {len(v.log)} {words:08x}"

def judges(name, tmp):
    c = FILES[name][0]; pics = load(name)[0][:30]; rnd = random.Random(name)
    # some damage, so that right settings have something to complain about too
    hurt = [list(p) for p in pics]
    for i in range(20, len(hurt), 4):
        u = bytearray(hurt[i][-1]); k = len(u) // 2
        for j in range(k, min(len(u), k + 20)): u[j] = rnd.randrange(3, 256)
        hurt[i][-1] = bytes(u)
    sets = [c, c.with_(init_qp=c.init_qp + 3), c.with_(init_qp=c.init_qp - 9), c.with_(cabac=1 - c.cabac), c.with_(width_mbs=c.width_mbs - 1), c.with_(width_mbs=c.width_mbs + 6),
            c.with_(width_mbs=256, height_mbs=10), c.with_(nref0=1), c.with_(t8x8=1 - c.t8x8), c.with_(log2_frame_num=c.log2_frame_num + 1)]
    wants, bad = 0, []; notes = []
    for kind, ps in (("whole", pics), ("damaged", hurt)):
        want = [show(judge(x, ps, keep=True, log=True)) for x in sets]
        open(f"{tmp}/p", "wb").write(pack([pack(p) for p in ps])); open(f"{tmp}/s", "wb").write(pack([struct.pack("<II", x.width_mbs, x.height_mbs) + x.headers() for x in sets]))
        got = run("judge", f"{tmp}/p", f"{tmp}/s")
        alone = [x[6:] for x in got if x.startswith("alone ")]
        bad += [f"{kind} setting {i}: {a} | {b}" for i, (a, b) in enumerate(zip(want, alone)) if a != b]
        if len(alone) != len(want) or not got[-1].startswith("parallel") or got[-1].split()[2] != "0": bad.append(f"{kind}: {got[-1]}")
        wants += len(want); notes.append(want[0].split()[:4])
    return not bad, "; ".join(bad) or f"{wants} verdicts, pictures and messages equal, 8 threads equal; right settings (frames bad concealed errors): whole {' '.join(notes[0])}, damaged {' '.join(notes[1])}"

def dirty(gaps):
    """The same sound among other things."""
    rnd = random.Random(5); out = []
    for i, g in enumerate(gaps[:40]):
        if i % 3 == 0: g = rnd.randbytes(37) + g
        if i % 3 == 1: g = g + bytes(300) + g[:len(g) // 2]
        if i % 5 == 0: g = g[:len(g) // 3] + rnd.randbytes(9) + g[len(g) // 3 + 9:]
        out.append(g)
    return out

def sound(name, how, tmp):
    gaps = load(name)[1]; gaps = dirty(gaps) if how == "dirty" else gaps
    if how == "one": gaps = [b"".join(gaps)[:60000]]     # a single long piece takes another way through the search
    if how == "none": gaps = [random.Random(i).randbytes(3000) for i in range(6)]
    data = pack(gaps); open(f"{tmp}/g", "wb").write(data); got = run("aac", f"{tmp}/g"); t = audio.find_aac(gaps)
    if t is None: return got == ["none"], f"nothing found by either: {got[0]}"
    if len(got) != 8: return False, f"prototype found sound, but: {got[0]}"
    rate, ch = t["rates"][0], t["channels"]; dec = audio.Aac(rate, ch); lead = {0, 1} if ch == 1 else {0x20, 0x21}
    at, p = [], 4
    for g in gaps: at.append(p + 4); p += 4 + len(g)
    walk = [(a + s, e - s) for a, g in zip(at, gaps) for s, e in dec.walk(g, lead)]
    ints = lambda i: [int(x) for x in got[i].split()[1:]]
    spans = lambda i: [tuple(map(int, x.split(":"))) for x in got[i].split()[1:]]
    pcm = audio.aac(t["runs"], rate, ch); pcm = (np.clip(np.concatenate(pcm, axis=1), -1, 1) * 32767).astype(np.int16)
    want = f"pcm {pcm.shape[1]} {zlib.crc32(pcm.T.tobytes()):08x}"
    head = got[0].split(); runs = [data[a:a + n] for a, n in spans(3)]; frames = spans(4)
    tests = dict(channels=int(head[1]) == ch, share=float(head[2]) == t["clean"], rates=ints(1) == t["rates"], counts=ints(2) == t["counts"], runs=runs == t["runs"], boundaries=spans(5) == walk,
                 samples=got[6] == want, **({"cut into frames": len(frames) == sum(t["counts"]) and b"".join(data[a:a + n] for a, n in frames) == b"".join(runs) and got[7] == want} if how == "clean" else {}))
    bad = [k for k, ok in tests.items() if not ok]
    return not bad, ("differs in " + ", ".join(bad) + f": {got[6]} {got[7]} want {want}" if bad else f"{sum(t['counts'])} frames, {ch} ch, rates {t['rates']}, {t['clean']:.1%} of the gaps, {len(walk)} boundaries, {pcm.shape[1]} samples equal")

def look(path):
    """Everything a player sees: packets, pictures, sound."""
    with av.open(path) as c:
        v, a = c.streams.video[0], c.streams.audio[0] if c.streams.audio else None
        packets = [(float(p.pts * p.time_base), -1.0 if p.dts is None else float(p.dts * p.time_base), p.size, p.is_keyframe) for p in c.demux(v) if p.size]
        info = v.average_rate, v.guessed_rate, v.width, v.height, v.pix_fmt, v.codec_context.color_range, v.codec_context.profile, bytes(v.codec_context.extradata)
    with av.open(path) as c: pics = [(f.time, zlib.crc32(flat(f))) for f in c.decode(video=0)]
    if a is None: return packets, info, pics, None, None
    with av.open(path) as c:
        fs = list(c.decode(audio=0)); x = [f.to_ndarray() for f in fs]
        x = [(np.clip(y, -1, 1) * 32767).astype(np.int16) if y.dtype.kind == "f" else y.reshape(-1, f.layout.nb_channels).T for f, y in zip(fs, x)]
    return packets, info, pics, fs[0].time, np.concatenate(x, axis=1)

def singles(dec, r):
    """Like Aac.length, but also for frames under 6 bytes, which are common in silence."""
    p = 0
    while p < len(r):
        lo, hi = 0, min(len(r) - p, 2048)
        if not dec.feed(r[p:p + hi])[1]: break
        while hi - lo > 1:
            m = (lo + hi) // 2
            if dec.feed(r[p:p + m])[1]: hi = m
            else: lo = m
        yield r[p:p + hi]; p += hi

def written(name, ext, codec, fps, skip, tmp):
    c, usual = FILES[name]; pics, gaps = load(name); first = next(i for i, p in enumerate(pics) if p[0][0] & 31 == 5); pics = pics[first:]
    rate = Fraction(fps or usual).limit_denominator(1001); order = mux.order(pics, c); delay = max(i - p for i, p in enumerate(order))
    pcm = sr = None; extra = []
    if codec:
        t = audio.find_aac(gaps); sr = t["rates"][0]; ch = t["channels"]
        pcm = (np.clip(np.concatenate(audio.aac(t["runs"], sr, ch), axis=1), -1, 1) * 32767).astype(np.int16)
        if codec == "aac": dec = audio.Aac(sr, ch); s = pack([f for r in t["runs"] for f in singles(dec, r)])
        else: s = pcm.T.tobytes()
        open(f"{tmp}/a", "wb").write(s); extra = [codec, f"{tmp}/a", sr, ch, skip]
    head = c.with_(reorder=max(0, min(delay, c.max_refs))).headers()
    for f, b in (("p", pack([pack(p) for p in pics])), ("h", head), ("o", struct.pack(f"<{len(order)}q", *order))): open(f"{tmp}/{f}", "wb").write(b)
    got = run("write", f"{tmp}/new.{ext}", f"{tmp}/p", f"{tmp}/h", f"{tmp}/o", rate.numerator, rate.denominator, *extra)
    if not got or not got[0].startswith("written"): return False, str(got)
    mux.write(f"{tmp}/old.{ext}", c, pics, fps or usual, None if pcm is None else pcm[:, skip:], sr or 0)
    a, b = look(f"{tmp}/old.{ext}"), look(f"{tmp}/new.{ext}"); bad = []; note = ""
    if len(b[0]) != len(pics) or len(b[2]) != len(pics): bad.append(f"{len(b[0])} packets, {len(b[2])} pictures of {len(pics)}")
    base = b[2][0][0] - a[2][0][0] if skip and codec == "aac" else 0      # a sound start before zero may move the whole file
    near = lambda x, y, eps=1e-9: len(x) == len(y) and all(abs(q - p - base) <= eps for p, q in zip(x, y))
    slack = 1.1e-3 if base else 1e-9
    if not near([p[0] for p in a[0]], [p[0] for p in b[0]], slack) or not near([p[1] for p in a[0] if p[1] >= 0], [p[1] for p in b[0] if p[1] >= 0], slack): bad.append("packet times")
    if [p[2:] for p in a[0]] != [p[2:] for p in b[0]]: bad.append("packet sizes or key flags")
    if [p[1] for p in a[2]] != [p[1] for p in b[2]]: bad.append("pixels")
    if not near([p[0] for p in a[2]], [p[0] for p in b[2]], slack): bad.append("picture times")
    names = "average rate, guessed rate, width, height, format, range, profile, parameter sets".split(", ")
    for n, x, y in zip(names, a[1], b[1]):
        if x != y: bad.append(f"{n}: prototype {x}, here {y}") if "rate" not in n or abs(float(y) - rate) > 1e-3 else None; note += f", {n} {x} in the prototype and {y} here" * ("rate" in n)
    if codec:
        x, y = a[4], b[4]; t0, t1 = a[3], b[3] - base
        if codec == "aac" and skip:                      # starts on a whole frame before the cut, or is trimmed there by the player
            lag = round((t0 - t1) * sr); lost = x.shape[1] + lag - y.shape[1]
            m = min(x.shape[1], y.shape[1] - max(0, lag)); k = 2048      # the first frame lacks its neighbour
            best = min((np.abs(x[:, k:k + 8000].astype(int) - y[:, k + j:k + j + 8000]).max(), j) for j in range(max(0, lag - 48), lag + 49))
            if best[0] > 1 or abs(best[1] - lag) > sr // 900 + 1: bad.append(f"cut sound: offset {best} expected {lag}")
            note += f", sound cut by {skip} lines up within {abs(best[1] - lag)} samples"
        elif x.shape != y.shape and codec == "aac" and ext == "mp4" and delay and (y == pcm).all(): note += f", of the prototype's own file ffmpeg plays only {x.shape[1]}"      # its MP4 reader takes the start delay off a long last packet
        elif x.shape != y.shape or (x != y).any(): bad.append(f"samples {x.shape} {y.shape}")
        elif abs(t0 - t1) > 1e-9: bad.append(f"sound starts at {t0} and {t1}")
        note = f", {y.shape[1]} samples" + note
    original = [zlib.crc32(flat(f)) for f in av.open(__import__('glob').glob(f"{ROOT}/corpus/src/{name}.*")[0]).decode(video=0)]
    same = sum(p == q[1] for p, q in zip(original, b[2]))
    return not bad, "; ".join(bad) or f"{len(pics)} pictures at {rate}, delay {delay}, times and pixels equal, {same} of {len(original)} equal to the intact original{note}"

def rates(tmp):
    rnd = random.Random(2); fs = [*map(float, audio.FPS), 29.97, 23.98, 59.94, 14.985, 7.5, 1 / 3, 240000 / 1001] + [rnd.uniform(1, 300) for _ in range(300)]
    want = [Fraction(f).limit_denominator(1001) for f in fs]; got = [Fraction(x) for x in run("rate", *map(repr, fs))]
    return got == want, f"{sum(a == b for a, b in zip(got, want))} of {len(fs)} picture rates as fractions equal"

CASES = [("rate",)] + [("judge", n) for n in ("x264_nosei", "cavlc_crf31", "x264_interl", "x264_slices", "x264_baseline", "nvenc")]
CASES += [("aac", n, h) for n, h in (("x264_nosei", "clean"), ("cavlc_mandel", "clean"), ("x264_baseline", "clean"), ("nvenc", "dirty"), ("cavlc_crf31", "one"), ("aac_only", "clean"), ("aac_only", "none"))]
CASES += [("write", *x) for x in (("x264_nosei", "mkv", "pcm", None, 0), ("x264_nosei", "mp4", "pcm", None, 0), ("cavlc_crf31", "mkv", "aac", None, 0), ("cavlc_crf31", "mp4", "aac", None, 0),
          ("x264_interl", "mkv", None, 30000 / 1001, 0), ("x264_baseline", "mp4", "aac", 24000 / 1001, 0), ("cavlc_crf31", "mkv", "pcm", None, 7001), ("cavlc_crf31", "mkv", "aac", None, 7001), ("x264_baseline", "mkv", "aac", None, 7001), ("x264_baseline", "mp4", "aac", None, 7001))]

def one(case):
    av.logging.set_level(av.logging.INFO); av.logging.set_skip_repeated(False)      # as the prototype's main program does; otherwise nothing is captured
    t = time.time()
    with tempfile.TemporaryDirectory(prefix="media_parity_") as tmp:
        try: ok, m = dict(rate=rates, judge=judges, aac=sound, write=written)[case[0]](*case[1:], tmp)
        except Exception as e: ok, m = False, f"{type(e).__name__} at line {e.__traceback__.tb_next.tb_lineno}: {e}"
    return " ".join(str(x) for x in case if x), ok, m, time.time() - t

if __name__ == "__main__":
    a = sys.argv[1:]; n = 6
    if a[:1] == ["-j"]: n = min(6, int(a[1])); a = a[2:]
    use = [c for c in CASES if all(w in " ".join(map(str, c)) for w in a)]; good, t0 = 0, time.time()
    with ProcessPoolExecutor(n) as ex:
        for f in as_completed([ex.submit(one, c) for c in use]):
            c, ok, m, t = f.result(); good += ok; print("PASS" if ok else "FAIL", f"{c} ({t:.1f}s): {m}", flush=True)
    print(f"{good} of {len(use)} in {time.time() - t0:.0f}s"); sys.exit(good != len(use))
