"""What cameras add, on the C++ command line: python tests/full/cli_camera.py [--proto DIR] [--exe FILE] [--out DIR] [-j N] [--part K/N] [names]
gopro_*   labels in front of every sample: against the prototype and the original, with telemetry
sony_*    scaling tables of the camera, and the same with those of the model left out (sony_*_unknown): the report has to say so
like_*    a reference file, a fitting or a wrong one
stored_*  decoder settings that are still in the file: whole recordings, streams with start codes, a foreign index
foreign_* settings of another recording that differ in a single point: they must do no harm
Names may be the beginning of such names. The prototype's results are kept in --out and used again."""
import argparse, glob, json, os, shutil, struct, subprocess, sys, time, zlib
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE)); C = f"{ROOT}/corpus"
sys.path.insert(0, HERE)
from gopro import cut
SONY = {"a7m3": ("old_dl/sony_a7m3.mp4", "ILCE-7M3"), "a7s": ("incoming_sony/ilce7s_zenodo/C0157.MP4", "ILCE-7S"), "a7s2": ("incoming_sony/ilce7sm2_archive/clip.mp4", "ILCE-7SM2")}
LOOK = 90                                                # pictures compared in long recordings
# what the foreign settings were made with; the broken file has none of it
X4 = {"plain": "", "chroma": "chroma-qp-offset=6", "matrices": "cqm=jvt", "refs": "ref=1", "poc": "bframes=0", "cavlc": "cabac=0", "weights": "weightp=0", "distance": "weightb=0"}
X5 = {"plain": "", "chroma": "cbqpoffs=6:crqpoffs=6", "matrices": "scaling-list=default", "refs": "ref=1", "blocks": "ctu=32", "signs": "signhide=0", "smooth": "strong-intra-smoothing=0"}
FOREIGN = [("x264", "plain", k) for k in X4 if k != "plain"] + [("x264", "chroma", "plain"), ("x264", "matrices", "plain"), ("x264", "distance", "plain"), ("x264", "cavlc", "contrast"), ("x265", "chroma", "plain"), ("x265", "matrices", "plain")] + [("x265", "plain", k) for k in X5 if k != "plain"]

def names():
    base = lambda d: sorted(os.path.splitext(os.path.basename(x))[0] for x in glob.glob(f"{C}/{d}"))
    import like
    out = ["gopro_" + n for n in base("gopro_dl/*.mp4")] + ["gopro_camera_" + n for n in base("camera_dl/hero*")] + [f"sony_{n}{u}" for u in ("", "_unknown") for n in SONY]
    out += [f"like_{n}_by_{r}_{int(s * 100)}" for n, r, s in like.CASES]
    src = [n for n in base("src/*.m*") if n.startswith(("x264_", "cavlc_", "nvenc", "qsv", "openh264", "mediafound", "video_only", "hevc_"))]
    out += [f"stored_{k}_{n}" for n in src for k in ("whole", "stream")] + [f"stored_index_{n}" for n in src[::3]]
    # the visible size is told only by the index; matrices of the standard at a small size
    out += ["stored_whole_hero5", "stored_whole_karma", "stored_whole_x265_small_b"]
    return out + [f"foreign_{c}_{a}_by_{b}" for c, a, b in FOREIGN]

def boxes(b):
    p = 0
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8])
        if n == 1: n = struct.unpack(">Q", b[p + 8:p + 16])[0]
        n = n or len(b) - p; yield t, p, n; p += n

def once(path, make):
    """A file several cases need, made by whoever comes first."""
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True); tmp = f"{path}.{os.getpid()}.{time.time_ns()}{os.path.splitext(path)[1]}"; make(tmp)
        try: os.replace(tmp, path)
        except OSError: os.remove(tmp)
    return path

def ffmpeg(*a): subprocess.run(["ffmpeg", "-v", "error", "-y", *a], check=True, capture_output=True)

