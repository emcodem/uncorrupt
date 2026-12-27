"""The C++ command line on files with several sound tracks, and on files with one that must stay one:
python tests/full/cli_tracks.py [--exe FILE] [--out DIR] [-j N] [--make] [--judge] [--long] [names]
The files are made once in corpus/tracks (list.json tells what is in them). Every track that comes back is compared sample by
sample with the original; a sample counts if it is exact and within 50 ms of its place next to the pictures.
--make only makes the files, --judge tests the judge itself: results that are right and results that are wrong in known ways.
--long: other files of 50 seconds, in corpus/tracks_long."""
import argparse, hashlib, itertools, json, os, shutil, subprocess, sys, time
from concurrent.futures import ProcessPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
if "--long" in sys.argv: os.environ["TRACKS_LONG"] = "1"           # the worker processes have to know it too
IS_LONG = "TRACKS_LONG" in os.environ
DIR, D, NEAR, SAME = ROOT + ("/corpus/tracks_long" if IS_LONG else "/corpus/tracks"), 50 if IS_LONG else 12, .05, 2e-5        # seconds per file, seconds a sample may be off, decoded AAC that counts as equal
X264 = "-c:v libx264 -preset veryfast -bf 2 -crf 27 -pix_fmt yuv420p"; X265 = "-c:v libx265 -preset fast -crf 30 -pix_fmt yuv420p -x265-params log-level=error"

#        real recordings: file, first second
REAL = dict(sony="incoming_sony/ilce7sm2_archive/clip.mp4 0", sony_b="incoming_sony/ilce7sm2_archive/clip.mp4 20", hero="gopro_dl/hero5.mp4 2", hero_b="gopro_dl/hero5.mp4 18", gopro="gopro_dl/hero6.mp4 5",
            studio="incoming_sony/ilce7sm3_xavc_si_imagingresource/C0054.MP4 3", a7="incoming_sony/ilce7sm3_xavc_hs_archive/a7s3_xavc_hs.MP4 2", phone="camera_dl/iphone12pro.mov 1", phone_b="camera_dl/iphone12pro.mov 9", band="phone_dl/Kylie_Live.3gp 3")
