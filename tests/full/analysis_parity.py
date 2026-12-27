"""The C++ analysis must find exactly what the prototype finds: python tests/full/analysis_parity.py [NAME...]
Needs analysis_dump from build_analysis (or ANALYSIS_DUMP). Real files, plus made-up data full of borderline cases."""
import glob, json, os, random, subprocess, sys, tempfile, time
from concurrent.futures import ProcessPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ROOT)
from uncorrupt import infer, mux, nal, search
from uncorrupt.h264 import Config

EXE = os.environ.get("ANALYSIS_DUMP") or next(iter(glob.glob(os.path.join(ROOT, "build_analysis", "core", "analysis", "analysis_dump*"))), "analysis_dump")
TINY = 4099
KINDS = ("cavlc_", "mediafound", "nvenc", "openh264", "qsv", "ts_h264", "video_only", "x264_")
MADE_UP = int(os.environ.get("MADE_UP", 60))

def dump(*args): return json.loads(subprocess.run([EXE, *map(str, args)], capture_output=True, text=True, check=True).stdout)

def fields(c): return [c.log2_frame_num, c.frame_mbs_only, c.poc_type, c.log2_poc, c.cabac, c.deblock_ctl, c.weighted_pred, c.weighted_bipred, c.nref0, c.nref1, c.pps_id, list(c.more_pps)]

def pictures(units): return search.pictures([u for *_, u in units if len(u) > 1])      # it fails on slices of a single byte

def prototype(data):
    """The same calls as in core/analysis/dump.cpp."""
    out = {}; t0 = time.time(); times = []; lap = lambda: times.append(round(time.time() - t0, 3))
    def units(name, us): out[name] = [[p, e, len(u)] for p, e, u in us]
    prefixed = nal.length_prefixed(data); lap()
    marked = nal.annexb(data); lap()
    units("units", prefixed); units("annexb", marked)
    units("dropped", nal.length_prefixed(data, max_size=1 << 20, drop=lambda b: sum(b) % 5 == 0))
    used = prefixed; pics = pictures(used)
    if len(pics) < 3: used = marked; pics = pictures(used)
    lap()
    slices = [infer.Slice(n) for p in pics for n in p]
    g = infer.infer(slices) if slices else []; lap()
    out["infer"] = [[s, fields(c), c.headers().hex()] for s, c in g]
    out["pictures"] = len(pics)
    out["order"] = [mux.order(pics, c) for _, c in g]
    at = {id(p[0]): i for i, p in enumerate(pics)}
    out["consistent"] = [[at[id(p[0])] for p in infer.consistent(pics, c)] for _, c in g]
    if g:
        c = g[0][1]; accept = lambda u: infer.readable(u, c)
        out["readable"] = [int(accept(u)) for *_, u in used]
        more = nal.fill(data, prefixed, nal.AVC, accept)
        units("filled", more); units("missing", infer.missing(prefixed, more, c))
        some = [u for i, u in enumerate(prefixed) if i % 7 != 3 and i % 11 != 4]
        more = nal.fill(data, some, nal.AVC, accept)
        units("filled_holes", more); units("missing_holes", infer.missing(some, more, c)); lap()
    return out, times

def differences(want, got):
    bad = [k for k in want.keys() | got.keys() if k not in ("infer", "seconds") and want.get(k) != got.get(k)]
    a, b = want["infer"], got["infer"]
    if [x[1] for x in a] != [x[1] for x in b]: bad.append("infer: ranking")
    elif [x[2] for x in a] != [x[2] for x in b]: bad.append("infer: SPS/PPS")
    if any(abs(x[0] - y[0]) > 1e-6 for x, y in zip(a, b)): bad.append("infer: scores")
    return sorted(bad)