def clip(out, codec, kind):
    """The same scene with one setting changed. Two seconds with a keyframe every half, so that colours can be compared."""
    opt = {"contrast": "cabac=0:crf=40"}.get(kind) or (X4 if codec == "x264" else X5)[kind]; p = ":".join(x for x in ("keyint=15:min-keyint=15:scenecut=0", opt, "log-level=error:pools=2" if codec == "x265" else "threads=2") if x)
    return once(f"{out}/clips/{codec}_{kind}.mp4", lambda f: ffmpeg("-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=3,noise=alls=6:allf=t", "-f", "lavfi", "-i", "sine=440:d=3", "-c:v", "lib" + codec, f"-{codec}-params", p, "-pix_fmt", "yuv420p", "-c:a", "aac", f))

def make(name, a, work):
    """(broken file, original, end of what is left of it or None, options, environment)"""
    f = f"{work}/broken.bin"; kind, rest = name.split("_", 1); opt, env, end = ["--ignore-headers"], {}, None
    def write(b): once(f, lambda t: open(t, "wb").write(b))
    if kind in ("gopro", "sony"):
        src = glob.glob(f"{C}/camera_dl/{rest[7:]}.*" if rest.startswith("camera_") else f"{C}/gopro_dl/{rest}.*")[0] if kind == "gopro" else f"{C}/{SONY[rest.split('_')[0]][0]}"
        b = open(src, "rb").read(); share = .8 if kind == "gopro" else min(.8, (100 << 20) / next(n for t, _, n in boxes(b) if t == b"mdat"))
        b, end, _ = cut(b, share); write(b)
        if rest.endswith("_unknown"): env["UNCORRUPT_WITHOUT_TABLES"] = SONY[rest.split("_")[0]][1]
    elif kind == "like":
        import like
        n, ref, share = next(c for c in like.CASES if rest == f"{c[0]}_by_{c[1]}_{int(c[2] * 100)}"); src, ref = like.make(n, "a"), like.make(ref, "b")
        b, end, _ = cut(open(src, "rb").read(), share); write(b); opt += ["--reference", ref]
    elif kind == "stored":
        how, n = rest.split("_", 1); src = next(x for d in ("src", "gopro_dl", "like") for x in glob.glob(f"{C}/{d}/{n}.*")); opt = []
        if how == "whole": return src, src, None, opt, env
        if how == "stream": once(f, lambda t: ffmpeg("-i", src, "-map", "0:v", "-c", "copy", "-f", "hevc" if n.startswith("hevc") else "h264", t))
        else:                                            # the index lies behind the pictures, and both were cut
            b = open(src, "rb").read(); x = {t: b[p:p + k] for t, p, k in boxes(b)}; m = x[b"mdat"]; write(m[:len(m) // 2] + bytes(5000) + x[b"moov"][:max(2000, len(x[b"moov"]) // 2)])
    else:
        c, x = rest.split("_", 1); x, y = x.split("_by_"); src = clip(a.out, c, x); opt = []
        moov = lambda p: next(b[q:q + k] for b in [open(p, "rb").read()] for t, q, k in boxes(b) if t == b"moov")
        b = open(src, "rb").read(); write(moov(clip(a.out, c, y)) + b"".join(b[q:q + k] for t, q, k in boxes(b) if t != b"moov"))
    return f, src, end, opt, env

def marks(path, limit=10 ** 6):
    import av
    out = []
    with av.open(path) as c:
        s = c.streams.video[0]; s.codec_context.thread_type = "AUTO"
        for p in c.demux(s):
            try: out += [(f.format.name.replace("yuvj", "yuv"), f.width, f.height, int(f.color_range), zlib.crc32(f.to_ndarray().tobytes())) for f in p.decode()]
            except av.error.FFmpegError: pass
            if len(out) >= limit: break
    return out[:limit]

def rate(path):
    import av
    with av.open(path) as c: return float(c.streams.video[0].average_rate)

def whole(path, end):
    import av
    with av.open(path) as c: return sum(1 for p in c.demux(video=0) if p.size and p.pos + p.size <= end)

def load(d): return json.load(open(f"{d}/report.json", encoding="utf-8"))

def exact(x, w):
    """Pictures at their place, and how many are the original's at all"""
    k = {i[-1] for i in w}; return sum(p[:3] == q[:3] and p[-1] == q[-1] for p, q in zip(x, w)), sum(p[-1] in k for p in x)

def judge(name, mine, proto, src, end):
    kind, rest = name.split("_", 1); r = load(mine); v, s = r.get("video"), r.get("audio"); bad, msg = [], []
    if not v: return False, f"{r['status']} {r['uncertain']}"
    limit = LOOK if kind in ("gopro", "sony") else 10 ** 6; x, w = marks(r["outputs"][0], limit), marks(src, limit); n = min(len(w), whole(src, end)) if end else len(w); w = w[:n]
    at, some = exact(x, w); fps = rate(src); msg.append(f"{v['width']}x{v['height']} {v['pictures']} pictures, exact {at}/{len(w)}, fps {v['fps']}/{fps:.3f}")
    need = lambda ok, what: ok or bad.append(what)
    p = load(proto) if proto else {}; pv, ps = p.get("video"), p.get("audio")
    if pv:
        y = marks(p["outputs"][0], limit); same = sum(a == b for a, b in zip(x, y)); q = exact(y, w)[0]; msg.append(f"{same}/{max(len(x), len(y))} as from the prototype")
        if same < max(len(x), len(y)): need(at >= q and len(x) >= len(y) - 1, f"worse than the prototype, which has {q} exact")
        need(v["pictures"] >= pv["pictures"], f"the prototype has {pv['pictures']} pictures"); need(abs(v["fps"] / pv["fps"] - 1) < 3e-4 or abs(v["fps"] / fps - 1) < 3e-4, f"the prototype has {pv['fps']} fps")
        if ps and ps["codec"] == "aac" and need(s, "no sound") is True: d = [k for k in ("codec", "rate", "channels") if s[k] != ps[k]]; need(not d and abs(s["samples"] - ps["samples"]) <= 1024, f"sound {s} instead of {ps}")
        elif ps and not s: msg.append(f"no sound yet ({ps['codec']})")
    if kind == "gopro":
        need(r.get("labels") == "gopro", "no labels"); need(open(f"{mine}/telemetry.gpmf", "rb").read() == open(f"{proto}/telemetry.gpmf", "rb").read(), "telemetry"); need(at == len(w), "pictures")
        need(r.get("camera"), "no name of the camera"); msg.append(f"camera {r.get('camera')} (prototype {p.get('camera')}), sound {s and s['samples']}")
    if kind == "sony":
        known = not rest.endswith("unknown"); model = SONY[rest.split("_")[0]][1]; doubt = [u for u in r["uncertain"] if "scaling tables" in u]; msg.append(f"tables {v.get('tables')} {r.get('tables')} {doubt}")
        need(v.get("tables") == pv.get("tables"), f"the prototype has {pv.get('tables')}"); need([t["tables"] for t in r.get("tables", [])] == [t["tables"] for t in p.get("tables", [])], f"ranking {p.get('tables')}")
        need(all(abs(t[k] - u[k]) < .02 for t, u in zip(r.get("tables", []), p.get("tables", [])) for k in ("jump", "step")), f"scores {p.get('tables')}")
        need([u for u in p["uncertain"] if "scaling tables" in u] == doubt, "other doubts than the prototype"); need(v["pictures"] >= whole(src, end), "pictures missing"); need(v["fps"] == round(fps, 3), "fps")
        if known: need(v.get("tables") == model and at == len(w) and not any("none of" in u for u in doubt), "not exact")
        else: need(doubt and at < len(w), "no word of doubt")
        if s:                                            # every sample in place and nothing after it but the packet that was cut in half
            import av, numpy as np
            with av.open(src) as c: want = np.frombuffer(b"".join(bytes(q) for q in c.demux(audio=0) if q.size and q.pos + q.size <= end), ">i2").reshape(-1, 2)
            with av.open(r["outputs"][0]) as c: got = np.concatenate([q.to_ndarray().reshape(-1, 2) for q in c.decode(audio=0)])
            k = min(len(want), len(got)); need(k and (got[:k] == want[:k]).all() and 0 <= len(got) - len(want) < 1024, f"sound {len(got)}/{len(want)}"); msg.append(f"sound {len(got)}/{len(want)} samples")
    if kind == "like":
        n, ref = rest.rsplit("_", 1)[0].split("_by_"); used = v.get("stored") == "reference"; msg.append("reference used" if used else "reference not used")
        need(used == (n == ref), "reference"); need(abs(v["fps"] / fps - 1) < 3e-4 or not s, "fps"); need((at if n == ref or n != "cavlc" else len(x)) >= len(w) - 3, "pictures")
    if kind == "stored": need(v.get("stored") == "file", f"not used: {r['uncertain']}"); need(at == len(w) or rest.startswith("index_") and at and some == len(x), f"pictures, {some} of {len(x)} are the original's"); need(abs(v["fps"] / fps - 1) < 3e-4 or rest.startswith("stream") and "no audio" in str(r["uncertain"]), "fps")
    if kind == "foreign":
        i = load(mine + "_ignoring"); z = marks(i["outputs"][0]); q = exact(z, w)[0]; msg.append(f"{'USED' if 'stored' in v else 'not used'}, without them exact {q}")
        need(at >= q, "harm"); need("stored" in v or "another recording" in str(r["uncertain"]), "no word about them")
    return not bad, "; ".join(bad + [", ".join(msg)])

def run(name, a):
    work = os.path.join(a.out, name); os.makedirs(work, exist_ok=True); mine, proto = f"{work}/cpp", f"{work}/py"
    try: f, src, end, opt, env = make(name, a, work)
    except (RuntimeError, subprocess.CalledProcessError) as e: return name, None, str(e)[-200:]
    env = os.environ | env; kind = name.split("_")[0]; t = time.time()
    for d, o in [(mine, opt)] + ([(mine + "_ignoring", ["--ignore-headers"])] if kind == "foreign" else []):
        shutil.rmtree(d, ignore_errors=True); r = subprocess.run([a.exe, f, "-o", d, *o], capture_output=True, text=True, encoding="utf-8", timeout=600, env=env)
        if r.returncode not in (0, 1): return name, False, f"exit code {r.returncode} {r.stderr.strip()}"
        if d == mine: t = time.time() - t
    if kind not in ("gopro", "sony", "like"): proto = None
    elif not os.path.exists(f"{proto}/report.json"):
        import sony
        how = ["-c", sony.WITHOUT, env["UNCORRUPT_WITHOUT_TABLES"]] if name.endswith("_unknown") else ["-m", "uncorrupt"]
        p = subprocess.run([sys.executable, *how, f, "-o", proto, *opt[1:]], cwd=a.proto, capture_output=True, text=True, timeout=900)
        if p.returncode: return name, False, "prototype: " + p.stderr.strip()[-300:]
    g = subprocess.run([sys.executable, __file__, "--judge", name, mine, proto or "", src, str(end or "")], capture_output=True, text=True, encoding="utf-8", timeout=600)
    return name, g.returncode == 0, f"{t:.1f} s " + (g.stdout.strip() or g.stderr.strip()[-500:])

if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    if sys.argv[1:2] == ["--judge"]:
        n, m, p, s, e = sys.argv[2:]; ok, m = judge(n, m, p, s, int(e or 0)); print(m); sys.exit(not ok)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--proto", default=ROOT); ap.add_argument("--out", default=f"{ROOT}/out/cli_camera"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out, a.exe, a.proto = (os.path.abspath(x) for x in (a.out, a.exe, a.proto)); k, n = map(int, a.part.split("/"))
    os.environ.setdefault("UNCORRUPT_THREADS", "3")
    use = [x for x in names() if not a.names or any(x.startswith(y) for y in a.names)][k - 1::n]; res = []
    with ThreadPoolExecutor(a.j) as ex:
        for x, ok, m in ex.map(lambda x: run(x, a), use): res.append(ok); print("skip" if ok is None else "PASS" if ok else "FAIL", x, m, flush=True)
    print(sum(x is True for x in res), "of", sum(x is not None for x in res)); sys.exit(False in res)
