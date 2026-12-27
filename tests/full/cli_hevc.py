"""The C++ command line against the prototype on HEVC with AAC sound or none:
python tests/full/cli_hevc.py [--proto DIR] [--exe FILE] [--out DIR] [-j N] [--part K/N] [--all] [--only proto|cpp] [names]
Names: a file of corpus/broken (hevc_qsv), a damaged one as in matrix.py (hevc_qsv.zero_hole), a recording of corpus/camera_dl
cut at 80% (camera_hero9), or the beginning of such names. --all: every kind of damage on every file instead of a selection.
Results of the prototype are kept in --out and used again. Where the pictures differ from the prototype's, both are held against
the original: the C++ version must not be worse."""
import argparse, glob, importlib.util, json, os, random, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
PICK = {"no_index": "hevc_mp4 hevc_x265_slower", "end_missing": "hevc_x265_10bit hevc_nvenc", "short_stub": "hevc_qsv hevc_x265_slices", "start_missing": "hevc_x265_default hevc_x265_444 hevc_nvenc_10bit",
        "middle_only": "hevc_mp4 hevc_x265_ctu32 hevc_qsv", "zero_hole": "hevc_x265_hdr_4k hevc_x265_nowpp", "many_holes": "hevc_nvenc hevc_x265_default hevc_x265_tskip",
        "bytes_lost": "hevc_x265_422 hevc_x265_slices", "bit_errors": "hevc_x265_ultrafast hevc_x265_hdr_4k", "swapped": "hevc_qsv hevc_x265_10bit", "junk_around": "hevc_nvenc hevc_x265_444"}

def load(name):
    s = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py")); m = importlib.util.module_from_spec(s); s.loader.exec_module(m); return m

def names(every):
    m = load("matrix"); src = sorted(os.path.basename(x)[:-4] for x in glob.glob(f"{ROOT}/corpus/src/hevc_*"))
    faults = [f"{n}.{x}" for n in src for x in m.FAULTS] if every else [f"{n}.{x}" for x, v in PICK.items() for n in v.split()]
    return src + sorted(faults) + ["camera_" + os.path.splitext(os.path.basename(x))[0] for x in sorted(glob.glob(f"{ROOT}/corpus/camera_dl/*"))]

def original(name): return glob.glob(f"{ROOT}/corpus/camera_dl/{name[7:]}.*" if name[:7] == "camera_" else f"{ROOT}/corpus/src/{name.split('.')[0]}.*")[0]

def broken(name, work):
    """Path of the damaged file, made if it is not in the corpus."""
    if name[:7] != "camera_" and "." not in name: return f"{ROOT}/corpus/broken/{name}.bin"
    f = f"{work}/input.bin"
    if not os.path.exists(f):
        b = open(original(name), "rb").read()
        b = load("gopro").cut(b)[0] if name[:7] == "camera_" else load("matrix").FAULTS[name.split(".")[1]][0](b, random.Random(name.replace(".", "")))
        open(f + ".tmp", "wb").write(b); os.replace(f + ".tmp", f)
    return f

def marks(path, limit):
    """(pixel format, checksum) of every picture, and a small version to find it in the original."""
    import av, zlib
    m = load("matrix"); out = []
    with av.open(path) as c:
        if not c.streams.video: return out
        c.streams.video[0].codec_context.thread_count = 1
        for p in c.demux(video=0):
            try: out += [((f.format.name.replace("yuvj", "yuv"), f.width, f.height, zlib.crc32(f.to_ndarray().tobytes())), m.signature(f)) for f in p.decode()]
            except av.error.FFmpegError: pass
            if len(out) >= limit: break
    return out[:limit]

def match(have, want):
    """(share of the original pictures that came back, share of the pictures that are in no original, pictures exactly as in it)"""
    import numpy as np
    if not have: return 0., 0., 0
    if have[0][1].shape != want[0][1].shape: return 0., 1., 0
    W = np.stack([s for _, s in want]).reshape(len(want), -1); known = {k for k, _ in want}; hit, bad = set(), 0
    for _, s in have:
        d = np.abs(W - s.reshape(1, -1)).mean(1); i = int(d.argmin())
        if d[i] < .5: hit.add(i)
        else: bad += 1
    return len(hit) / len(want), bad / len(have), sum(k in known for k, _ in have)