# made here: speech, talk, music, song, bursts, cuts, zero, hiss (an input with nothing plugged in). After the name: .L .R one side, .M both mixed, -20 quieter by as many dB, ~ silent most of the time,
# + as the camera wrote it, not encoded again. One name per track; a mono track has a side, everything else is stereo.
MONO4 = "a7.L a7.R speech.M hero.M"; MONO8 = "sony.L sony.R speech.M music.L hero.M bursts.M talk.M gopro.L"
#        name                fps         codec      layout    tracks, damage, options
# damage: head, start: the first bytes or the first eighth missing; hole: zeros in the middle; the last fifth is always missing.
# layouts: mux as FFmpeg writes it; a number: the sound of so many pictures in one piece per track after them; -number: before them
# --long: chance makes more bytes in the sound look like pictures the longer a file is, and all of these went wrong once
LONG = (
    ("aac_2_sec_2", "25", "aac", "25", "music song"),
    ("aac_2_half_2", "25", "aac", "12", "music song"),
    ("aac_2_sec_start", "25", "aac", "25", "sony speech", "start"),
    ("aac_2_secb", "30", "aac", "-30", "hero talk"),
    ("s16le_2_sec_2", "25", "pcm_s16le", "25", "music song"),
    ("s16le_2_sec_3", "25", "pcm_s16le", "25", "hero_b sony_b"),
    ("s16le_4_sec_1", "25", "pcm_s16le", "25", "sony.L sony.R talk.M music.L"),
    ("s16le_1_sec", "25", "pcm_s16le", "25", "sony"),
    ("s16le_2_half_2", "25", "pcm_s16le", "12", "music song"),
    ("s16le_1_half", "25", "pcm_s16le", "12", "cuts"),
    ("s16le_2_sec_start", "25", "pcm_s16le", "25", "sony speech", "start"),
    ("s16le_4_sec_hole", "25", "pcm_s16le", "25", "a7.L a7.R speech.M hero.M", "hole"),
    ("s24le_2_sec_0", "25", "pcm_s24le", "25", "talk phone"),
    ("s24le_2_sec_2", "25", "pcm_s24le", "25", "music song"),
    ("s24le_4_sec_0", "25", "pcm_s24le", "25", "a7.L a7.R speech.M hero.M"),
    ("s24le_1_sec", "25", "pcm_s24le", "25", "music"),
    ("s24le_2_half_0", "25", "pcm_s24le", "12", "talk phone"),
    ("s24le_2_half_2", "25", "pcm_s24le", "12", "music song"),
    ("s24le_4_half_0", "25", "pcm_s24le", "12", "a7.L a7.R speech.M hero.M"),
    ("s24le_2_sec_start", "25", "pcm_s24le", "25", "sony speech", "start"),
    ("s24le_4_sec_hole", "25", "pcm_s24le", "25", "a7.L a7.R speech.M hero.M", "hole"),
    ("s24le_2_secb", "30", "pcm_s24le", "-30", "hero talk"),
    ("one0_s24le_music", "25", "pcm_s24le", "25", "music"),
    ("one1_s24le_song", "25", "pcm_s24le", "12", "song"),
    ("one2_s24le_bursts", "25", "pcm_s24le", "25", "bursts"),
    ("one4_s24le_speech", "25", "pcm_s24le", "30", "speech"),
    ("one7_s16le_music", "25", "pcm_s16le", "25", "music"),
    ("one8_s16le_song", "25", "pcm_s16le", "12", "song"),
    ("one11_s16le_speech", "25", "pcm_s16le", "30", "speech"),
    ("one14_s16be_music", "25", "pcm_s16be", "25", "music"),
    ("one16_s16be_bursts", "25", "pcm_s16be", "25", "bursts"),
    ("one22_aac_song", "25", "aac", "12", "song"),
    ("one25_aac_speech", "25", "aac", "30", "speech"),
    ("one27_aac_song", "25", "aac", "5", "song"),
)
CASES = {n: (*c, *[""] * (6 - len(c))) for n, *c in (LONG if IS_LONG else (
    ("aac_st2",              "25",       "aac",      "mux",  "sony speech"),
    ("aac_st2_real",         "30",       "aac",      "mux",  "hero gopro"),
    ("aac_st2_synth",        "30000/1001", "aac",    "mux",  "music talk"),
    ("aac_st2_each",         "25",       "aac",      "1",    "a7 music"),
    ("aac_st2_half",         "30000/1001", "aac",    "15",   "sony hero"),
    ("aac_st2_sec",          "25",       "aac",      "25",   "talk phone"),
    ("aac_st2_before",       "24",       "aac",      "-1",   "song gopro"),
    ("aac_mo2",              "25",       "aac",      "mux",  "a7.L a7.R"),
    ("aac_mo2_each",         "30",       "aac",      "1",    "speech.M sony.M"),
    ("aac_mo4",              "25",       "aac",      "mux",  MONO4),
    ("aac_mo4_half",         "25",       "aac",      "12",   MONO4),
    ("aac_mo6",              "25",       "aac",      "mux",  MONO4 + " music.L gopro.R"),
    ("aac_mo6_each",         "30000/1001", "aac",    "1",    MONO4 + " music.L gopro.R"),
    ("aac_st_mo",            "25",       "aac",      "mux",  "music speech.M"),
    ("aac_mo_st_each",       "30",       "aac",      "1",    "talk.M hero"),
    ("aac_silent_2nd",       "25",       "aac",      "mux",  "sony zero"),
    ("aac_silent_1st",       "30",       "aac",      "1",    "zero music"),
    ("aac_pauses",           "25",       "aac",      "mux",  "hero speech~"),
    ("aac_same",             "25",       "aac",      "mux",  "sony sony"),
    ("aac_same_each",        "30",       "aac",      "1",    "phone phone"),
    ("aac_safety",           "25",       "aac",      "mux",  "a7 a7-12"),
    ("aac_st2_50",           "50",       "aac",      "mux",  "sony hero"),
    ("aac_st2_50_each",      "50",       "aac",      "1",    "music speech"),
    ("aac_st2_60",           "60000/1001", "aac",    "mux",  "gopro talk"),
    ("aac_st2_60_each",      "60",       "aac",      "1",    "a7 song"),
    ("aac_mo2_50",           "50",       "aac",      "mux",  "a7.L speech.M"),
    ("aac_same_50",          "50",       "aac",      "mux",  "sony sony"),
    ("aac_gopro",            "30000/1001", "copy",   "mux",  "hero+ hero_b+"),
    ("aac_iphone",           "30",       "copy",     "15",   "phone+ phone_b+"),
    ("aac_st2_hevc",         "25",       "aac",      "mux",  "sony music"),
    ("mkv_st2",              "25",       "aac",      "mkv",  "hero speech", "head"),
    ("mkv_st2_start",        "25",       "aac",      "mkv",  "hero speech", "start"),
    ("mkv_mo2",              "30",       "aac",      "mkv",  "a7.L a7.R", "head"),
    ("s16le_st2",            "25",       "pcm_s16le", "mux", "sony speech"),
    ("s16le_st2_each",       "30000/1001", "pcm_s16le", "1", "hero music"),
    ("s16le_st2_half",       "25",       "pcm_s16le", "12",  "gopro talk"),
    ("s16le_st2_50",         "50",       "pcm_s16le", "1",   "a7 song"),
    ("s16le_mo2",            "30",       "pcm_s16le", "mux", "a7.L a7.R"),
    ("s16le_mo2_sec",        "25",       "pcm_s16le", "25",  "speech.M sony.M"),
    ("s16be_mo2_each",       "25",       "pcm_s16be", "1",   "a7.L a7.R"),
    ("s16be_mo2_hiss",       "25",       "pcm_s16be", "1",   "studio.L studio.R"),
    ("s16be_mo4",            "25",       "pcm_s16be", "mux", MONO4),
    ("s16be_mo4_each",       "30000/1001", "pcm_s16be", "1", MONO4),
    ("s16be_mo8_each",       "25",       "pcm_s16be", "1",   MONO8),
    ("s24le_st2_each",       "25",       "pcm_s24le", "1",   "sony music"),
    ("s24le_mo2",            "25",       "pcm_s24le", "mux", "hero.L hero.R"),
    ("s24le_mo4_half",       "25",       "pcm_s24le", "12",  MONO4),
    ("s24le_mo8_sec",        "24",       "pcm_s24le", "24",  MONO8),
    ("s24le_mo8_each",       "30",       "pcm_s24le", "1",   MONO8),
    ("s16be_silent_2nd",     "25",       "pcm_s16be", "1",   "sony zero"),
    ("s16le_silent_1st",     "30",       "pcm_s16le", "mux", "zero speech"),
    ("s16le_silent_3",       "25",       "pcm_s16le", "1",   "speech.M zero.M hiss.M zero.M"),
    ("s24le_silent_6",       "25",       "pcm_s24le", "1",   "a7.L a7.R" + " zero.M" * 6),
    ("s16le_pauses",         "25",       "pcm_s16le", "12",  "music speech~"),
    ("s16le_same",           "25",       "pcm_s16le", "1",   "hero hero"),
    ("s16be_same_pairs",     "25",       "pcm_s16be", "1",   "a7.L a7.R a7.L a7.R"),
    ("s24le_safety",         "30000/1001", "pcm_s24le", "1", "sony sony-12"),
    ("aac_hole",             "25",       "aac",      "mux",  "sony speech", "hole"),
    ("aac_start",            "30",       "aac",      "1",    "hero music", "start"),
    ("s16be_mo4_hole",       "25",       "pcm_s16be", "1",   MONO4, "hole"),
    ("s16be_mo4_start",      "25",       "pcm_s16be", "1",   MONO4, "start"),
    ("s24le_st2_start",      "25",       "pcm_s24le", "12",  "a7 song", "start"),
    ("one_music_aac",        "25",       "aac",      "mux",  "music"),
    ("one_music_pcm",        "30000/1001", "pcm_s16le", "1", "music"),
    ("one_song_half",        "25",       "aac",      "12",   "song"),
    ("one_hiss_pcm",         "25",       "pcm_s16be", "1",   "studio"),       # a real recording that is nearly all hiss, other on each side
    ("one_hiss_s24",         "25",       "pcm_s24le", "12",  "studio"),
    ("one_speech_aac",       "30",       "aac",      "mux",  "speech~"),
    ("one_speech_pcm",       "25",       "pcm_s24le", "1",   "speech~"),
    ("one_dual_mono_aac",    "25",       "aac",      "mux",  "sony.M2"),
    ("one_dual_mono_pcm",    "25",       "pcm_s16le", "1",   "sony.M2"),
    ("one_one_side",         "25",       "pcm_s16be", "1",   "speech.L0"),    # the right side silent
    ("one_cuts_aac",         "25",       "aac",      "mux",  "cuts"),
    ("one_cuts_pcm",         "25",       "pcm_s16le", "12",  "cuts"),
    ("one_cuts_mono",        "30",       "pcm_s16be", "1",   "cuts.M"),
    ("one_50_aac",           "50",       "aac",      "mux",  "hero"),
    ("one_50_cuts",          "50",       "aac",      "1",    "cuts"),
    ("one_50_pcm",           "50",       "pcm_s16le", "1",   "sony"),
    ("one_60_aac",           "60000/1001", "aac",    "1",    "music"),
    ("one_gopro",            "60000/1001", "copy",   "mux",  "hero+"),
    ("one_mkv",              "25",       "aac",      "mkv",  "music", "head"),
    ("one_mkv_start",        "25",       "aac",      "mkv",  "music", "start"),
    ("one_mkv_silence",      "25",       "aac",      "mkv",  "cuts", "head"),    # silent AAC frames have 6 bytes
    ("one_hole",             "25",       "aac",      "mux",  "music", "hole"),
    ("one_start_pcm",        "25",       "pcm_s16le", "1",   "sony", "start")))}
