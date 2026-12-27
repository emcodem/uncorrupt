"""The C++ command line on everything but H.264 and HEVC, against the originals and the prototype:
python tests/full/cli_formats.py [--exe FILE] [--out DIR] [-j N] [--part K/N] [names]
ProRes, Motion JPEG, MPEG-4 Part 2, H.263, Matroska blocks, streams that describe themselves, files damaged as text, and
files that must not be taken for any of these. Results of the prototype are kept in --out and used again."""
import argparse, glob, json, os, random, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from gopro import cut
from real import cut as cut_real
from sound import CASES as RAW, H
from old import CASES as OLD
from cli_sound import bits, place

#        name       ending  video, sound: made here, the first tenth missing
MADE = [("mkv_vp8", "webm", "libvpx -deadline realtime -cpu-used 8 -b:v 2M -g 30", "libvorbis"), ("mkv_vp8_mp3", "mkv", "libvpx -deadline realtime -cpu-used 8 -b:v 2M -g 30", "libmp3lame"), ("mkv_av1", "mkv", "libsvtav1 -preset 10 -g 30", "aac"),
        ("mkv_av1_opus", "webm", "libsvtav1 -preset 10 -g 30", "libopus"), ("mpeg2_raw", "m2v", "mpeg2video -b:v 4M -bf 2 -g 15", None), ("mkv_h264_aac", "mkv", "libx264 -preset fast -g 30", "aac"), ("mkv_h264_opus", "mkv", "libx264 -preset fast -g 30", "libopus"),
        ("mkv_hevc_mp3", "mkv", "libx265 -preset fast -g 30 -x265-params log-level=error", "libmp3lame"), ("ps", "mpg", "mpeg2video -b:v 3M -g 15", "mp2"), ("ogg", "ogg", None, "libvorbis"), ("ts_hevc", "ts", "libx265 -preset fast -g 30 -x265-params log-level=error", "ac3"), ("aac_adts", "aac", None, "aac")]

# where the prototype loses something: MPEG-2 has no picture rate in its raw form, Vorbis cannot be read without what was at the start
BETTER = ("mkv_vp8", "mkv_av1", "mkv_av1_opus", "mpeg2_raw", "mkv_h264_aac", "mkv_h264_opus", "mkv_hevc_mp3")

