"""What the program can do, and which cases test it. Formats and options are not listed by hand: they come from the list of FFmpeg's
parts (native/components.sh) and the options of the command line (core/cli/main.cpp), so that nothing new goes untested unnoticed."""
import os, re
from .sources import ROOT, SOURCES

FEATURES = """hardware encoders|sound that cannot be found|pictures without sound|several tracks|sound in long pieces|sound alone|told, not recovered
settings from the file|wrong settings in the file|10-bit H.264|questions|answers|wrong hints|kind of file by name|writes mp4|writes mov|writes mkv
GoPro labels and telemetry|Sony scaling tables|iPhone HEVC|nothing to find""".replace("\n", "|").split("|")

# Not tested here, and why
MISSING = {
    "decodes qcelp": "FFmpeg cannot write it, and the recordings we have may not be passed on; tests/full/cli_sound.py",
    "decodes pcm_s8": "never searched for, only read from a working file", "decodes pcm_u8": "as above", "decodes pcm_alaw": "as above", "decodes pcm_mulaw": "as above",
    "reads vorbis": "cannot be read without the start of the file",
}
NAMES = dict(libx264="h264", libx265="hevc", prores_ks="prores", libopencore_amrnb="amrnb", libvo_amrwbenc="amrwb", libmp3lame="mp3", libopus="opus", libvpx="vp8", mpeg2video="mpegvideo", mp2="mpegaudio")
NAMES["libvpx-vp9"] = "vp9"; NAMES["libaom-av1"] = "av1"

def codecs(source):
    s = SOURCES[source]
    if s.clip: return [s.clip.split("_")[0]] if s.clip.startswith(("h264", "hevc")) else []
    return [NAMES.get(x.split()[0], x.split()[0]) for x in (s.video, s.sound) if x]

def wanted():
    t = open(os.path.join(ROOT, "native/components.sh"), encoding="utf-8").read(); part = lambda k: ",".join(re.findall(rf"^{k}\+?=([\w,]+)", t, re.M)).strip(",").split(",")
    rename = lambda x: {"mpeg4video": "mpeg4", "mpegvideo": "mpegvideo"}.get(x, x); out = [f"decodes {x}" for x in part("DECODERS") if x]
    out += [f"reads {rename(x)}" for x in part("PARSERS") if x and f"decodes {rename(x)}" not in out and x not in ("amr",)]
    options = re.findall(r'a == "(--[a-z-]+)"', open(os.path.join(ROOT, "core/cli/main.cpp"), encoding="utf-8").read())
    from .damage import DAMAGE
    return FEATURES + out + [f"option {o}" for o in options if o not in ("--help", "--out")] + [f"damage {d}" for d in DAMAGE]

def tested(case):
    out = set(case.covers) | {f"option {o}" for o in case.options if o.startswith("--")}
    if case.source: out |= {f"{k} {x}" for x in codecs(case.source) for k in ("decodes", "reads")}
    if isinstance(case.damage, str): out.add(f"damage {case.damage}")
    return out

def overview(cases):
    """({feature: [cases]}, [what is wrong with the lists])"""
    out = {f: [] for f in wanted()}; bad = []
    for n, c in cases.items():
        for f in tested(c):
            if f in out: out[f].append(n)
            elif f in c.covers: bad.append(f"{n}: there is no feature {f!r}")
    bad += [f"no case for: {f}" for f, l in out.items() if not l and f not in MISSING]
    bad += [f"listed as not tested, but is: {f}" for f in MISSING if out.get(f)] + [f"listed as not tested, but unknown: {f}" for f in MISSING if f not in out]
    return out, bad