#       the same files with the number of tracks told, rightly or wrongly
TOLD = [("aac_st2", 2), ("aac_same", 2), ("aac_mo6", 6), ("s16le_st2_half", 2), ("s16le_mo2_sec", 2), ("s16be_mo8_each", 8), ("s24le_silent_6", 8), ("aac_st2_50", 2), ("aac_st2_each", 3), ("s16le_st2_each", 3), ("one_music_aac", 2), ("one_50_pcm", 2)]
# What the program cannot do yet. These are run and shown, but do not make the test fail.
KNOWN = dict(one_hiss_pcm="nearly pure hiss is not recognized as sound", s16be_mo2_hiss="nearly pure hiss is not recognized as sound", one_hiss_s24="nearly pure hiss is taken for something else",
             s24le_st2_start="the file starts within 12 pictures and their sound: up to so much is unknown between the two, also with one track",
             aac_2_sec_start="as above", s16le_4_sec_hole="the hole counts as sound, but not as pictures", s24le_4_sec_hole="the hole counts as sound, but not as pictures")
JOBS = {n: (n, 0) for n in CASES} | {f"{n} tracks {k}": (n, k) for n, k in TOLD if n in CASES}

# ---- the sound

def ffmpeg(*a, data=None):
    r = subprocess.run(["ffmpeg", "-v", "error", "-y", *a], input=data, capture_output=True)
    if r.returncode: raise RuntimeError(r.stderr.decode(errors="replace")[-500:])
    return r.stdout

def voice(seed):
    """Syllables of a voice whose pitch and vowels wander, hissing consonants and pauses between words."""
    import numpy as np
    r = np.random.default_rng(seed); n = D * 48000; t = np.arange(n); at, f, amp, hiss = [0], [r.uniform(90, 200)], [0], [0]; F = [(500, 1500, 2500)]
    while at[-1] < n:
        at.append(at[-1] + int(r.uniform(.05, .16) * 48000)); k = r.random(); f.append(np.clip(f[-1] * r.uniform(.85, 1.18), 80, 260)); F.append((r.uniform(250, 850), r.uniform(800, 2400), r.uniform(2300, 3300)))
        amp.append(r.uniform(.3, 1) if k < .65 else 0); hiss.append(r.uniform(.1, .4) if .65 <= k < .82 else 0)
        if k > .95: at.append(at[-1] + int(r.uniform(.2, .6) * 48000)); f.append(f[-1]); F.append(F[-1]); amp.append(0); hiss.append(0)
    g = lambda v: np.interp(t, at, v)
    pitch = g(f) * (1 + .015 * np.sin(t / 48000 * 2 * np.pi * 5.3)); ph = np.cumsum(pitch) * 2 * np.pi / 48000; f1, f2, f3 = (g([x[i] for x in F]) for i in range(3)); y = np.zeros(n)
    for h in range(1, 26): q = pitch * h; y += np.sin(ph * h + h) * (np.exp(-((q - f1) / 130) ** 2) + .5 * np.exp(-((q - f2) / 180) ** 2) + .25 * np.exp(-((q - f3) / 250) ** 2) + .02)
    y = y * g(amp) * .3 + np.diff(r.normal(size=n + 1)) * g(hiss) * .12
    return np.stack([y, np.roll(y, 9) * .9]) + r.normal(size=(2, n)) * 3e-4