def damaged(kind, d):
    """Losses in the middle that the format has to get over."""
    q, r = len(d), random.Random(5)
    return {"lost": lambda: d[:q // 3] + d[q // 3 + 77777:], "zeroed": lambda: d[:q // 2] + bytes(100000) + d[q // 2 + 100000:], "noise": lambda: d[:q // 2] + r.randbytes(100000) + d[q // 2 + 100000:],
            "junk": lambda: r.randbytes(200003) + d + r.randbytes(100001), "crlf": lambda: d.replace(b"\n", b"\r\n"), "spaces": lambda: d.replace(b"\0", b" ")}[kind]()

def jobs():
    """name: (original, how it was broken, options, what is right: None the original, "asked", "proto" as good as the prototype, or a status)"""
    out = {n: (f"corpus/src/{n}.{e}", "corpus", [], None) for n, e in dict(prores_pcm="mov", mjpeg_pcm="avi", mkv_vp9="mkv", ts_h264="ts", mpeg2_mp2="mpg", mp3="mp3", ac3="ac3", flac="flac").items()}
    out |= {c[0]: (f"corpus/sound/{c[0]}.mov", "cut", [], "asked" if c[0] == "low_8k" else None) for c in RAW if c[1] != H}
    out |= {c[0]: (f"corpus/old/{c[0]}.{c[1]}", "cut", [], "offered" if c[0] == "mp4v_inter" else None) for c in OLD if c[4] != H}
    for f in sorted(glob.glob(ROOT + "/corpus/phone_dl/*.3[gG]*") + [x for x in glob.glob(ROOT + "/corpus/old_dl/*") if os.path.getsize(x) < 2e7]):
        if kind(f) not in ("h264", "hevc", None): out["real_" + os.path.splitext(os.path.basename(f))[0].lower()] = (f, "real", [], "proto")
    for f in ("old/mp4v.mp4", "old/amr_122.3gp", "phone_dl/call_on_me.3gp"): out["crlf_" + os.path.basename(f).split(".")[0]] = (f"corpus/{f}", "real+crlf", [], "proto")
    out["spaces_call_on_me"] = ("corpus/phone_dl/call_on_me.3gp", "real+spaces", [], "proto")
    for n in ("prores_pcm", "mjpeg_pcm", "mkv_vp9", "ts_h264", "mpeg2_mp2", "mp3", "flac"):
        for d in ("lost", "zeroed", "junk"):
            if n != "mp3" or d == "junk": out[f"{n}_{d}"] = (out[n][0], "corpus+" + d, [], "proto")
    for d in ("lost", "noise"): out[f"mp4v_{d}"] = ("corpus/old/mp4v.mp4", "cut+" + d, [], "proto")
    out["prores24_hints"] = ("corpus/sound/prores24.mov", "cut", ["--rate", "48000", "--channels", "2", "--video-only"], None)
    out["low_8k_rate"] = ("corpus/sound/low_8k.mov", "cut", ["--rate", "8000"], None)
    out["mp4v_inter_quant"] = ("corpus/old/mp4v_inter.mp4", "cut", ["--set", "mpeg_quant=1"], None)
    out["mkv_vp9_video"] = ("corpus/src/mkv_vp9.mkv", "corpus", ["--video-only"], None)
    out["flac_ts_sound"] = ("corpus/src/ts_h264.ts", "corpus", ["--sound-only"], None)
    for n in ("x264_default", "openh264", "cavlc_mandel", "hevc_x265_ctu32", "hevc_nvenc", "aac_only"): out["other_" + n] = (glob.glob(f"{ROOT}/corpus/src/{n}.*")[0], "corpus", [], "other")
    for n, ext, _, snd in MADE: out[n] = (f"{{out}}/{n}.{ext}", "front", [], "identified only" if n == "ogg" else "better" if n in BETTER else None)
    for n in ("random", "zeros", "text", "deflate"): out["none_" + n] = (None, n, [], "nothing found")
    return out

def kind(path):
    import av
    try:
        with av.open(path) as c: return c.streams.video[0].codec_context.name if c.streams.video else None
    except av.error.FFmpegError: return None

def broken(src, how):
    """(bytes for the program, where the original ends for it)"""
    import zlib
    if src is None:
        r = random.Random(3); words = "".join(r.choice("abcdefgh \n") for _ in range(2 << 20)).encode()
        return {"random": lambda: r.randbytes(6 << 20), "zeros": lambda: bytes(1 << 20), "text": lambda: words, "deflate": lambda: zlib.compress(words)}[how](), None
    how, _, more = how.partition("+"); end = None
    if how == "front": d = open(src, "rb").read(); return d[len(d) // 10:], None
    if how == "corpus": d = open(f"{ROOT}/corpus/broken/{os.path.basename(src).split('.')[0]}.bin", "rb").read()
    else: d, end, _ = (cut_real if how == "real" else cut)(open(src, "rb").read())
    return damaged(more, d) if more else d, end

def frames(path, n=None):
    """[(seconds, digest)]; what cannot be decoded is passed over like players do"""
    import av, hashlib
    out = []
    with av.open(path) as c:
        if not c.streams.video: return out
        for p in c.demux(video=0):
            try: out += [(f.time or 0, hashlib.md5(f.to_ndarray().tobytes()).digest()) for f in p.decode()]
            except av.error.FFmpegError: pass
            if n and len(out) >= n: return out[:n]
    return out

def sound(path, end=None):
    """(name, rate, channels, samples as stored); decoders that change the sample format of a copy are not a difference"""
    import av, numpy as np
    with av.open(path) as c:
        if not c.streams.audio: return None
        s = c.streams.audio[0].codec_context; out = []; ch = s.channels; name = s.name
        for p in c.demux(audio=0):
            if end is not None and p.size and p.pos + p.size > end: continue
            try: fs = p.decode()
            except av.error.FFmpegError: continue
            for f in fs: x = f.to_ndarray(); out.append(x if f.format.is_planar else x.reshape(-1, ch).T)
        return name, s.rate, ch, np.concatenate(out, 1) if out else np.zeros((ch, 0))

def measure(d, P, S, whole):
    """What there is to say about one result: pictures equal to the original, their times, the sound"""
    import numpy as np
    r = json.load(open(d + "/report.json", encoding="utf-8")); m = dict(status=r["status"], same=0, count=0, late=0., secs=0.)
    if r["status"] != "recovered": return m, r
    f = next((x for x in r["outputs"] if "recovered." in x and x[-4:] != ".wav"), r["outputs"][0]); Q = frames(f); at = {}
    for t, h in Q: at.setdefault(h, t)
    both = [(t, at[h]) for t, h in P if h in at]; m |= dict(same=len(both), count=len(Q))
    if both: m["late"] = max(abs(b - both[0][1] - a + both[0][0]) for a, b in both)
    v = r.get("video"); m["fps"] = v and v.get("fps"); m["size"] = v and (v.get("width"), v.get("height"))
    s = sound(f) or (sound(d + "/audio.wav") if os.path.exists(d + "/audio.wav") else None)
    if s:
        m["sound"] = s[1:3]; m["secs"] = s[3].shape[1] / s[1]
        if S and len(s[3]) == len(S[3]) and S[3].shape[1]: off, eq = place(bits(S[3], 16), bits(s[3], 16)); m["equal"] = round(eq, 4)
    return m, r

def compare(src, end, mine, proto, want):
    import av
    end = int(end) if end != "None" else None; want = json.loads(want); bad = []
    if want in ("other", "nothing found", "identified only"):
        r = json.load(open(mine + "/report.json", encoding="utf-8")); v = r.get("video", {}).get("codec")
        ok = r["status"] == want if want != "other" else v == {"aac_only": None}.get(os.path.basename(src).split(".")[0], "hevc" if "hevc" in src else "h264")
        return ok, f"{r['status']} {v} {r.get('audio')} {r['uncertain'][:2] if not ok else ''}"
    with av.open(src) as c: v = next(iter(c.streams.video), None); whole = sum(1 for p in c.demux(v) if p.size and (end is None or p.pos + p.size <= end)) if v else 0; fps = float(v.average_rate) if v else None; size = v and (v.width, v.height)
    P, S = frames(src, whole) if whole else [], sound(src, end)
    m, r = measure(mine, P, S, whole); options = r.get("choices", {}); hinted = "--video-only" in sys.argv[-1] or "--sound-only" in sys.argv[-1]
    show = lambda x: ", ".join([x["status"], f"{x['same']}/{len(P)} pictures exact of {x['count']}, off by {x['late']:.2f} s", *(f"{k} {x[k]}" for k in ("size", "fps", "sound", "equal") if x.get(k) is not None), f"{x['secs']:.2f} s of sound"])
    if hinted:
        if ("--video-only" in sys.argv[-1]) == bool(m.get("sound")) or ("--sound-only" in sys.argv[-1]) == bool(m["count"]): bad.append("the hint was not followed")
        return not bad and m["status"] == "recovered", "; ".join(bad + [show(m)])
    def right(x):                                        # against the original
        lost = .3 if end is None and P else 0
        return x["status"] == "recovered" and (not P or x["same"] >= (1 - lost) * len(P) - 4 and abs(x["fps"] / fps - 1) < (.01 if lost else 3e-4) and x["size"] == tuple(size) and x["late"] < .25) \
            and (not S or not S[3].shape[1] or x.get("sound") == S[1:3] and x["secs"] > (.8 - lost) * S[3].shape[1] / S[1])
    if want == "asked":
        o = options.get("rate", {}).get("values", []) + options.get("channels", {}).get("values", [])
        return m["same"] >= len(P) - 4 and (S[1] in o or m["sound"][0] == S[1]), f"offered {options}, {show(m)}"
    if want == "better":                                 # all but the first tenth, in the right rhythm, and the sound wherever it is
        r = json.load(open(mine + "/report.json", encoding="utf-8")); v, s = r["video"], r.get("audio", {})
        return m["count"] >= .75 * len(P) and m["same"] >= .98 * m["count"] and v["fps"] and abs(v["fps"] / 30 - 1) < 1e-3 and (S is None or "vp8" in src or s.get("rate") == S[1] and s["samples"] > .75 * S[3].shape[1]), show(m)
    p, q = measure(proto, P, S, whole)
    if want == "offered": return m["count"] == p["count"] and any("--set mpeg_quant=1" in u for u in r["uncertain"]), f"offered the other quantiser type, {show(m)}"
    if right(m) and m["same"] >= p["same"]: return True, show(m) + f" | prototype {show(p)}"
    if want is None: bad.append("not right")
    if m["status"] != p["status"] and p["status"] == "recovered": bad.append("status")
    if m["same"] < p["same"]: bad.append("fewer exact pictures")
    if m["late"] > p["late"] + .05: bad.append("times")
    if p.get("sound") == (S and S[1:3]) and m.get("sound") != p.get("sound"): bad.append("sound")
    if m["secs"] < p["secs"] - .3 and p.get("sound") == (S and S[1:3]): bad.append("less sound")
    if m.get("equal", 1) < p.get("equal", 0) - .02: bad.append("samples")
    return not bad, "; ".join(bad + [show(m)]) + (f" | prototype {show(p)}, original {len(P)} pictures {size} {fps and round(fps, 3)} fps {S and S[1:3]}")

def run(name, job, a):
    src, how, args, want = job; src = src and os.path.join(ROOT, src.replace("{out}", a.out)).replace("\\", "/")
    if how == "front" and not os.path.exists(src):
        _, ext, v, s = next(m for m in MADE if m[0] == name)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=8,noise=alls=6:allf=t", "-f", "lavfi", "-i", "aevalsrc='.3*sin(440*2*PI*t)*sin(3*t)|.2*sin(990*2*PI*t)':s=48000:d=8",
                        *(["-c:v", *v.split(), "-pix_fmt", "yuv420p"] if v else ["-vn"]), *(["-c:a", s, "-ar", "48000"] if s else ["-an"]), src], check=True)
    work = os.path.join(a.out, name); mine, proto, f = work + "/cpp", work + "/py", work + "/input.bin"; os.makedirs(work, exist_ok=True); shutil.rmtree(mine, ignore_errors=True)
    data, end = broken(src, how)
    if not os.path.exists(f) or os.path.getsize(f) != len(data): open(f, "wb").write(data)
    t = time.time(); r = subprocess.run([a.exe, f, "-o", mine, *args], capture_output=True, text=True, encoding="utf-8", timeout=300); t = time.time() - t
    if r.returncode not in (0, 1): return name, False, f"exit code {r.returncode} {r.stderr.strip()}"
    if want not in ("other", "nothing found", "identified only") and not os.path.exists(proto + "/report.json"):
        p = subprocess.run([sys.executable, "-W", "ignore", "-m", "uncorrupt", f, "-o", proto, *(args if args[:1] == ["--set"] else [])], cwd=ROOT, capture_output=True, text=True, timeout=300)
        if p.returncode: os.makedirs(proto, exist_ok=True); json.dump(dict(status="failed", uncertain=[], error=p.stderr[-300:]), open(proto + "/report.json", "w"))
    g = subprocess.run([sys.executable, __file__, "--compare", str(src), str(end), mine, proto, json.dumps(want), " ".join(args)], capture_output=True, text=True, timeout=300)
    return name, g.returncode == 0, f"{t:.1f} s " + (g.stdout.strip() or g.stderr.strip()[-600:])

if __name__ == "__main__":
    if sys.argv[1:2] == ["--compare"]:
        ok, m = compare(*sys.argv[2:7]); print(m); sys.exit(not ok)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--out", default=f"{ROOT}/out/cli_formats"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--part", default="1/1")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out = os.path.abspath(a.out); k, n = map(int, a.part.split("/")); os.environ.setdefault("UNCORRUPT_THREADS", "3")
    all_ = jobs(); names = [x for x in all_ if not a.names or any(x.startswith(y) for y in a.names)][k - 1::n]
    with ThreadPoolExecutor(a.j) as ex: res = list(ex.map(lambda x: run(x, all_[x], a), names))
    for x, ok, m in res: print("PASS" if ok else "FAIL", x, m)
    print(sum(r[1] for r in res), "of", len(res)); sys.exit(not all(r[1] for r in res))