def flat(c):
    f, h = c["f"], c["H"]; skip = "start slice_type qp sao_luma sao_chroma nref0 nref1 max_merge mvd_l1_zero cabac_init_flag max_ctus first_ctu row_end pcm pcm_log2_min pcm_log2_max pcm_bits_luma pcm_bits_chroma width height bit_depth wpp strength".split()
    return {k: v for k, v in f.items() if k not in skip} | {k: v for k, v in h.items() if k not in ("n0", "n1", "addr", "curr_of", "dependent")} | {k: int(v) for k, v in c.items() if k not in ("f", "H", "log2_poc", "depth_open", "lt_sps")}

def silent(path):
    import cli
    x = cli.sound(path); return x is None or not x[2].any()

def compare(name, mine, proto):
    bad, msg = [], []; a, b = (json.load(open(f"{d}/report.json", encoding="utf-8")) for d in (mine, proto))
    va, vb = a.get("video"), b.get("video"); sa, sb = a.get("audio"), b.get("audio")
    if not va and not vb: return a["status"] == b["status"] or b["status"] == "identified only", f"no pictures in either, {a['status']} / {b['status']}, sound {sa} / {sb}"
    if not va: return False, f"no pictures, the prototype has {vb['pictures']}; {a['uncertain']}"
    if not vb: msg.append("SOLVED, unlike the prototype")
    msg.append(f"{va['width']}x{va['height']} {va['bit_depth']} bit, {va['pictures']} pictures, {va['fps']} fps")
    if vb:
        for k in ("width", "height", "bit_depth", "pictures", "damaged", "fps"):
            if va[k] != vb[k]: bad.append(f"{k} {va[k]} instead of {vb[k]}")
        ca, cb = va["config"], flat(vb["config"]); d = [f"{k}={ca.get(k)} instead of {v}" for k, v in cb.items() if ca.get(k) != v]
        if d: msg.append("SETTINGS " + ", ".join(d))
        if va["evidence"] != vb["evidence"]: msg.append(f"evidence {va['evidence']} instead of {vb['evidence']}")
    limit = 90 if name[:7] == "camera_" else 10 ** 6
    x = marks(a["outputs"][0], limit); y = marks(b["outputs"][0], limit) if vb else []
    same = sum(p[0] == q[0] for p, q in zip(x, y)); msg.append(f"{same}/{max(len(x), len(y))} as from the prototype")
    w = marks(original(name), limit); m, p = match(x, w), match(y, w); msg.append(f"original: got {m[0]:.0%} bad {m[1]:.0%} exact {m[2]}, prototype {p[0]:.0%} {p[1]:.0%} {p[2]}")
    if len(x) != len(y) or same < len(x):
        if vb and (m[0] < p[0] - .001 or m[1] > p[1] + .001 or m[2] < p[2]): bad.append("worse pictures than the prototype")
        else: msg.append("DIFFERENT but no worse")
        if m[0] > p[0] or m[2] > p[2]: bad = [z for z in bad if z.split()[0] not in ("pictures", "damaged")]
    if bool(sa) != bool(sb): (bad if vb else msg).append(f"sound {sa} instead of {sb}")
    elif sa:
        d = [f"sound {k} {sa[k]} instead of {sb[k]}" for k in ("codec", "channels", "rate", "clean") if sa[k] != sb[k]]
        left = sum(int(u.split()[0]) for u in a["uncertain"] if "looked like sound but were not" in u)      # the prototype counts them
        if abs(sa["samples"] + left * 1024 - sb["samples"]) > 1024:
            # where noise passes for sound first, the prototype's decoder expects frames of double length and stays silent from then on
            if silent(b["outputs"][0]) and not silent(a["outputs"][0]): msg.append("SOUND, where the prototype's file is silent")
            else: d.append(f"samples {sa['samples']} instead of {sb['samples']}")
        (bad if vb else msg).extend(d); msg.append(f"sound {sa['rate']} Hz {sa['channels']} ch")
    return not bad, "; ".join(bad + [", ".join(msg)])