def band(seed, step):
    """Notes and drums, each at its own place between left and right, some only on one side."""
    import numpy as np
    r = np.random.default_rng(seed); n = D * 48000; y = np.zeros((2, n)); scale = 110 * 2 ** (np.array([0, 3, 5, 7, 10, 12, 15, 19, 24, 27]) / 12)
    for at in np.arange(0, D, step):
        i = int((at + r.uniform(0, .02)) * 48000)
        for _ in range(r.integers(1, 4)):
            m = min(n - i, int(r.uniform(.2, 1.2) * 48000)); t = np.arange(m) / 48000; f = r.choice(scale) * r.choice([1, 2]); pan = r.choice([0, 0, 1, 1, r.random()])
            s = sum(np.sin(2 * np.pi * f * h * (1 + 2e-4 * h * h) * t + r.uniform(0, 6)) / h ** r.uniform(.8, 2) for h in range(1, 9)) * np.exp(-t * r.uniform(2, 7)) * np.minimum(1, t * 200) * r.uniform(.05, .16)
            y[0, i:i + m] += s * (1 - pan); y[1, i:i + m] += s * pan
        m = min(n - i, 7200); s = r.normal(size=m) * np.exp(-np.arange(m) / r.uniform(300, 2500)) * r.uniform(.02, .2); pan = r.uniform(.2, .8); y[0, i:i + m] += s * (1 - pan); y[1, i:i + m] += s * pan
    return y + r.normal(size=(2, n)) * 1e-4

