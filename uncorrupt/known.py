"""Settings of cameras that use tables of their own, which no amount of trying would find. Only used where the file bears the camera's marks.

Wrong tables decode without a single error, the pictures just drift away until the next keyframe. So a clean decode proves
nothing here: tables are chosen by how well every keyframe continues the pictures before it, and only believed if it does."""
import re
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import numpy as np
from . import h264, infer, search, visual
from .h264 import SC
from .reference import avc_pps

# Sony XAVC S, H.264 with 8 bits. Each set is all one recording of that model holds; the camera goes through the ids 3 to 0 as
# the picture gets easier to store, so a recording may lack some, and other models or modes may well use other tables.
# full: that recording used the full brightness range, a hint for pictures that fit both.
SETS = {
    "ILCE-7M3": dict(pps=(                               # 4K 25p
        "287b8f388248520ce4c64444124290672632211049321644d2a8824990b226952215349d221cc5311d1510cd1ca3849394418591a28a30de30c35a1861b1884885510ab5d7afa74e8409f8889f113f323e647991ccab",
        "2826e3ce20448520c11123319111022429060889198c88440893272649220449939324888248d274887314c47453231487638491d14408169a62840de3040f68718230821e39544124d75ebebf182fe290bf1485f1441b8c436310d18ab0")),
    "ILCE-7SM2": dict(full=1, pps=(                              # 4K 23.976p
        "28ee3ce23fffc9fffd11fffe4fffe88ffffffffffffffff11ffffffffffffffff0",
        "285b8f38826520cc48c2c614232088cc202708161028204413c82721642e411198404e102c2050408854d27a47314c474532316728c12474510205a68a28c378c103ce61860fc382c361a171510ab5b4fafae5b142fe290bec545f1441ad0a4118e28b14788c",
        "287b8f388248520c2448c2c6142b20884308170816102871104932172164289904421840b840b0814388854d274887314c4745323151ca38491d14408169a28a30de3040f3986183f0d0b0e8686c4442ad75ebebbb182fe290bec545f1441ad0a415840a111c266c",
        "2826e3ce20448520c1112331908c83210c21c2184208110224c9c9922641908610e10c2104088248d274887314c47453231487638491d14408169a62840de3040f3987183b0e0b0d8685c544124d75ebebf182fe290bf1485f1441ad0c413848a13091e230")),
    "ILCE-7S": dict(pps=("28ee040570c0",), lists=(       # HD 50p: one set, the tables are in the sps
        (12, 16, 16, 18, 16, 18, 22, 26, 26, 22, 30, 30, 30, 35, 35, 28),
        None,
        None,
        (11, 16, 16, 18, 18, 18, 20, 20, 20, 20, 21, 21, 21, 22, 22, 20),
        None,
        None,
        (12, 14, 14, 16, 15, 16, 17, 16, 16, 17, 18, 19, 16, 19, 18, 20, 22, 22, 22, 22, 20, 22, 24, 26, 26, 26, 24, 22, 29, 29, 29, 29, 29, 29, 29, 29, 33, 34, 34, 34, 34, 34, 33, 35, 35, 36, 36, 35, 35, 36, 36, 36, 36, 36, 37, 37, 37, 37, 38, 38, 38, 39, 39, 40),
        (11, 14, 14, 16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20, 20, 21, 21, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 23, 23, 23, 23, 23, 23, 24, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25)))}
CAMERA = re.compile(rb"\x00\x1c\x01\x00.{4}\xf0\x01\x00\x10", re.S)       # head of the camera data stored with every picture
SMOOTH, WRONG, CLEAR = 1.3, 1.7, .15                     # keyframe steps against usual ones: 0.9 to 1.4 with the right tables, from 1.74 with wrong ones (two whole recordings)

@dataclass(frozen=True)
class Sony(h264.Config):
    model: str = ""
    def headers(c): return SC + c.sps() + b"".join(SC + bytes.fromhex(x) for x in SETS[c.model]["pps"])

def camera_data(data):
    """([(start, end)] of the camera data, pictures per second as a whole number or None)."""
    p = [m.start() for m in CAMERA.finditer(data)]
    if len(p) < 4: return [], None
    size, n = Counter(b - a for a, b in zip(p, p[1:])).most_common(1)[0]      # it lies in rows, one block per picture
    if n < 2 or size > 1 << 16: return [], None
    heads = [data[a:a + 20] for a in p if a + 20 <= len(data)]; (fps, n), = Counter(int.from_bytes(h[18:20], "big") for h in heads).most_common(1)
    # behind the marker: hours, minutes, seconds, picture and how many of them make a second
    return [(a, min(a + size, b)) for a, b in zip(p, [*p[1:], len(data)])], fps if fps in (24, 25, 30, 50, 60, 100, 120) and n > .9 * len(heads) and all(h[17] < fps for h in heads if h[19] == fps) else None

def rate(tick):
    """(pictures per second, doubts) from the camera's count alone: these cameras run a thousandth slower than 24, 30, 60 and 120."""
    if tick % 24 and tick % 30: return tick, []
    return tick * 1000 / 1001, [f"{tick * 1000 / 1001:.3f} fps rather than exactly {tick} is what this make usually records"]