def measured(cmd, cwd, limit):
    """Seconds, peak memory in MB, result."""
    import ctypes, ctypes.wintypes as w
    t = time.time(); p = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace")
    try: out, err = p.communicate(timeout=limit)
    except subprocess.TimeoutExpired: p.kill(); p.communicate(); return limit, 0, None, "", "timeout"
    t = time.time() - t; mb = 0
    if os.name == "nt":
        class M(ctypes.Structure): _fields_ = [("cb", w.DWORD), ("faults", w.DWORD), *((x, ctypes.c_size_t) for x in "peak now a b c d e f".split())]
        m = M(); m.cb = ctypes.sizeof(m); ctypes.windll.psapi.GetProcessMemoryInfo(w.HANDLE(int(p._handle)), ctypes.byref(m), m.cb); mb = m.peak >> 20
    return t, mb, p.returncode, out, err

def run(name, a):
    work = os.path.join(a.out, name); os.makedirs(work, exist_ok=True); f = broken(name, work); mine, proto = f"{work}/cpp", f"{work}/py"
    kept = f"{proto}/time.json"
    if not os.path.exists(kept) and a.only != "cpp":
        t, mb, code, out, err = measured([sys.executable, "-m", "uncorrupt", f, "-o", proto], a.proto, 900)
        os.makedirs(proto, exist_ok=True); open(f"{proto}/log.txt", "w", encoding="utf-8").write(out + err); json.dump([round(t, 1), mb, code], open(kept, "w"))
    if a.only == "proto": return name, True, open(kept).read()
    pt = json.load(open(kept)) if os.path.exists(kept) else [0, 0, 1]
    shutil.rmtree(mine, ignore_errors=True)
    t, mb, code, out, err = measured([a.exe, f, "-o", mine, "--ignore-headers"], None, a.limit); os.makedirs(mine, exist_ok=True); open(f"{mine}/log.txt", "w", encoding="utf-8").write(out + err)
    head = f"{t:.1f} s {mb} MB (prototype {pt[0]} s {pt[1]} MB) "
    if code not in (0, 1): return name, False, head + f"exit code {code} {err.strip()[-300:]}"
    if pt[2]: return name, True, head + f"the prototype failed: {open(f'{proto}/log.txt', encoding='utf-8').read().strip()[-200:]} / {json.load(open(f'{mine}/report.json'))['status']}"
    g = subprocess.run([sys.executable, __file__, "--compare", name, mine, proto], capture_output=True, text=True, timeout=900)
    return name, g.returncode == 0, head + (g.stdout.strip() or g.stderr.strip()[-600:])

if __name__ == "__main__":
    if sys.argv[1:2] == ["--compare"]:
        ok, m = compare(*sys.argv[2:]); print(m); sys.exit(not ok)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--proto", default=ROOT); ap.add_argument("--out", default=f"{ROOT}/out/cli_hevc"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else "")); ap.add_argument("--all", action="store_true"); ap.add_argument("--only", choices=("proto", "cpp")); ap.add_argument("--limit", type=int, default=600)
    a = ap.parse_args(); a.out, a.exe, a.proto = (os.path.abspath(x) for x in (a.out, a.exe, a.proto)); k, n = map(int, a.part.split("/"))
    os.environ.setdefault("UNCORRUPT_THREADS", "3")
    known = names(a.all or any("." in x for x in a.names)); todo = [x for x in known if not a.names or any(x == y or y not in known and x.startswith(y) for y in a.names)][k - 1::n]; good = 0
    with ThreadPoolExecutor(a.j) as ex:
        for x, ok, m in ex.map(lambda x: run(x, a), todo): good += ok; print("PASS" if ok else "FAIL", x, m, flush=True)
    print(good, "of", len(todo)); sys.exit(good != len(todo))