def made_up(seed):
    """Units with padding of every length, holes, chance matches, broken headers and few different byte values."""
    r = random.Random(seed); out = bytearray()
    few = r.choice([None, None, bytes([0, 0, 0, 1, 2, 3, 0x41, 0x65, 0x80, 0xff])])
    noise = lambda n: bytes(r.choices(few, k=n)) if few else r.randbytes(n)
    if seed % 3 == 0:                                    # cut in the middle of a real stream, then damaged
        d = open(os.path.join(ROOT, "corpus", "broken", r.choice(["x264_nosei.bin", "cavlc_crf31.bin", "cavlc_open28.bin", "openh264.bin", "nvenc.bin"])), "rb").read()
        a = r.randrange(len(d) // 2); d = bytearray(d[a:a + 400000])
        for _ in range(r.randrange(40)):
            i = r.randrange(len(d)); n = r.choice([1, 1, 4, 100, 5000]); how = r.randrange(3)
            d[i:i + n] = noise(n) if how == 0 else bytes(n) if how == 1 else b""
        return bytes(d)
    for i in range(r.randrange(3, 250)):
        head = r.choices([0x41, 0x65, 0x01, 0x61, 0x09, 0x06, 0x67, 0x21], [9, 2, 5, 5, 1, 1, 1, 1])[0]
        body = noise(r.choice([0, 1, 2, 5, 30, 95, 200, r.randrange(3000)]))
        if r.random() < .8: body = bytes([r.choice([0x9a, 0x88, 0xe0, 0x9b])]) + body
        if r.random() < .9: body = body.replace(b"\0\0", b"\0\1")
        pad = bytes(r.choice([0, 0, 0, 1, 2, 3, 63, 64, 65, 300])) if r.random() < .5 else b""
        u = bytes([head]) + body + pad
        out += (b"\0\0\1" if r.random() < .2 else len(u).to_bytes(4, "big")) + u
        if r.random() < .3: out += noise(r.choice([1, 3, 10, 500])) if r.random() < .7 else bytes(r.randrange(100))
    return bytes(out[:len(out) - r.choice([0, 0, 1, 5])])

def case(name):
    t = time.time()
    if isinstance(name, int):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "made_up.bin"); data = made_up(name); open(path, "wb").write(data)
            return check(f"made-up {name}", path, data, t, (TINY, 1, 61))
    path = os.path.join(ROOT, "corpus", name)
    return check(name, path, open(path, "rb").read(), t, (TINY,))

def check(name, path, data, t, chunks):
    want, slow = prototype(data); got = dump(path); bad = differences(want, got); fast = got.pop("seconds")
    for n in chunks:
        small = dump(path, "--chunk", n); small.pop("seconds")
        if small != got: bad.append(f"differs with chunks of {n}")
    return name, bad, len(want["units"]), len(want["annexb"]), want["pictures"], len(want["infer"]), len(want.get("filled_holes", [])), slow, fast, time.time() - t

def sets():
    seed = 1; out = []
    def pick(n): nonlocal seed; seed = (seed * 1103515245 + 12345) & 0xffffffff; return (seed >> 16) % n
    for _ in range(400):
        k = dict(width_mbs=1 + pick(256), height_mbs=2 + 2 * pick(100), log2_frame_num=4 + pick(13), poc_type=pick(3), log2_poc=4 + pick(13),
                 frame_mbs_only=pick(2), cabac=pick(2), init_qp=pick(52), t8x8=pick(2), deblock_ctl=pick(2), weighted_pred=pick(2),
                 weighted_bipred=pick(3), nref0=1 + pick(32), nref1=1 + pick(32), chroma_qp=pick(25) - 12, constrained_intra=pick(2),
                 pps_id=pick(256), max_refs=pick(17), crop_bottom=pick(16), crop_right=pick(16), reorder=pick(17),
                 fps=0 if pick(4) else pick(24000) / 100, scaling=pick(2), full_range=pick(2))
        if not pick(3): k["more_pps"] = (pick(256), pick(256))
        out.append(Config(**k).headers().hex())
    return out

if __name__ == "__main__":
    t0 = time.time(); only = sys.argv[1:]
    names = sorted((f"{d}/{f}" for d in ("broken", "src") for f in os.listdir(os.path.join(ROOT, "corpus", d)) if f.startswith(KINDS)),
                   key=lambda n: -os.path.getsize(os.path.join(ROOT, "corpus", n)))
    jobs = [n for n in names if any(o in n for o in only)] if only else names + list(range(MADE_UP))
    a, b = sets(), dump("--sets")["sets"]; wrong = sum(x != y for x, y in zip(a, b)) + abs(len(a) - len(b))
    print(f"{'FAIL' if wrong else 'ok  '} parameter sets of {len(a)} settings, {wrong} differ"); failed = bool(wrong); fine = found = 0
    with ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as ex:
        for name, bad, n, m, p, g, h, slow, fast, t in ex.map(case, jobs):
            failed += bool(bad)
            if name.startswith("made-up") and not bad: fine += 1; found += n; continue
            print(f"{'FAIL' if bad else 'ok  '} {name:30} units {n:5} annexb {m:5} pictures {p:4} guesses {g} filled {h:5}  {t:5.1f}s", "; ".join(bad), flush=True)
            if only: print("     prototype", slow, "\n     C++      ", fast)
    if not only: print(f"ok   {fine} of {MADE_UP} made-up files, {found} units in them")
    print(f"{failed} failed, {time.time() - t0:.0f}s"); sys.exit(bool(failed))
