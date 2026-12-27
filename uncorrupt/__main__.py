"""python -m uncorrupt FILE [-o DIR]: recover media from bytes whose container is broken or missing."""
import argparse, json, os, re, subprocess, time
import av.logging
import numpy as np
from concurrent.futures import ThreadPoolExecutor
from . import audio, gopro, h263, hevc, infer, known, mpeg4, mux, nal, probes, reference, search, tracks, transfer, visual

CHOSEN = {}                                              # settings the user decided
LIKE = None                                              # a working file of the same kind, if there is one

def find_sound(gaps, rep):
    """Sound between the pictures: as in the reference file if that fits, else whatever it reads as."""
    a = LIKE and LIKE.audio
    if a and a["codec"].removeprefix("pcm_") in audio.PCM:
        runs = [g for g in gaps if len(g) >= 256]; v = [x for r in runs[::max(1, len(runs) // 24)] if (x := audio.rough(r[:24576], a["codec"][4:], a["channels"])) is not None]
        if runs and (not v or np.median(v) < .9): return dict(codec=a["codec"], channels=a["channels"], rates=[a["rate"]], clean=float(1 - np.median(v)) if v else 1, runs=runs)
    got = audio.find_phone(gaps) or audio.find_alac(gaps) or audio.find_aac(gaps) or audio.find_pcm(gaps)
    if a and got:
        if got["codec"] == a["codec"] and got["channels"] == a["channels"] and a["rate"] in got["rates"]: got["rates"] = [a["rate"]]
        else: rep["uncertain"].append(f"the sound differs from the reference file ({a['codec']} {a['rate']} Hz {a['channels']} ch)")
    return got

def tell_fit(like, say):
    """A reference that does not fit the pictures is not believed about the sound either."""
    global LIKE
    say("  the reference file's settings " + ("fit" if like else "do not fit, going on without them"))
    if not like: LIKE = None

def like_fps(pictures, seconds):
    """Picture rate of the reference file, if the sound here lasts as long as it says."""
    f = LIKE and LIKE.video and LIKE.video["fps"]
    if not f: return None
    if not seconds: return f
    real = pictures / seconds
    if abs(real / f - 1) > .04: return None
    return next((x for x in audio.FPS + [100, 120000 / 1001, 120, 240000 / 1001, 240] if abs(x / f - 1) < 4e-4), real)      # phones let it wander: then what was measured here

def decide(cfg):
    return cfg.with_(**{k: v for k, v in CHOSEN.items() if hasattr(cfg, k)})

def pcm_of(a, rate):
    if a["codec"] in ("alac", *audio.PHONE): return audio.decoded(a)
    if a["codec"] == "aac":
        x = np.concatenate(audio.aac(a["runs"], rate, a["channels"]), axis=1)
        return (np.clip(x, -1, 1) * 32767).astype(np.int16)
    k = audio.width(a["codec"]) * a["channels"]
    d = b"".join(r[:len(r) // k * k] for r in a["runs"])
    return audio.pcm16(d, a["codec"]).reshape(-1, a["channels"]).T

def settle_sound(aud, sizes, rep, tick=None):
    """Rate, channels and picture rate of PCM from how much of it lies between the first pictures; the user's word comes first.
    tick: pictures per second as the camera counted them, 24 also meaning 23.976."""
    r = audio.interleaved(sizes, aud)
    if tick: r = [x for x in r if abs(x[2] / tick - 1) < .002 and x[4] < .012] or r
    want = {k: v for k, v in CHOSEN.items() if k in ("rate", "channels")}
    if want.get("channels"): aud["channels"] = want["channels"]; r = [x for x in r if x[3] == want["channels"]]
    if want.get("rate"): aud["rates"] = [want["rate"]]; r = [x for x in r if x[1] == want["rate"]]
    aud["versions"] = [] if len(want) == 2 or len(aud["rates"]) == 1 and not want else audio.versions(aud, r)
    if len(aud["rates"]) == 1: r = [x for x in r if x[3] == aud["channels"]]
    if r and r[0][4] < .012:
        aud["channels"] = r[0][3]
        return r[0][1], audio.exact_fps(sizes, aud, r[0][1], r[0][2])
    rep["uncertain"].append("sound rate and picture rate: the sound between the pictures fits no common pair")
    return None, None

def sound_versions(aud, rate, outdir, rep):
    """Raw sound says nothing about its speed, so write what else it could be for a person to compare by ear."""
    more = [v for v in aud.get("versions", []) if v != (rate, aud["channels"])]
    if not more: return
    d = os.path.join(outdir, "sound_versions"); os.makedirs(d, exist_ok=True); shown = []
    for r, c in [(rate, aud["channels"]), *more]:
        f = os.path.join(d, f"{r}Hz_{c}ch.wav"); mux.wav(f, pcm_of(aud | dict(channels=c), r)[:, :r * 20], r); shown.append(dict(file=f, rate=r, channels=c))
    rep.setdefault("choices", {})["sound"] = shown
    rep["uncertain"].append(f"raw sound taken as {rate} Hz, {aud['channels']} ch: compare the files in sound_versions, then use --set rate=... --set channels=...")

def spread(at, gaps, n):
    """Sound bytes in front of each of n pictures."""
    v = [0] * (n + 1)
    for i, g in zip(at, gaps):
        if len(g) >= 256: v[min(i, n)] += len(g)
    return v[:n]

def choices(cfg, pics, field, opts, path):
    """One picture per possible setting, for a person to judge. Returns the settings shown."""
    tiles, shown = [], []
    for v in opts:
        im = cfg.with_(**{field: v}).judge(pics, keep=True).images
        if not im: continue
        t = im[-1].to_ndarray(format="rgb24"); s = max(1, t.shape[1] // 480)
        t = t[::s, ::s]
        if not tiles or t.shape == tiles[0].shape: tiles.append(t); shown.append(v)
    if len(tiles) < 2: return []
    while len(tiles) % 2: tiles.append(np.zeros_like(tiles[0]))
    mux.png(path, np.vstack([np.hstack(tiles[i:i + 2]) for i in range(0, len(tiles), 2)]))
    return shown

def camera(data):
    m = re.search(rb"DVNMc\x01(..)", data, re.S)
    return data[m.end():m.end() + int.from_bytes(m[1], "big")].decode("latin1").strip("\0 ") if m else None

def avi(data, outdir, rep, say):
    """AVI chunks name their own type; JPEG frames need no other header."""
    ch = probes.avi_chunks(data)
    jpg, snd, at = [], [], []
    for t, b in ch:
        if t in (b"dc", b"db") and b[:2] == b"\xff\xd8": jpg.append(b)
        elif t == b"wb": snd.append(b); at.append(len(jpg))
    return jpegs(jpg, snd, at, outdir, rep, say)

def jpeg_stream(data, outdir, rep, say):
    """JPEG pictures lying between other things, as in MOV files."""
    jpg, gaps, at, p = [], [], [], 0
    for m in re.finditer(rb"\xff\xd8\xff[\xdb\xe0\xe1\xc0\xc4\xfe]", data):
        if m.start() < p or not (e := probes.jpeg_end(data, m.start())): continue
        if m.start() > p: gaps.append(data[p:m.start()]); at.append(len(jpg))
        jpg.append(data[m.start():e]); p = e
    if data[p:]: gaps.append(data[p:]); at.append(len(jpg))
    return jpegs(jpg, gaps, at, outdir, rep, say)

def jpegs(jpg, snd, at, outdir, rep, say):
    if len(jpg) < 3: return False
    aud, fps, more = find_sound(snd, rep) if snd else None, 25, []
    if aud:
        rate = f = None
        if aud["codec"].startswith("pcm"): rate, f = settle_sound(aud, spread(at, snd, len(jpg)), rep)
        if not rate: _, rate, f, _ = audio.rates(pcm_of(aud, aud["rates"][0]).shape[1], len(jpg), aud["rates"])[0]
        fps = f; sound_versions(aud, rate, outdir, rep)
        f = os.path.join(outdir, "audio.wav"); mux.wav(f, pcm_of(aud, rate), rate); more = ["-i", f, "-c:a", "copy"]
        rep["audio"] = dict(codec=aud["codec"], channels=aud["channels"], rate=rate)
    else: rep["uncertain"].append("frame rate assumed 25: no audio to compare with")
    raw, out = os.path.join(outdir, "frames.mjpeg"), os.path.join(outdir, "recovered.mkv")
    open(raw, "wb").write(b"".join(jpg))
    r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "mjpeg", "-framerate", str(fps), "-i", raw, *more, "-c:v", "copy", out], capture_output=True, text=True)
    os.remove(raw)
    if r.returncode: rep["error"] = r.stderr[-300:]; return False
    rep["video"] = dict(codec="mjpeg", pictures=len(jpg), fps=round(float(fps), 3)); rep["status"] = "recovered"; rep["outputs"] = [out]
    return True

def prores(data, outdir, rep, say):
    us = tracks.prores_units(data)
    if len(us) < 2: return False
    kind = max(set(k := [(u[2][16:20], u[2][20] >> 6) for u in us]), key=k.count)
    us = [u for u, x in zip(us, k) if x == kind]
    info, code = tracks.prores_info(us[0][2])
    gaps, at, p = [], [], 0
    for i, (a, b, _) in enumerate([*us, (len(data), 0, 0)]):
        if a > p: gaps.append(data[p:a]); at.append(i)
        p = b
    fps, snd = tracks.FRAME_RATES.get(code), find_sound(gaps, rep)
    more = []
    if snd:
        rate = f = None
        if snd["codec"].startswith("pcm"): rate, f = settle_sound(snd, spread(at, gaps, len(us)), rep)
        if not rate: _, rate, f, _ = audio.rates(pcm_of(snd, snd["rates"][0]).shape[1], len(us), snd["rates"])[0]
        if fps is None: fps = f
        sound_versions(snd, rate, outdir, rep)
        f = os.path.join(outdir, "audio.wav"); mux.wav(f, pcm_of(snd, rate), rate); more = [f]
        rep["audio"] = dict(codec=snd["codec"], channels=snd["channels"], rate=rate)
    if fps is None: fps = 25; rep["uncertain"].append("frame rate assumed 25: neither stored in the frames nor any audio to compare with")
    out = os.path.join(outdir, "recovered.mov")
    v = tracks.Track("prores", [(u[2], i / fps, True) for i, u in enumerate(us)], **info)
    tracks.write(out, [v])
    if more: join(out, more[0])
    rep["video"] = dict(codec="prores", width=info["width"], height=info["height"], pictures=len(us), fps=round(float(fps), 3))
    rep["status"], rep["outputs"] = "recovered", [out]
    say(f"LOCKED ProRes {info['width']}x{info['height']}, {len(us)} pictures")
    return True

def join(video, sound):
    tmp = video + ".tmp.mov"
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", video, "-i", sound, "-c", "copy", tmp], check=True)
    os.replace(tmp, video)

def mpeg4_video(data, outdir, rep, say, kit=mpeg4):
    got = kit.solve(data, lambda m: say("  " + m))
    if not got: return False
    cfg, vs, hs, _ = got; es = mpeg4.tails(data, vs, hs, cfg); gaps, at, bs, p = [], [], [], 0
    for i, ((a, b, _), e) in enumerate(zip(vs, es)):
        if a > p: gaps.append(data[p:a]); at.append(i)
        bs.append(data[a:a + e]); p = a + e
    if p < len(data): gaps.append(data[p:]); at.append(len(vs))
    first = next(i for i, h in enumerate(hs) if h and h[0] == 0); ts = kit.times(data, vs, hs, getattr(cfg, "res", None))
    use = [i for i in range(first, len(vs)) if hs[i] and hs[i][3]]
    while len(use) > 1 and hs[use[1]][0] == 2: del use[1]                # refer to a picture before the first keyframe
    step = np.diff(sorted(ts[i] for i in use)); fps = 1 / float(np.median(step))
    snd, sound = find_sound(gaps, rep), None
    if snd:
        rate = None
        if snd["codec"].startswith("pcm"): rate, _ = settle_sound(snd, spread(at, gaps, len(vs)), rep)
        if not rate and "counts" in snd and len(vs) > 30:         # the picture rate is known here, so only the sample rate is open
            total, points = 0, []
            for n, k in zip(at, snd["counts"]): total += k; points.append((n, total))
            r = [x for x in audio.staircase(points, snd["rates"]) if abs(x[2] / fps - 1) < 2e-3]
            if r: rate = r[0][1]
        if not rate: rate = min(enumerate(snd["rates"]), key=lambda x: abs(np.log(pcm_of(snd, x[1]).shape[1] / x[1] * fps / len(vs))) + .003 * x[0])[1]
        pcm = pcm_of(snd, rate); f = os.path.join(outdir, "audio.wav"); mux.wav(f, pcm, rate); rep["outputs"].append(f)
        rep["audio"] = dict(codec=snd["codec"], channels=snd["channels"], rate=rate, samples=pcm.shape[1], clean=round(snd["clean"], 3)); sound = pcm[:, round(first / fps * rate):], rate
        say(f"LOCKED {snd['codec']} {rate} Hz, {snd['channels']} ch, {snd['clean']:.0%} of the other data"); sound_versions(snd, rate, outdir, rep)
    if snd and "counts" in snd and len(vs) > 20 and len(step) and (np.abs(step - np.median(step)) < 1e-3).mean() > .97:                 # some phones only number their pictures: then the sound between them is the clock
        heard = np.cumsum([k * 1024 / rate for k in snd["counts"]]); pts = [(n, s) for n, s, k in zip(at, heard, snd["counts"]) if k]
        if len(pts) > 4 and pts[-1][0] - pts[0][0] > .5 * len(vs):
            n, s = np.array(pts, float).T; span = np.interp([n[0], n[-1] - 1], range(len(ts)), [t or 0 for t in ts])
            if abs((s[-1] - s[0]) / max(.01, span[1] - span[0]) - 1) > .08:
                per = (s[-1] - s[0]) / (n[-1] - n[0]); ts = [float(np.interp(i, n, s) + min(0, i - n[0]) * per + max(0, i - n[-1]) * per) for i in range(len(vs))]; fps = 1 / per
                rep["uncertain"].append("the pictures carry no usable clock: their times are taken from the sound between them")
    show = mpeg4.CROP.get((cfg.width, cfg.height)) if kit is mpeg4 else None
    if show: cfg = cfg.with_(width=show[0], height=show[1]); rep["uncertain"].append(f"cropping to {show[0]}x{show[1]} is a guess from common sizes")
    if not getattr(cfg, "sure", False): rep["uncertain"].append(f"quantiser type {cfg.mpeg_quant} was a close call: if colours or contrast drift, try the other with --set mpeg_quant={1 - cfg.mpeg_quant}")
    if kit is mpeg4: cfg = decide(cfg)
    out = os.path.join(outdir, "recovered.mkv" if kit is mpeg4 else "recovered.mov")
    mpeg4.write(out, cfg, [bs[i] for i in use], [ts[i] for i in use], [hs[i] for i in use], fps, sound); rep["outputs"].insert(0, out)
    rep["video"] = dict(codec=cfg.codec, width=cfg.width, height=cfg.height, pictures=len(use), fps=round(fps, 3), config=cfg.__dict__); rep["status"] = "recovered"
    say(f"LOCKED {cfg.codec.upper()} {cfg.width}x{cfg.height}, {len(use)} pictures at {fps:.3f} fps")
    return True

def matroska(data, outdir, rep, say):
    found, _ = tracks.matroska_blocks(data)
    good = []
    for n, ps in sorted(found.items()):
        if len(ps) < 8: continue
        t = tracks.identify(ps)
        if t: good.append(t); say(f"LOCKED track {n}: {t.codec} {t.kw}, {len(t.packets)} packets")
        else: rep["uncertain"].append(f"track {n} ({len(ps)} packets) " + ("looks like VP9, but no keyframe survived to start from" if sum(p[0][:1] >= b"\x80" and p[0][0] >> 6 == 2 for p in ps) > .95 * len(ps) else "could not be identified"))
    if not good: return False
    t0 = min(p[1] for t in good for p in t.packets)
    for t in good: t.packets = [(b, (ms - t0) / 1000, k) for b, ms, k in t.packets]
    out = os.path.join(outdir, "recovered.mkv"); tracks.write(out, good)
    v = next((t for t in good if "width" in t.kw), None); a = next((t for t in good if "rate" in t.kw), None)
    if v:
        s = sorted(p[1] for p in v.packets); fps = (len(s) - 1) / max(.001, s[-1] - s[0])
        rep["video"] = dict(codec=v.codec, width=v.kw["width"], height=v.kw["height"], pictures=len(s), fps=round(fps, 3))
    if a: rep["audio"] = dict(codec=a.codec, channels=a.kw["channels"], rate=a.kw["rate"])
    rep["status"], rep["outputs"] = "recovered", [out]
    return True

def hevc_video(data, units, outdir, rep, say):
    size = len(data)
    vcl = [u for _, _, u in units if hevc.kind(u) < 32]
    say(f"HEVC units: {len(units)}, {len(vcl)} slices, {sum(e - p for p, e, _ in units) / size:.0%} of the data")
    if len(vcl) < 3: return None
    # rare units may have been skipped, so look for anything that could be a keyframe before giving up
    if not any(hevc.kind(u) in hevc.IRAP for u in vcl) and len(nal.fill(data, units, nal.HEVC, lambda u: hevc.kind(u) in hevc.IRAP and u[2] >= 128 and len(u) > 1500)) == len(units):
        rep["uncertain"].append("HEVC pictures found, but no keyframe survived: the others only describe changes and cannot be shown"); return None
    like = LIKE and LIKE.config("hevc", vcl)
    if LIKE: tell_fit(like, say)
    sols = [] if like else hevc.solve(vcl, lambda m: say("  " + m))
    if not sols and not like: rep["uncertain"].append("HEVC slices found, but no settings read them to the end"); return None
    cfg, ev = (like, dict(exact="all settings from the reference file:")) if like else hevc.refine(sols, vcl)
    more = units if like and like.unreadable else nal.fill(data, units, nal.HEVC, lambda u: cfg.intact(u) == 1)
    if len(more) > len(units): say(f"  {len(more) - len(units)} more slices found by reading the gaps with these settings")
    units = more; vcl = [u for _, _, u in units if hevc.kind(u) < 32]
    with ThreadPoolExecutor(8) as ex: whole = dict(zip(map(id, vcl), ex.map(cfg.intact, vcl)))
    units = [u for u in units if whole.get(id(u[2]), 1) > .1]        # the rest is not from this stream
    pics = []
    for _, _, u in units:
        if hevc.kind(u) >= 32: continue
        if cfg.starts(u): pics.append([])
        if pics: pics[-1].append(u)
    hurt = sum(any(whole[id(u)] < 1 for u in p) for p in pics)
    first = next((i for i, p in enumerate(pics) if cfg.key(p)), 0)
    every, pics = len(pics), pics[first:]
    while len(pics) > 1 and hevc.kind(pics[1][0]) in (8, 9): del pics[1]; first += 1      # refer to pictures before the first keyframe
    if like:
        cfg = decide(cfg); w, h = cfg.width - cfg.crop_right, cfg.height - cfg.crop_bottom
        rep["video"] = dict(codec="hevc", width=w, height=h, bit_depth=cfg.bit_depth, pictures=len(pics), damaged=hurt, reference=True)
        say(f"LOCKED HEVC {w}x{h} {cfg.bit_depth} bit from the reference file, {hurt} of {every} pictures damaged")
        return cfg, units, pics, every, first
    cfg, pics, lists = hevc.explicit(cfg, pics, lambda m: say("  " + m))
    if lists:
        rep["reference_lists"] = lists; close = [k for k, r in lists.items() if not isinstance(r[0][0], str) and r[1][0] < 1.04 * r[0][0]]
        if close: rep["uncertain"].append(f"{len(close)} of the reference lists lost with the header were a close call, some pictures may show wrong blocks")
    rng = visual.full_range(cfg, pics)
    if cfg.apple() and cfg.bit_depth > 8:
        rng = False; cfg = cfg.with_(hdr=1); rep["uncertain"].append("10-bit from an Apple device: HDR (HLG, BT.2020) assumed")      # its limited range overshoots a little
    if rng is None: rng = False; rep["uncertain"].append("limited brightness range assumed, the pictures fit both")
    cfg, vis = visual.settle(cfg.with_(full_range=int(rng)), pics)
    cfg = decide(cfg)
    w, h = cfg.width - cfg.crop_right, cfg.height - cfg.crop_bottom
    rep["video"] = dict(codec="hevc", width=w, height=h, bit_depth=cfg.bit_depth, pictures=len(pics), damaged=hurt, evidence=ev, config={k: v for k, v in cfg.__dict__.items() if k != "seen"})
    say(f"LOCKED HEVC {w}x{h} {cfg.bit_depth} bit: {ev['exact']} test slices end on their last bit, {hurt} of {every} pictures damaged")
    if cfg.crop_right or cfg.crop_bottom: rep["uncertain"].append(f"cropping to {w}x{h} is a guess from common sizes")
    if not vis: rep["uncertain"].append("colour strength could not be checked (needs two keyframes)")
    for k, r in vis.items():
        if r[1][0] - r[0][0] < .1: rep["uncertain"].append(f"{k}={r[0][1]}, runner-up {r[1][1]}")
    f = os.path.join(outdir, "colour_choices.png"); opts = [v for _, v in vis["chroma_qp"][:4]] if vis else [0, -2, 2, -4]
    shown = choices(cfg, pics[:30], "chroma_qp", opts, f)
    if shown: rep["choices"] = dict(chroma_qp=dict(file=f, order="left-right, top-bottom", values=shown))
    return cfg, units, pics, every, first

def recover(path, outdir, say=print):
    av.logging.set_level(av.logging.INFO); av.logging.set_skip_repeated(False)
    t0 = time.time()
    data = open(path, "rb").read()
    os.makedirs(outdir, exist_ok=True)
    rep = dict(file=path, bytes=len(data), uncertain=[], outputs=[])
    data, harm = transfer.undo(data)
    if harm:
        rep["uncertain"].append(harm); say("transfer damage found and undone"); path = os.path.join(outdir, "untransferred.bin"); open(path, "wb").write(data)
    found = probes.probe(data)
    rep["formats"] = [dict(share=round(s, 3), name=n) for s, n, *_ in found]
    for f in rep["formats"][:4]: say(f"signature: {f['name']}  {f['share']:.0%}")
    if found and found[0][0] > .8 and found[0][2] == "avi-chunks" and avi(data, outdir, rep, say):
        return finish(rep, outdir, t0, say)
    names = [n for s, n, *_ in found if s > .2]
    if "ProRes" in names and prores(data, outdir, rep, say) or "Matroska/WebM blocks" in names and matroska(data, outdir, rep, say):
        return finish(rep, outdir, t0, say)
    if "MJPEG" in names and found[0][1] == "MJPEG" and jpeg_stream(data, outdir, rep, say): return finish(rep, outdir, t0, say)
    n = len(mpeg4.vops(data))                              # start codes of this kind: about one in 4 GB by chance
    if n >= 5 and n > len(data) >> 21 and "MPEG-4 ASP" not in names and mpeg4_video(data, outdir, rep, say): return finish(rep, outdir, t0, say)
    if len(h263.START.findall(data)) > max(4, len(data) >> 18) and not any(x[0] > .5 for x in found) and mpeg4_video(data, outdir, rep, say, h263): return finish(rep, outdir, t0, say)
    direct = next((x for x in found if x[0] > .8 and x[2] and x[2] != "avi-chunks"), None)
    if direct:                                           # self-describing: ffmpeg only needs telling what it is
        share, name, fmt, *where = direct
        if where and fmt != "flac":
            path = os.path.join(outdir, "extract." + fmt); open(path, "wb").write(data[where[0]:where[1]])
        if fmt == "flac":
            path = os.path.join(outdir, "repaired.flac"); open(path, "wb").write(probes.flac_file(data[where[0]:where[1]] if where else data))
        out = os.path.join(outdir, "recovered.mkv")
        r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-fflags", "+genpts", "-f", fmt, "-i", path, "-map", "0:v?", "-map", "0:a?", "-c", "copy", out], capture_output=True, text=True)
        ok = r.returncode == 0 and os.path.getsize(out) > 1000
        if ok:
            rep["status"] = "recovered"; rep["outputs"].append(out)
            return finish(rep, outdir, t0, say)
        rep["error"] = r.stderr[-300:]; say(f"{name} could not be extracted, searching deeper")
    gp = gopro.Layout(data)
    if gp:
        n = sum(x[2] - x[1] for x in gp.all) / len(data); say(f"GoPro labels: {len(gp.video)} pictures, {len(gp.sound)} pieces of sound, {n:.0%} of the data"); rep["labels"] = "gopro"
        if gp.telemetry: f = os.path.join(outdir, "telemetry.gpmf"); open(f, "wb").write(gp.telemetry); rep["outputs"].append(f)
    blocks, tick = known.camera_data(data) if not gp else ([], None)
    if blocks: say(f"Sony camera data: {len(blocks)} blocks" + (f", {tick} pictures per second" if tick else ""))
    units = gp.units(data, nal.AVC) if gp else nal.length_prefixed(data)
    if not gp and any(audio.sounds(u[2]) for u in units):           # raw sound can look like tiny units, which then hide real ones
        units = nal.length_prefixed(data, drop=audio.sounds)
    between = [data[a[1]:b[0]] for a, b in zip(units, units[1:]) if b[0] > a[1]]
    if between and audio.find_alac(between): units = [u for u in units if not audio.in_alac(data, u[0])]      # only where that sound is present
    pics = search.pictures([u for _, _, u in units])
    cover = sum(e - p for p, e, _ in units) / max(1, len(data))
    say(f"H.264 units: {len(units)}, {len(pics)} pictures, {cover:.0%} of the data")
    looks_hevc = any("HEVC" in n for n in names) and not (len(pics) > 2 and cover > .6 and not any(n == "HEVC (length-prefixed)" for n in names))
    like = LIKE and len(pics) > 0 and LIKE.config("h264", [n for p in pics for n in p])
    if LIKE and LIKE.video and LIKE.video["codec"] == "h264": tell_fit(like, say)
    sols = [(like, dict(reference=True))] if like else search.solve([n for p in pics for n in p], lambda m: say("  " + m)) if len(pics) > 2 and cover > .05 and not looks_hevc else []
    label, table, make = "from the reference file", None, known.marked(data, blocks)
    if sols and not like and make:
        table, doubts, rank = known.sony(sols[0][0], pics, CHOSEN.get("tables")); rep["uncertain"] += doubts
        if rank: rep["tables"] = rank
        if table: sols = [(table, sols[0][1])]; like = table; label = f"with the scaling tables of a Sony {table.model}"
    cfg = None
    if not sols:                                         # a few chance matches can seem to cover a lot, so always look
        hu = nal.annexb(data) if "HEVC (start codes)" in names else gp.units(data, nal.HEVC) if gp else nal.length_prefixed(data, nal.HEVC)
        got = hevc_video(data, hu, outdir, rep, say)
        if got: cfg, units, pics, every, first = got; sols = [cfg]
    if sols and not cfg:
        cfg, ev = sols[0]
        more = nal.fill(data, units, nal.AVC, lambda u: infer.readable(u, cfg))
        more = infer.missing(units, more, cfg)
        if len(more) > len(units): say(f"  {len(more) - len(units)} more slices found in the gaps"); units = more; pics = search.pictures([u for _, _, u in units])
        kept = {id(p[0]) for p in infer.consistent(pics, cfg)}
        lost = {id(p[0]) for p in pics} - kept
        units = [u for u in units if id(u[2]) not in lost]
        pics = [p for p in pics if id(p[0]) in kept]
        rng, cam = 0 if like and not table else visual.full_range(cfg, pics, bool(make)), camera(data)
        if cam: rep["camera"] = cam; say(f"camera: {cam}")
        if rng is None:
            rng = bool(cam or table and known.SETS[table.model].get("full"))      # GoPro telemetry: these cameras record full range
            rep["uncertain"].append(f"{'full' if rng else 'limited'} brightness range assumed, the pictures fit both")
        cfg = cfg.with_(full_range=int(rng))
        first = next(i for i, p in enumerate(pics) if p[0][0] & 31 == 5 or not any(q[0][0] & 31 == 5 for q in pics))
        every, pics = len(pics), pics[first:]
    if sols and like:
        cfg = decide(cfg); w, h = cfg.width_mbs * 16 - cfg.crop_right, cfg.height_mbs * 16 - cfg.crop_bottom
        rep["video"] = dict(codec="h264", width=w, height=h, pictures=len(pics), **(dict(tables=table.model, evidence=ev) if table else dict(reference=True)))
        say(f"LOCKED H.264 {w}x{h} {label}")
    elif sols and cfg.fmt == "h264":
        fits = search.references(cfg, pics, ev["nref0_clean"])
        if fits and cfg.nref0 not in fits: cfg = cfg.with_(nref0=min(fits))
        cfg, vis = visual.settle(cfg, pics, fits)
        guess = None if vis or cfg.cabac else visual.contrast(cfg, pics)
        if guess: cfg = cfg.with_(init_qp=guess)
        cfg = decide(cfg)
        x264 = cfg.weighted_pred or cfg.chroma_qp == -2
        if not vis and cfg.weighted_pred and "chroma_qp" not in CHOSEN: cfg = cfg.with_(chroma_qp=-2)      # what this encoder does unless told otherwise
        if not cfg.weighted_bipred and x264: cfg = cfg.with_(weighted_bipred=2)
        cfg = search.display_crop(cfg)
        w, h = cfg.width_mbs * 16 - cfg.crop_right, cfg.height_mbs * 16 - cfg.crop_bottom
        rep["video"] = dict(codec="h264", width=w, height=h, pictures=len(pics), evidence=ev, config=cfg.__dict__, alternatives=len(sols) - 1)
        say(f"LOCKED H.264 {w}x{h}: {ev['test_frames']} test frames, {ev['bad_frames']} bad")
        if cfg.crop_right or cfg.crop_bottom: rep["uncertain"].append(f"cropping to {w}x{h} is a guess from common sizes")
        if not vis: rep["uncertain"].append("colour strength" + ("" if cfg.cabac else " and brightness/contrast") + " could not be checked (needs two keyframes)")
        for k, r in vis.items():
            if r[1][0] - r[0][0] < .35: rep["uncertain"].append(f"{k}={r[0][1]}, runner-up {r[1][1]}")
        ask = {"chroma_qp": [v for _, v in vis["chroma_qp"][:4]]} if vis else {"chroma_qp": [0, -2, 2, -4]}
        if not cfg.cabac: ask["init_qp"] = [v for _, v in vis["init_qp"][:4]] if vis else [guess + d for d in (0, 1, -1, 2, -2, -3)] if guess else [20, 23, 26, 29, 32, 35]
        for field, opts in ask.items():
            f = os.path.join(outdir, {"chroma_qp": "colour_choices.png", "init_qp": "contrast_choices.png"}[field])
            shown = choices(cfg, pics[:30], field, opts, f)
            if shown: rep.setdefault("choices", {})[field] = dict(file=f, order="left-right, top-bottom", values=shown)
    gaps, at, p, seen = [], [], 0, 0
    for a, b, u in [*sorted([*(units if sols else []), *((a, b, b"") for a, b in blocks)], key=lambda x: x[0]), (len(data), 0, b"\0\0")]:
        if a > p: gaps.append(data[p:a]); at.append(seen)
        p = max(p, b); seen += bool(cfg and len(u) > 2 and cfg.starts(u))
    if blocks and gaps and cfg and cfg.fmt == "h264" and int.from_bytes(gaps[-1][:4], "big") > len(gaps[-1]) - 4 and infer.readable(gaps[-1][4:300].rstrip(b"\0"), cfg):
        del gaps[-1], at[-1]                             # the picture that was being written when it all stopped, not sound
    if gp and sols: gaps, at = gp.gaps(data, [a for a, _, u in units if len(u) > 2 and cfg.starts(u)])
    claimed = found and found[0][0] > .5 and not sols
    aud = None if claimed else find_sound(gaps, rep)
    if not aud and sols and tick and (aud := known.silence(gaps, spread(at, gaps, every), tick)): rep["uncertain"].append("the sound is nothing but silence, its format is what this make always uses")
    fps, rate, pcm = 25, None, None
    if aud:
        rate = 44100 if 44100 in aud["rates"] and not sols else aud["rates"][0]
        pcm = pcm_of(aud, rate)
        if sols:
            exact = settle_sound(aud, spread(at, gaps, every), rep, tick) if aud["codec"].startswith("pcm") else (None, None)
            if exact[0]: r = [(0, *exact, 0)]
            elif gp and 48000 in aud["rates"] and (f := gp.fps()): r = [(0, 48000, f, 0)]      # this make always records 48 kHz
            elif "counts" in aud and every > 30:
                total, points = 0, []
                for n, k in zip(at, aud["counts"]): total += k; points.append((n, total))
                r = [(x[0], x[1], x[2], 0 if x[0] < 6 else 1) for x in audio.staircase(points, aud["rates"])[:4]]
                if r[1][0] - r[0][0] < .1: rep["uncertain"].append(f"{r[0][1]} Hz at {float(r[0][2]):.3f} fps, runner-up {r[1][1]} Hz at {float(r[1][2]):.3f}")
            else: r = audio.rates(pcm.shape[1], every, aud["rates"])
            if f := len(aud["rates"]) == 1 and like_fps(every, pcm.shape[1] / aud["rates"][0]):
                fps = f; rate = aud["rates"][0]; pcm = pcm_of(aud, rate)[:, round(first / fps * rate):]
            elif r[0][3] < .02:
                _, rate, fps, _ = r[0]
                pcm = pcm_of(aud, rate)[:, round(first / fps * rate):]      # sound before the first usable picture
                if r[0][3] > .008: rep["uncertain"].append(f"{rate} Hz at {float(fps):.3f} fps fits only roughly, data is missing")
                if len(r) > 1: rep["rate_candidates"] = [dict(rate=x[1], fps=round(x[2], 3), score=round(x[0], 3)) for x in r]
            elif "counts" in aud and every > 30 and (near := audio.by_pieces(points, aud["rates"])) and near[0] < .035:
                _, rate, fps = near; pcm = pcm_of(aud, rate)[:, round(first / fps * rate):]
                rep["uncertain"].append(f"{rate} Hz at {float(fps):.3f} fps judged from few pieces of sound")
            elif "counts" in aud and every > 30 and (near := audio.roughly(points, aud["rates"])) and near[0] < .1:
                _, rate, fps = near; pcm = pcm_of(aud, rate)[:, round(first / fps * rate):]
                rep["uncertain"].append(f"variable frame rate, about {fps} fps with {rate} Hz sound: check the pitch")
            else: fps = like_fps(every, 0) or fps; rep["uncertain"].append("frame rate and sample rate: durations fit no common pair")
        else: rep["uncertain"].append(f"sample rate {rate}, could be any of {aud['rates']}: listen for pitch")
        rep["audio"] = dict(codec=aud["codec"], channels=aud["channels"], rate=rate, samples=pcm.shape[1], clean=round(aud["clean"], 3))
        say(f"LOCKED {aud['codec']} {rate} Hz, {aud['channels']} ch, {aud['clean']:.0%} of the other data")
        f = os.path.join(outdir, "audio.wav"); mux.wav(f, pcm, rate); rep["outputs"].append(f)
        if aud["codec"].startswith("pcm") and not sols: aud["versions"] = audio.versions(aud, [])
        sound_versions(aud, rate, outdir, rep)
    if sols:
        if not aud:
            if cfg.fmt == "hevc" and cfg.apple(): fps = 30
            if f := like_fps(every, 0): fps = f
            elif tick: fps, doubt = known.rate(tick); rep["uncertain"] += doubt
            else: rep["uncertain"].append(f"frame rate assumed {fps}: no audio to compare with")
        rep["video"]["fps"] = round(float(fps), 3)
        f = os.path.join(outdir, "recovered.mkv"); mux.write(f, cfg, pics, fps, pcm, rate or 0); rep["outputs"].insert(0, f)
    rep["status"] = "recovered" if sols or aud else "identified only" if found else "nothing found"
    return finish(rep, outdir, t0, say)

def finish(rep, outdir, t0, say):
    rep["seconds"] = round(time.time() - t0, 1)
    json.dump(rep, open(os.path.join(outdir, "report.json"), "w"), indent=1, default=float)
    for u in rep["uncertain"]: say("? " + u)
    say(f"{rep['status']} in {rep['seconds']}s  " + "  ".join(rep["outputs"]))
    return rep

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("file"); ap.add_argument("-o", "--out")
    ap.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", help="use this value instead of judging it, e.g. init_qp=23 or chroma_qp=-2 as offered in the *_choices.png files")
    ap.add_argument("--reference", metavar="FILE", help="a working file of the same camera or program: its settings are used if they fit")
    a = ap.parse_args()
    if a.reference: LIKE = reference.Reference(a.reference)
    CHOSEN.update((k, int(v)) for k, v in (x.split("=") for x in a.set))
    recover(a.file, a.out or os.path.join("out", os.path.splitext(os.path.basename(a.file))[0]))