def silence(gaps, sizes, tick):
    """Sound without a single sample to judge by, if there is as much of it as this make stores: 48 kHz, 16 bit, stereo."""
    runs = [g for g in gaps if len(g) >= 256]; at = [i for i, n in enumerate(sizes) if n]
    if len(at) < 3 or sum(g.count(0) for g in runs) < .99 * sum(map(len, runs)): return None
    per = sum(sizes[at[0]:at[-1]]) / (at[-1] - at[0]) * tick
    return dict(codec="pcm_s16be", channels=2, rates=[48000], clean=1, runs=runs) if abs(per / 192000 - 1) < .02 else None

def marked(data, blocks): return b"XAVC" in data[:4096] or len(blocks) >= 8

def spans(cfg, pics, count=4, longest=150):
    """Stretches from one keyframe to the next, all steps equally long: where pictures are stored out of order, without those nothing refers to."""
    skip = any(infer.Slice(p[0]).type == "B" for p in pics); keys = [i for i, p in enumerate(pics) if cfg.key(p)]; out = []; seen = set()
    for a, b in zip(keys, [*keys[1:], len(pics) - 1]):
        s = [p for p in pics[a:b + 1] if not skip or p[0][0] >> 5]; intra = [i for i, p in enumerate(s) if infer.Slice(p[0]).type == "I"]
        if len(intra) > 1 and intra[-1] > 2: out.append(s[:intra[-1] + 1][:longest])
    out.sort(key=len); pick = []
    for s in out:                                        # those that show a further table first
        ids = {infer.Slice(p[0]).pps for p in s}
        if not ids <= seen: pick.append(s); seen |= ids
    return [s for s in [*pick, *(s for s in out if s not in pick)][:3 * count] if cfg.complete(s)][:count]

def compare(cfgs, runs):
    """For each of the settings: (jump as in visual.settle, keyframe steps against usual ones, ids seen where that went well)."""
    jobs = [(c, r) for c in cfgs for r in runs]
    with ThreadPoolExecutor(4) as ex: got = list(ex.map(lambda j: visual.seams(*j), jobs))
    out = []
    for c in cfgs:
        s = [x for (d, _), g in zip(jobs, got) if d is c for x in g]
        out.append((float(np.median([x[0] for x in s])), float(np.median([x[1] for x in s])), {i for x in s if x[1] < SMOOTH for i in x[2]}) if s else (9., 9., set()))
    return out

def sony(cfg, pics, want=None):
    """Tables for a Sony recording that has been read as cfg. Returns (settings with tables or None, doubts, ranking).
    want: the user's choice, 0 for none, else the place in SETS."""
    ids = Counter(infer.Slice(p[0]).pps for p in pics); common = {i for i in ids if i in (cfg.pps_id, *cfg.more_pps)}
    base = search.display_crop(cfg); fits = []
    for name, s in SETS.items():
        have = [avc_pps(bytes.fromhex(x))["pps_id"] for x in s["pps"]]
        # the set may lack an id that a few pictures use, but not one that many use
        if sum(ids[i] for i in common - {*have}) > .05 * len(pics) or cfg.pps_id not in have and not common & {*have}: continue
        c = Sony(**{k: v for k, v in base.__dict__.items() if k not in ("pps_id", "more_pps", "lists", "scaling", "chroma_qp")}, model=name, lists=s.get("lists", ()), pps_id=have[0], more_pps=tuple(have[1:]))
        v = c.judge([p for p in pics if infer.Slice(p[0]).pps in have][:12])
        if v.frames and v.bad_frames <= .2 * v.frames: fits.append((len({*have} ^ {*common}), c))
    fits = [c for _, c in sorted(fits, key=lambda x: x[0])]                    # without any other evidence: the set with the same ids
    name = lambda c: getattr(c, "model", "") or "no tables"; tell = lambda c: f"{name(c)}: --set tables={[*SETS].index(c.model) + 1 if name(c) in SETS else 0}"
    if want is not None:
        c = next((c for c in fits if want and c.model == [*SETS][want - 1]), None)
        return c, [] if c or not want else [f"the tables of {[*SETS][want - 1]} do not read this file"], []
    if not fits: return None, ["a Sony recording, but it reads with none of the scaling tables known so far: brightness and colours are only roughly right"], []
    runs = spans(cfg, pics)
    if not runs: return fits[0], [f"the scaling tables of the {fits[0].model} are a guess, there are no two keyframes to check them with (others: " + ", ".join(map(tell, [*fits[1:], base])) + ")"], []
    every = [*fits, base]; got = compare(every, runs); order = sorted(range(len(every)), key=lambda i: got[i][0]); best = every[order[0]]; jump, step, sure = got[order[0]]
    ranking = [dict(tables=name(every[i]), jump=round(got[i][0], 3), step=round(got[i][1], 2)) for i in order]; doubt = []
    if step >= WRONG: doubt.append(f"a Sony recording, but none of the scaling tables known so far is right: every keyframe jumps ({step:.1f} times the usual step with {name(best)}), so brightness and colours are only roughly right")
    elif step >= SMOOTH: doubt.append(f"the scaling tables ({name(best)}) fit best of those known so far, but are not proven: keyframes jump {step:.1f} times the usual step")
    elif got[order[1]][0] - jump < CLEAR: doubt.append(f"the scaling tables ({name(best)}) were a close call, runner-up {tell(every[order[1]])}")
    elif best is not base and (rest := common - sure): doubt.append(f"the scaling tables of the {best.model} fit, but those with id {', '.join(map(str, sorted(rest)))} could not be checked ({sum(ids[i] for i in rest)} of {len(pics)} pictures)")
    return best if best is not base else None, doubt, ranking
