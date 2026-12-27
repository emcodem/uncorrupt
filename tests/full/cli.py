"""The C++ command line against the prototype, on H.264 with AAC sound or none (HEVC: cli_hevc.py):
python tests/full/cli.py [--proto DIR] [--exe FILE] [--out DIR] [-j N] [--part K/N] [names]
--proto: folder that holds uncorrupt/ (default: this repository). Its results are kept in --out and used again.
Part 1/3, 2/3 and 3/3 take about a minute each, the first time also for the prototype."""
import argparse, importlib.util, json, os, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
SOLVED = """cavlc_crf18 cavlc_crf31 cavlc_mandel cavlc_open28 mediafound nvenc openh264 qsv video_only x264_baseline x264_default
x264_interl x264_nosei x264_portrait x264_slices""".split()
DAMAGED = "dmg_zeroed dmg_noise dmg_bytes_lost dmg_mid_piece dmg_junk_around none_random none_zeros none_text none_deflate".split()
# not H.264: the program must not claim to see pictures. "sound": the AAC in there may be found
OTHER = {"aac_only": "sound"}
SRC = {"dmg_junk_around": "x264_nosei"}

def pictures(path):
    """Every picture as raw planes, cropped."""
    import av
    c = av.open(path)
    if not c.streams.video: return
    for p in c.demux(video=0):
        try: yield from (f.to_ndarray(format="yuv420p") for f in p.decode())
        except av.error.FFmpegError: pass

def sound(path):
    """(rate, channels, samples from time zero on, one row per channel)"""
    import av, numpy as np
    c = av.open(path)
    if not c.streams.audio: return None
    s = c.streams.audio[0].codec_context; out, start = [], None
    for f in c.decode(audio=0):
        if start is None: start = round(f.time * s.rate)
        x = f.to_ndarray(); x = x if f.format.is_planar else x.reshape(-1, s.channels).T
        out.append(x if x.dtype.kind == "f" else x / 32768)
    x = np.concatenate(out, axis=1)
    return s.rate, s.channels, x[:, max(0, -start):] if start < 0 else np.pad(x, ((0, 0), (start, 0)))

def compare(name, mine, proto):
    import glob, itertools, numpy as np
    bad, msg = [], []; a, b = (json.load(open(f"{d}/report.json", encoding="utf-8")) for d in (mine, proto))
    if a["status"] != b["status"]: return False, f"{a['status']} instead of {b['status']} {a.get('error', '')}"
    if a["status"] != "recovered": return True, a["status"]
    va, vb = a["video"], b["video"]; msg.append(f"{va['width']}x{va['height']} {va['pictures']} pictures {va['fps']} fps")
    for k in ("width", "height", "pictures", "fps", "alternatives", "evidence"):
        if va[k] != vb[k]: bad.append(f"{k} {va[k]} instead of {vb[k]}")
    for k in vb["config"]:
        if va["config"].get(k) != vb["config"][k]: bad.append(f"{k}={va['config'].get(k)} instead of {vb['config'][k]}")
    fa, fb = a["outputs"][0], b["outputs"][0]; n = same = 0
    for x, y in itertools.zip_longest(pictures(fa), pictures(fb)): n += 1; same += x is not None and y is not None and x.shape == y.shape and bool((x == y).all())
    msg.append(f"{same}/{n} pictures as from the prototype")
    if same < n or not n: bad.append("pictures differ")
    src = glob.glob(f"{ROOT}/corpus/src/{SRC.get(name, name)}.*")
    if src and name[:4] != "dmg_" or name in SRC:
        n = exact = 0; worst = err = 0.
        for x, y in itertools.zip_longest(pictures(fa), pictures(src[0])):
            n += 1
            if x is None or y is None or x.shape != y.shape: worst = 255; continue
            d = np.abs(x.astype(np.int16) - y); exact += not d.any(); err += d.mean(); worst = max(worst, int(d.max()))
        msg.append(f"{exact}/{n} as in the original" + (f", error {err / n:.4f}, worst {worst}" if exact < n else ""))
        if err / n > .05 or worst == 255: bad.append("not the original pictures")
    if ("audio" in a) != ("audio" in b): bad.append("sound in only one of them")
    elif "audio" in a:
        for k in ("codec", "channels", "rate", "clean"):
            if a["audio"][k] != b["audio"][k]: bad.append(f"sound {k} {a['audio'][k]} instead of {b['audio'][k]}")
        (ra, ca, sa), (rb, cb, sb) = sound(fa), sound(fb); msg.append(f"sound {ra} Hz {ca} ch, {sa.shape[1]} samples ({sb.shape[1]})")
        if (ra, ca) != (rb, cb): bad.append("rate or channels of the file")
        elif abs(sa.shape[1] - sb.shape[1]) > 1024: bad.append("samples")
        else:                                            # copied AAC against decoded AAC: the first frames miss what came before them
            k = min(sa.shape[1], sb.shape[1]) - 60; x = np.clip(sa, -1, 1)
            if k > 8192:                                 # Matroska rounds times to milliseconds
                d, off = min((np.abs(x[:, 4096 + o:k + o] - sb[:, 4096:k]).mean() * 32768, abs(o), o)[::2] for o in range(-50, 51))
                msg.append(f"difference {d:.2f} of 32768, shifted by {off}")
                if d > 2: bad.append("sound differs or is shifted")
        if abs(a["audio"]["samples"] - b["audio"]["samples"]) > 1024: bad.append(f"samples {a['audio']['samples']} instead of {b['audio']['samples']}")
    return not bad, "; ".join(bad + [", ".join(msg)])