def material(name):
    """Two channels of 48 kHz sound between -1 and 1."""
    import numpy as np
    n = D * 48000; r = np.random.default_rng(len(name) * 7919 + ord(name[0]))
    if name in REAL:
        f, s = REAL[name].split(); x = np.frombuffer(ffmpeg("-ss", s, "-t", str(D), "-i", f"{ROOT}/corpus/{f}", "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-f", "f32le", "-"), "<f4").reshape(-1, 2).T.astype(float)
        return np.pad(x, ((0, 0), (0, max(0, n - x.shape[1]))))[:, :n]
    if name in ("speech", "talk"): return voice(11 if name == "speech" else 23)
    if name in ("music", "song"): return band(5, .25) if name == "music" else band(8, .4)
    if name == "bursts":
        e = np.repeat(r.choice([0, .02, .1, .4], n // 9600 + 1), 9600)[:n]; k = np.exp(-np.arange(64) / 9); return np.stack([np.convolve(r.normal(size=n), k / k.sum() * 2, "same") * e for _ in "LR"]) * .5
    if name == "cuts": m = [material(x) for x in ("speech", "sony", "music", "hero", "bursts", "phone")]; return np.concatenate([m[i % 6][:, i * 24000:(i + 1) * 24000] for i in range(D * 2)], 1)
    return r.normal(size=(2, n)) * (4e-5 if name == "hiss" else 0)

def track(spec):
    """The sound of one track as in the list of cases; rows are channels."""
    import numpy as np
    s, gap = spec.rstrip("~"), spec.endswith("~"); s, _, db = s.partition("-"); s, _, side = s.partition("."); x = material(s) * 10 ** (-int(db or 0) / 20)
    if side: x = {"L": x[:1], "R": x[1:], "M": x.mean(0, keepdims=True), "M2": np.repeat(x.mean(0, keepdims=True), 2, 0), "L0": x * [[1], [0]]}[side]
    if gap: t = np.arange(x.shape[1]) / 48000; x = x * ((t % 6 > 3.7) | (t < 1))                 # one second, then long stretches of nothing
    return np.clip(x, -.99, .99)

# ---- the files

def video(fps, codec):
    """Pictures with a moving subject and some grain, made once for each picture rate."""
    f = f"{DIR}/pictures/{codec[6:].split()[0]}_{fps.replace('/', '_')}.mp4"
    if not os.path.exists(f):
        g = round(eval(fps)); ffmpeg("-f", "lavfi", "-i", f"testsrc2=s=640x360:r={fps}:d={D},noise=alls=6:allf=t", *codec.split(), "-g", str(g), f + ".tmp.mp4"); os.replace(f + ".tmp.mp4", f)
    return f

def packets(path, sound_only=False):
    """[(track, 0 is the pictures; seconds; samples in the track before it, how many; place in the file, size)] in file order, rate"""
    import av
    out, rate, then = [], 0, {}
    with av.open(path) as c:
        s = [c.streams.video[0], *c.streams.audio]; k = {x.index: i for i, x in enumerate(s)}
        for p in c.demux(s):
            if not p.size: continue
            i = k[p.stream.index]; t = float(p.pts * p.time_base); a = p.stream.codec_context if i else None; rate = a.rate if i else rate
            at = round(t * a.rate) if i else 0; n = 0 if not i else 1024 if a.name == "aac" else p.size // (a.channels * (3 if "24" in a.name else 2))
            if i and abs(at - then.get(i, at)) < .005 * a.rate: at = then.get(i, at)                 # times in MKV are rounded to 1 ms
            then[i] = at + n; out.append((i, t, at, n, p.pos, p.size))
    return sorted(out, key=lambda x: x[4]), rate

def build(name):
    """Makes the original and the broken file, and the list of the pieces that are still in it."""
    import numpy as np
    fps, codec, layout, tracks, damage, _ = CASES[name]; tracks = tracks.split(); ext = "mkv" if layout == "mkv" else "mov" if "pcm" in codec else "mp4"; f, whole, tmp = f"{DIR}/{name}.{ext}", f"{DIR}/whole/{name}.{ext}", f"{DIR}/whole/{name}.tmp.{ext}"
    ins, maps, wavs = [], [], []
    for i, t in enumerate(tracks):
        if t[-1] == "+": q, s = REAL[t[:-1]].split(); w = f"{DIR}/whole/{name}.{i}.aac"; wavs.append(w); ffmpeg("-ss", s, "-t", str(D), "-i", f"{ROOT}/corpus/{q}", "-map", "0:a:0", "-c", "copy", w); ins += ["-i", w]
        else:
            x = track(t); w = f"{DIR}/whole/{name}.{i}.raw"; wavs.append(w); r = np.random.default_rng(i); full = 2 ** 23 if "24" in codec else 2 ** 15; q = np.round(x * (full - 1)).astype(np.int64)
            open(w, "wb").write((q.T << (8 if "24" in codec else 16)).astype("<i4").tobytes()); ins += ["-f", "s32le", "-ar", "48000", "-ac", str(len(x)), "-i", w]
        maps += ["-map", f"{i + 1}:a:0"]
    # AAC without noise substitution: a decoder draws that noise at random, so that no two runs would give equal samples
    ffmpeg("-i", video(fps, X265 if "hevc" in name else X264), *ins, "-map", "0:v:0", *maps, "-c:v", "copy", "-c:a", codec, *(["-aac_pns", "0", "-b:a", f"{96 if all('.' in t for t in tracks) else 160}k"] if codec == "aac" else []), "-map_metadata", "-1", tmp)
    for w in wavs: os.remove(w)
    b = open(tmp, "rb").read(); P, rate = packets(tmp); ch = channels(tmp)
    if layout in ("mux", "mkv"): d = b if layout == "mkv" else whole_without_index(b)
    else:
        # the pieces in the order a camera would write them
        head = b[:b.index(b"mdat") + 4]; wide = int.from_bytes(head[-8:-4], "big") == 1; head = head[:-8] + b"\x7f\xff\xff\xffmdat"; v = [p for p in P if not p[0]]; v.sort(key=lambda p: p[4]); step = abs(int(layout)); out, new, pos = [head], [], len(head)
        a = []
        for i in range(1, len(tracks) + 1):
            q = [p for p in P if p[0] == i]
            if "pcm" in codec: a.append((b"".join(b[p[4]:p[4] + p[5]] for p in q), ch[i - 1] * (3 if "24" in codec else 2)))
            else: a.append((q, 0))
        rf = eval(fps); had = [0] * len(tracks)
        for k in range(0, len(v), step):
            group = [(0, p[1], 0, 0, b[p[4]:p[4] + p[5]]) for p in v[k:k + step]]; end = (k + step) / rf; snd = []
            for i, (q, unit) in enumerate(a):
                if unit:
                    e = min(len(q) // unit, int(end * rate)); snd.append((i + 1, had[i] / rate, had[i], e - had[i], q[had[i] * unit:e * unit])); had[i] = e
                else:
                    while had[i] < len(q) and q[had[i]][1] < end: p = q[had[i]]; snd.append((*p[:4], b[p[4]:p[4] + p[5]])); had[i] += 1
            for p in (snd + group if layout[0] == "-" else group + snd): new.append((*p[:4], pos, len(p[4]))); out.append(p[4]); pos += len(p[4])
        d = b"".join(out); P = new
    first, end = 0, int(len(d) * .8) + 1; hole = (0, 0)
    if damage == "start": first = int(len(d) * .12) + 1
    if damage == "head": first = d.index(b"\x1f\x43\xb6\x75")     # an MKV without what stands before its first pictures
    if damage == "hole": hole = (int(len(d) * .4) + 1, int(len(d) * .44) + 1); d = d[:hole[0]] + bytes(hole[1] - hole[0]) + d[hole[1]:]
    open(f + ".tmp", "wb").write(d[first:end]); rows = []
    for i, t, s, n, pos, size in P:
        for k in range(0, max(n, 1), 1024):              # long pieces of raw sound in parts, so that one bad spot does not count for all
            m = min(1024, n - k) if n else 0; lo, hi = (pos + k * size // n, pos + (k + m) * size // n) if n else (pos, pos + size)
            rows.append((i, s + k, m, lo >= first and hi + (16 if ext == "mkv" else 0) <= end and (hi <= hole[0] or lo >= hole[1])))
    np.save(f"{DIR}/whole/{name}.npy", np.array(rows)); os.replace(tmp, whole); os.replace(f + ".tmp", f); rel = lambda p: os.path.relpath(p, ROOT).replace("\\", "/")
    return name, dict(file=rel(f), original=rel(whole), pieces=rel(f"{DIR}/whole/{name}.npy"), tracks=len(tracks), channels=ch, rate=rate, codec=codec if codec != "copy" else "aac", fps=eval(fps), video="hevc" if "hevc" in name else "h264", layout=layout, content=tracks, damage=damage, made_from=list(CASES[name]))

def whole_without_index(b):
    from gopro import cut
    d, _, _ = cut(b, 1); return d

def channels(path):
    import av
    with av.open(path) as c: return [s.codec_context.channels for s in c.streams.audio]

def make(names, pool):
    os.makedirs(DIR + "/whole", exist_ok=True); os.makedirs(DIR + "/pictures", exist_ok=True); f = DIR + "/list.json"; have = json.load(open(f, encoding="utf-8")) if os.path.exists(f) else {}
    todo = [n for n in names if have.get(n, {}).get("made_from") != list(CASES[n]) or not all(os.path.exists(f"{ROOT}/{have[n][k]}") for k in ("file", "original", "pieces"))]
    list(pool.map(video, *zip(*{(CASES[n][0], X265 if "hevc" in n else X264) for n in todo}))) if todo else None
    for n, x in pool.map(build, todo): have[n] = x
    if todo: open(f + ".tmp", "w", encoding="utf-8").write("{\n" + ",\n".join(f" {json.dumps(n)}: {json.dumps(have[n])}" for n in CASES if n in have) + "\n}\n"); os.replace(f + ".tmp", f)
    return {n: x for n, x in have.items() if n in CASES}

# ---- the judge

def listen(path):
    """[(rate, sample number of the first one, samples, one row per channel, which of them are there)] of all tracks, with the start that players skip"""
    import av, numpy as np
    out = []
    with av.open(path) as c: count = len(c.streams.audio)
    for i in range(count):
        with av.open(path) as c:
            s = c.streams.audio[i]; x = s.codec_context; x.options = {"flags2": "+skip_manual"}; parts = []; at = None
            for p in c.demux(s):
                if not p.size: continue
                t = round(float((p.pts if p.pts is not None else 0) * p.time_base) * x.rate)
                if at is None or abs(t - at) > .005 * x.rate: at = t                                 # times in MKV are rounded to 1 ms
                try: fs = p.decode()
                except av.error.FFmpegError: continue
                for f in fs: y = f.to_ndarray(); y = y if f.format.is_planar else y.reshape(-1, x.channels).T; parts.append((at, y)); at += y.shape[1]
            if not parts: out.append((x.rate, 0, np.zeros((x.channels, 0)), np.zeros(0, bool))); continue
            lo = min(p[0] for p in parts); hi = max(p[0] + p[1].shape[1] for p in parts); y = np.zeros((x.channels, hi - lo), parts[0][1].dtype); there = np.zeros(hi - lo, bool)
            for a, q in parts: y[:, a - lo:a - lo + q.shape[1]] = q; there[a - lo:a - lo + q.shape[1]] = True
            out.append((x.rate, lo, y, there))
    return out

def seen(path):
    """{end of the coded picture: seconds}. Pictures are copied as they are, so nothing has to be decoded; what occurs twice is left out."""
    import av
    out, twice = {}, set()
    with av.open(path) as c:
        if not c.streams.video: return {}
        for p in c.demux(video=0):
            if p.size and p.pts is not None: k = hashlib.md5(bytes(p)[-60:]).digest(); twice |= {k} & out.keys(); out[k] = float(p.pts * p.time_base)
    return {k: t for k, t in out.items() if k not in twice}

def share(ref, got, rows, shift, quick=False):
    """(share of the surviving samples that are exact and in place, share that is exact but elsewhere, seconds they are off in the middle)"""
    import numpy as np
    rate, r0, x, _ = ref; rate2, g0, y, there = got
    if rate != rate2 or len(x) != len(y): return 0., 0., None
    aac = x.dtype.kind == "f"
    if x.dtype != y.dtype: y = y.astype(np.int64) << 8 * (x.dtype.itemsize - y.dtype.itemsize) if x.dtype.itemsize > y.dtype.itemsize else y.astype(np.int64) >> 8 * (y.dtype.itemsize - x.dtype.itemsize)
    eq = (lambda a, b: np.abs(a - b) < SAME) if aac else (lambda a, b: a == b)
    def fits(b, i): return 0 <= i and i + b.shape[1] <= y.shape[1] and there[i] and there[i + b.shape[1] - 1] and eq(y[:, i:i + b.shape[1]], b).all()
    def find(b, lo, hi):
        lo, hi = max(0, lo), min(y.shape[1] - b.shape[1], hi)
        if hi < lo: return None
        k = np.argsort(np.abs(b).sum(0))[-3:]; ok = np.ones(hi - lo + 1, bool)
        for j in k: ok &= eq(y[:, lo + j:hi + j + 1], b[:, j:j + 1]).all(0)
        c = np.flatnonzero(ok) + lo; c = c[np.argsort(np.abs(c - (lo + hi) // 2))][:400]            # silence fits everywhere: the nearest first
        return next((int(i) for i in c if fits(b, i)), None)
    all_ = good = 0; last = other = None; off = []; before = None; w = int(NEAR * rate); use, lost = [], []
    for s, n, alive in rows.tolist():
        if alive and n and (not aac or before == s) and s >= r0 and s - r0 + n <= x.shape[1]: use.append((s, n))      # an AAC frame needs the one before it
        before = s + n if alive else None
    for s, n in use[::max(1, len(use) // 40)] if quick else use:
        b = x[:, s - r0:s - r0 + n]; all_ += n; i = s - g0 + round(shift(s / rate) * rate)
        j = i + last if last is not None and fits(b, i + last) else find(b, i - w, i + w)
        if j is not None: good += n; last = j - i; off.append(last); continue
        lost.append((s, n, b))
    tried = [] if quick else lost[::max(1, len(lost) // 30)]; away = 0                                # a sample is enough to tell what went wrong
    for s, n, b in tried:
        j = s + other if other is not None and fits(b, s + other) else find(b, 0, y.shape[1])
        if j is not None: away += 1; other = j - s
    return good / max(all_, 1), away / max(len(tried), 1) * (all_ - good) / max(all_, 1), float(np.median(off)) / rate if off else None

def judge(case, out, told=0):
    """(passed, None if the program asks for the number, what was found)"""
    import numpy as np
    bad, msg = [], []; rep = json.load(open(out + "/report.json", encoding="utf-8")); n = case["tracks"]
    f = next((f"{out}/recovered.{e}" for e in ("mp4", "mov", "mkv") if os.path.exists(f"{out}/recovered.{e}")), None)
    if not f: return False, f"no file, {rep.get('status')} {rep.get('error', '')}"
    ref, got = listen(f"{ROOT}/{case['original']}"), listen(f); A, B = seen(f"{ROOT}/{case['original']}"), seen(f); rows = np.load(f"{ROOT}/{case['pieces']}")
    both = np.array(sorted((A[k], B[k] - A[k]) for k in A.keys() & B.keys())); alive = int(rows[rows[:, 0] == 0, 3].sum()); fps = rep.get("video", {}).get("fps", 0)
    if len(both) < .8 * alive: bad.append(f"only {len(both)} of {alive} pictures")
    if not len(both): return False, "; ".join(bad)
    shift = lambda t: float(np.median(both[max(0, (i := int(np.searchsorted(both[:, 0], t))) - 4):i + 5, 1]))    # how much later the pictures around this moment come now
    # In 10 s, 30 and 29.97 pictures per second differ by 10 ms, less than half an AAC frame. The place of the sound is judged below.
    if abs(fps / case["fps"] - 1) > (1.1e-3 if case["codec"] == "aac" else 2e-4): bad.append(f"{fps} fps instead of {case['fps']:.3f}")
    want, have = [(x[0], len(x[2])) for x in ref], [(x[0], len(x[2])) for x in got]; asks = any("track" in u for u in rep["uncertain"])
    says = [(x["rate"], x["channels"], x["samples"]) for x in [rep.get("audio"), *rep.get("more_audio", [])] if x]
    if [x[:2] for x in says] != have: bad.append(f"report says {[x[:2] for x in says]}")
    elif any(abs(x[2] - y[2].shape[1]) > 2048 for x, y in zip(says, got)): bad.append(f"report says {[x[2] for x in says]} samples, there are {[y[2].shape[1] for y in got]}")
    if len(got) != n: bad.append(f"{len(got)} tracks instead of {n}")
    if any(r[0] != want[0][0] for r in have): bad.append(f"rate {[r[0] for r in have]}")
    end = max(B.values())
    for i, x in enumerate(got):
        if (x[1] + x[2].shape[1]) / x[0] > end + 1.5: bad.append(f"track {i + 1} ends {(x[1] + x[2].shape[1]) / x[0] - end:.1f} s after the pictures")
    # the order must be right, except among tracks that nobody could tell apart: silent ones and equal ones
    quiet = [np.abs(x[2]).max(initial=0) < (1e-3 if x[2].dtype.kind == "f" else 1e-3 * 2 ** (8 * x[2].dtype.itemsize - 1)) for x in ref]
    alike = lambda i, j: quiet[i] or quiet[j] or ref[i][2].shape == ref[j][2].shape and (ref[i][2] == ref[j][2]).all()
    memo = {}
    def cell(i, j, quick=False):
        if (i, j, quick) not in memo: memo[i, j, quick] = share(ref[i], got[j], rows[rows[:, 0] == i + 1][:, 1:], shift, quick) if j < len(got) else (0., 0., None)
        return memo[i, j, quick]
    best = list(range(n)); need = .9
    if any(cell(i, i)[0] < need for i in range(n)) and len(got) > 1:
        for i, j in itertools.combinations(range(n), 2):                                           # exchange while it helps
            a, b = best[i], best[j]
            if cell(i, b, True)[0] + cell(j, a, True)[0] > cell(i, a, True)[0] + cell(j, b, True)[0] + .05: best[i], best[j] = b, a
    wrong = [(i + 1, j + 1) for i, j in itertools.combinations(range(n), 2) if best[i] > best[j] and not alike(i, j)]
    if wrong: bad.append(f"tracks in the order {[b + 1 for b in best]}")
    res = [cell(i, best[i]) for i in range(n)]
    if any(r[0] < need for r in res): bad.append("sound")
    msg.append(f"{len(got)} of {n} tracks {'/'.join(str(h[1]) for h in have)} ch, exact and in place " + " ".join(f"{r[0]:.0%}" for r in res) + (", exact elsewhere " + " ".join(f"{r[1]:.0%}" for r in res) if any(r[1] > .02 for r in res) else "") + ", off by " + " ".join("-" if r[2] is None else f"{r[2] * 1000:.0f}" for r in res) + " ms")
    if told and told != n and asks and bad: return None, "; ".join(["does not take the number, says so"] + bad + msg)
    return (True if not bad else None if len(got) < n and asks and not told else False), "; ".join(bad + msg + ([f"? {u}" for u in rep["uncertain"] if "track" in u]))

def run(job):
    name, case, told, exe, out = job; out = f"{out}/{name.replace(' ', '_')}"
    def once(k, to):
        shutil.rmtree(to, ignore_errors=True); t = time.time()
        try: r = subprocess.run([exe, f"{ROOT}/{case['file']}", "-o", to, *(["--tracks", str(k)] if k else [])], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
        except subprocess.TimeoutExpired: return False, "timeout", 300
        t = time.time() - t
        if r.returncode not in (0, 1): return False, f"exit code {r.returncode} {(r.stderr.strip().splitlines() or ['?'])[0][:200]}", t
        try: return *judge(case, to, k), t
        except Exception as e: return False, f"cannot be judged: {type(e).__name__} {e}", t
    ok, m, t = once(told, out)
    if ok is None and not told: k, more, _ = once(case["tracks"], out + "_told"); m += f"\n       with the number told: {'right' if k else 'WRONG'}: {more}"
    return name, ok, f"{t:.1f} s {m}"

# ---- the judge judged

FAKES = dict(right=True, moved_20ms=True, swapped=False, moved_200ms=False, one_missing=False, strung=False, mixed=False, slow=False)

def fake(case, kind, out):
    """A result made of the original: as it is, or wrong in one way."""
    import av
    from fractions import Fraction
    shutil.rmtree(out, ignore_errors=True); os.makedirs(out); f = f"{out}/recovered.mkv"; n = case["tracks"]; per = 1024; says = []
    with av.open(f"{ROOT}/{case['original']}") as c, av.open(f, "w") as o:
        s = [c.streams.video[0], *c.streams.audio]; order = list(range(n)); order = order[::-1] if kind == "swapped" else order[:1] if kind == "strung" else order[:-1] if kind == "one_missing" else order
        v = o.add_stream_from_template(s[0]); a = [o.add_stream_from_template(s[k + 1]) for k in order]; at = [0] * len(a); count = [0] * n; rate = case["rate"]; index = {x.index: i for i, x in enumerate(s)}; end = [0] * len(a)
        for p in c.demux(s):
            if not p.size: continue
            i = index[p.stream.index]
            if not i: p.stream = v; o.mux(p); continue
            k = i - 1; size = per if case["codec"] == "aac" else p.size // (case["channels"][k] * (3 if "24" in case["codec"] else 2)); t = Fraction(p.pts) * p.time_base; count[k] += 1
            if kind == "strung": to = 0; t = Fraction(at[0], rate)
            elif kind == "mixed": to = (k + count[k]) % n; t = Fraction(at[to], rate)
            elif k not in order: continue
            else: to = order.index(k)
            if kind.startswith("moved"): t += Fraction(int(kind[6:-2]), 1000)
            if kind == "slow": t = t * 11 / 10
            q = av.Packet(bytes(p)); q.time_base = Fraction(1, rate); q.pts = q.dts = round(t * rate); q.duration = size; q.stream = a[to]; at[to] += size; o.mux(q)
    for x in listen(f): says.append(dict(codec=case["codec"], channels=len(x[2]), rate=x[0], samples=x[2].shape[1], clean=1.))
    json.dump(dict(status="recovered", uncertain=[], video=dict(fps=case["fps"]), audio=says[0] if says else None, more_audio=says[1:]), open(out + "/report.json", "w"))

def trial(job):
    name, case, kind, out = job; out = f"{out}/judge/{name}_{kind}"; want = FAKES[kind]; same = len(set(case["content"])) == 1 or sum(not x.startswith(("zero", "hiss")) for x in case["content"]) < 2
    if kind in ("swapped", "mixed", "strung", "one_missing") and case["tracks"] == 1: return None
    if kind == "swapped" and same: want = True
    if kind == "mixed" and (len(set(case["content"])) == 1 or len(set(case["channels"])) > 1): return None      # nothing would be wrong, or it cannot be written
    try: fake(case, kind, out); ok, m = judge(case, out)
    except Exception as e: ok, m = None, f"{type(e).__name__} {e}"
    shutil.rmtree(out, ignore_errors=True); return f"{name} {kind}", ok is want, f"{'passes' if ok else 'fails' if ok is False else '?'}: {m}"

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*", help="cases, or how their names begin"); ap.add_argument("--out", default=f"{ROOT}/out/cli_tracks"); ap.add_argument("-j", type=int, default=6); ap.add_argument("--make", action="store_true"); ap.add_argument("--judge", action="store_true"); ap.add_argument("--long", action="store_true")
    ap.add_argument("--exe", default=f"{ROOT}/build_cli/core/cli/uncorrupt" + (".exe" if os.name == "nt" else ""))
    a = ap.parse_args(); a.out = os.path.abspath(a.out); os.environ.setdefault("UNCORRUPT_THREADS", "2"); names = [x for x in JOBS if not a.names or any(x == y or x.startswith(y) for y in a.names)]
    with ProcessPoolExecutor(a.j) as pool:
        cases = make(list(dict.fromkeys(JOBS[x][0] for x in names)), pool)
        if a.make: print(len(cases), "files in", DIR); sys.exit()
        if a.judge: res = [r for r in pool.map(trial, [(n, cases[n], k, a.out) for n in dict.fromkeys(JOBS[x][0] for x in names) for k in FAKES]) if r]
        else:
            slow = sorted(names, key=lambda x: "pcm" not in CASES[JOBS[x][0]][1] or "same" not in x)       # the longest first, so that nothing waits for them at the end
            res = sorted(pool.map(run, [(x, cases[JOBS[x][0]], JOBS[x][1], os.path.abspath(a.exe), a.out) for x in slow]), key=lambda r: names.index(r[0]))
    for x, ok, m in res: print("PASS" if ok else "ASK " if ok is None else "KNOWN" if x in KNOWN else "FAIL", f"{x:22}", m, f"[{KNOWN[x]}]" if ok is False and x in KNOWN else "")
    print(sum(r[1] is True for r in res), "of", len(res), "passed,", sum(r[1] is None for r in res), "left to the user,", sum(r[1] is False and r[0] in KNOWN for r in res), "known not to work"); sys.exit(any(r[1] is False and r[0] not in KNOWN for r in res) or not res)