def damaged(proto):
    s = importlib.util.spec_from_file_location("check", os.path.join(HERE, "check.py")); m = importlib.util.module_from_spec(s); s.loader.exec_module(m)
    m.ROOT = ROOT; return m.damaged()

def run(name, a):
    if name == "api":                                    # questions, late answers, cancelling, output into memory
        rs = [subprocess.run([os.path.join(os.path.dirname(a.exe), "recover_api_test"), f"{ROOT}/corpus/broken/{x}.bin"], capture_output=True, text=True, timeout=300) for x in ("openh264", "hevc_x265_ctu32")]
        return name, not any(r.returncode for r in rs), "; ".join(x for r in rs for x in r.stdout.splitlines() + r.stderr.splitlines() if x[:4] != "PASS" and "asked" not in x)
    if name == "mp4":                                    # the same pictures and sound in each kind of file, and the kind of the input's name
        bad = []
        for x in ("x264_default", "hevc_x265_ctu32"):
            d = os.path.join(a.out, name, x); shutil.rmtree(d, ignore_errors=True)
            os.makedirs(d); src = f"{ROOT}/corpus/broken/{x}.bin"; shutil.copy(src, f"{d}/Named.MOV")
            for f, e, o in ((src, "mkv", []), (src, "mp4", ["--container", "mp4"]), (f"{d}/Named.MOV", "mov", [])):
                r = subprocess.run([a.exe, f, *o, "--ignore-headers", "-o", f"{d}/{e}"], capture_output=True, text=True, encoding="utf-8", timeout=300)
                if r.returncode or sorted(os.listdir(f"{d}/{e}")) != [f"recovered.{e}", "report.json"]: bad.append(f"{x} {e}: exit code {r.returncode} {r.stderr.strip()} {os.listdir(f'{d}/{e}')}"); break
                if e == "mkv": v, p = list(pictures(f"{d}/{e}/recovered.{e}")), sound(f"{d}/{e}/recovered.{e}"); continue
                w, q = list(pictures(f"{d}/{e}/recovered.{e}")), sound(f"{d}/{e}/recovered.{e}")
                if not v or len(v) != len(w) or any((i != j).any() for i, j in zip(v, w)): bad.append(f"{x}: pictures {len(w)} instead of {len(v)} in {e}")
                if p[:2] != q[:2] or abs(p[2].shape[1] - q[2].shape[1]) > 1024: bad.append(f"{x}: sound {q[2].shape} instead of {p[2].shape} in {e}")
        d = os.path.join(a.out, name, "prores"); shutil.rmtree(d, ignore_errors=True)      # has no place in an MP4
        r = subprocess.run([a.exe, f"{ROOT}/corpus/broken/prores_pcm.bin", "--container", "mp4", "-o", d], capture_output=True, text=True, encoding="utf-8", timeout=300)
        if r.returncode or "an MOV, because ProRes does not belong into an MP4" not in r.stdout or not os.path.exists(f"{d}/recovered.mov"): bad.append(f"prores: {r.stdout}")
        return name, not bad, "; ".join(bad)
    work = os.path.join(a.out, name); mine, proto = f"{work}/cpp", f"{work}/py"; os.makedirs(work, exist_ok=True)
    f = f"{ROOT}/corpus/broken/{name}.bin" if name not in DAMAGED else f"{work}/input.bin"
    shutil.rmtree(mine, ignore_errors=True)
    t = time.time(); r = subprocess.run([a.exe, f, "-o", mine, "--ignore-headers"], capture_output=True, text=True, encoding="utf-8", timeout=300); t = time.time() - t
    if r.returncode not in (0, 1): return name, False, f"exit code {r.returncode} {r.stderr.strip()}"
    rep = json.load(open(f"{mine}/report.json", encoding="utf-8"))
    if (rep["status"] == "recovered") != (r.returncode == 0): return name, False, f"exit code {r.returncode} with status {rep['status']}"
    if name in OTHER:
        return name, "video" not in rep and (OTHER[name] == "sound" or "audio" not in rep), f"{t:.1f} s {rep['status']} {rep.get('video', '') and 'pictures!'} {rep.get('audio', '')}"
    s = "kept"
    if not os.path.exists(f"{proto}/report.json"):
        s = time.time(); p = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", proto], cwd=a.proto, capture_output=True, text=True, timeout=300); s = f"{time.time() - s:.1f} s"
        if p.returncode: return name, False, "prototype: " + p.stderr.strip()[-300:]
    g = subprocess.run([sys.executable, __file__, "--compare", name, mine, proto], capture_output=True, text=True, timeout=300)
    return name, g.returncode == 0, f"{t:.1f} s (prototype {s}) " + (g.stdout.strip() or g.stderr.strip()[-400:])

if __name__ == "__main__":
    if sys.argv[1:2] == ["--compare"]:
        ok, m = compare(*sys.argv[2:]); print(m); sys.exit(not ok)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--proto", default=ROOT); ap.add_argument("--out", default=f"{ROOT}/out/cli"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out = os.path.abspath(a.out); k, n = map(int, a.part.split("/"))
    os.environ.setdefault("UNCORRUPT_THREADS", "3")
    names = (a.names or SOLVED + DAMAGED + list(OTHER) + ["api", "mp4"])[k - 1::n]
    if set(names) & set(DAMAGED):
        for x, (data, _) in damaged(a.proto).items():
            if x in names and not os.path.exists(f"{a.out}/{x}/input.bin"): os.makedirs(f"{a.out}/{x}", exist_ok=True); open(f"{a.out}/{x}/input.bin", "wb").write(data)
    with ThreadPoolExecutor(a.j) as ex: res = list(ex.map(lambda x: run(x, a), names))
    for x, ok, m in res: print("PASS" if ok else "FAIL", x, m)
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
