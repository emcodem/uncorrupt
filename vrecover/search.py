"""Find what slice headers cannot tell (size, QP base, 8x8 transform, reference count) by decoding."""
import re
from concurrent.futures import ThreadPoolExecutor
from math import gcd
from .h264 import judge
from .infer import Slice, infer

ERR = re.compile(r"error while decoding MB (\d+) (\d+)")
WIDE, ROWS = 256, 10
CROPS = {1088: 1080, 368: 360, 544: 540, 2176: 2160, 272: 270, 864: 854, 1456: 1440, 184: 180, 608: 600, 976: 960}

def pictures(nals):
    """Group slices into pictures; each picture is a list of slice NAL units."""
    out = []
    for n in nals:
        if n[0] & 31 not in (1, 5): continue
        if n[1] & 0x80 or not out: out.append([])        # first_mb_in_slice == 0
        out[-1].append(n)
    return out

def progress(cfg, nal):
    """How many macroblocks of one slice decode before anything goes wrong."""
    v = judge(cfg, [[nal]], log=True)
    for m in v.log:
        e = ERR.search(m)
        if e: return int(e[2]) * cfg.width_mbs + int(e[1]), False
    return v.decoded, v.errors == 0

def tall(w): return min(256, 36864 // w) & ~1

def find_size(cfg, keys, reach, note):
    """Try every width; the right one decodes the keyframe to a whole number of rows and stops there."""
    first = keys[0]
    starts = [Slice(n).first_mb for n in first[1:]]
    g = 0
    for s in starts: g = gcd(g, s)
    if starts: note(f"{len(first)} slices per picture, starting at multiples of {g} blocks")
    widths = list(range(4, WIDE + 1))
    if not cfg.frame_mbs_only: g = 0
    # slices nearly always start on a row, so try divisors of g first
    order = sorted(widths, key=lambda w: (bool(g) and g % w != 0, abs(w - reach)))
    stop = starts[0] if starts else None
    def quick(w):
        rows = ROWS if stop is None else min(tall(w), -(-stop // w) + 2 & ~1)
        c = cfg.with_(width_mbs=w, height_mbs=max(2, rows))
        n, ok = progress(c, first[0])
        full = c.width_mbs * c.height_mbs
        if stop is not None: return w, n / stop, ok and n == stop
        return w, n / full, ok and (n == full or n % w == 0 and n >= 2 * w)
    good = []
    with ThreadPoolExecutor(6) as ex:
        for i in range(0, len(order), 24):
            res = list(ex.map(quick, order[i:i + 24]))
            for w, _, ok in res:
                if not ok: continue
                counts = []
                for k in keys[:3]:
                    v = judge(cfg.with_(width_mbs=w, height_mbs=tall(w)), [k])
                    counts.append(v.decoded if not v.errors and v.decoded % w == 0 else 0)
                hits = [c for c in counts if c]                    # damaged keyframes count for nothing
                if counts[0] and hits.count(counts[0]) * 2 > len(hits): good.append((w, counts[0] // w, hits.count(counts[0])))
            if good: break
    return good

def solve(nals, note=print):
    """Return ranked (Config, evidence dict). Nothing here looks at in-band parameter sets."""
    pics = pictures(nals)
    slices = [Slice(n) for p in pics for n in p]
    if not slices: return []
    keys = [p for p in pics if p[0][0] & 31 == 5] or [p for p in pics if Slice(p[0]).type == "I"]
    if not keys: note("no keyframe found"); return []
    keys = [k for k in keys if all(Slice(n).type == "I" for n in k)][:12]
    guesses = infer(slices)
    results, tried = [], set()
    for rank, (score, base) in enumerate(guesses):
        # stage 1: the first row does not depend on the width, so find QP base and transform flag there
        qps = [26, *sorted(set(range(52)) - {26}, key=lambda q: abs(q - 26))] if base.cabac else [26]
        probe = base.with_(width_mbs=WIDE, height_mbs=ROWS)
        tests = [probe.with_(init_qp=q, t8x8=t) for q in qps for t in (1, 0)]
        def attempt(res):
            for reach, i in res[:3]:
                if reach < 4: continue
                c = tests[i]
                if (c, id(others[0])) in tried: continue
                tried.add((c, id(others[0])))
                for w, h, seen in find_size(c, others, reach, note):
                    cc = c.with_(width_mbs=w, height_mbs=h)
                    # stage 2: inter pictures settle the reference count
                    run = pics[pics.index(others[0]):][:40]
                    best, clean = None, []
                    for n0 in dict.fromkeys((cc.nref0, 1, 2, 3, 4, 5, 6, 8, 16)):
                        for n1 in ((1, 2) if any(s.type == "B" for s in slices) else (1,)):
                            t = cc.with_(nref0=n0, nref1=n1)
                            v = judge(t, run)
                            key = (v.errors + v.bad_frames, v.concealed)
                            if best is None or key < best[0]: best = (key, t, v)
                            if key == (0, 0) and n0 not in clean: clean.append(n0)
                        if len(clean) and n0 >= 4: break
                    key, t, v = best
                    results.append((t, dict(header_bits=round(score), reach=reach, nref0_clean=clean, keyframes=seen,
                                            test_frames=v.frames, bad_frames=v.bad_frames, errors=v.errors)))
        # any keyframe may be the damaged one, so keep trying further ones until something locks
        for nth, key in enumerate(keys[:6]):
            if results and any(r[1]["bad_frames"] == 0 for r in results): break
            if nth and rank > 1: break
            others = [key] + [k for k in keys if k is not key][:3]
            with ThreadPoolExecutor(6) as ex:
                res = sorted(((r[0], i) for i, r in enumerate(ex.map(lambda c: progress(c, key[0]), tests))), reverse=True)
            attempt(res)
        if results and min(r[1]["bad_frames"] for r in results) == 0: break
    results.sort(key=lambda r: (r[1]["bad_frames"] + r[1]["errors"], -r[1]["header_bits"]))
    return results

def references(cfg, pics, clean):
    """A short test run can fit several reference counts. Over the whole stream too small ones do damage,
    while larger ones change nothing, so the smallest harmless one is right."""
    if len(clean) < 2: return clean
    values = sorted({*clean, *(n for n in (5, 6, 8, 16) if n > max(clean))})
    with ThreadPoolExecutor(6) as ex: v = list(ex.map(lambda n: judge(cfg.with_(nref0=n), pics[:120]), values))
    harm = [x.concealed + x.errors for x in v]; ok = [n for n, h in zip(values, harm) if h <= min(harm) * 1.02 + 2]
    return [n for n in ok if n <= max(clean)] or ok[:1]

def display_crop(cfg):
    w, h = cfg.width_mbs * 16, cfg.height_mbs * 16
    if (w, h) == (576, 320): return cfg.with_(crop_right=8, crop_bottom=0)      # phones: 568x320
    return cfg.with_(crop_right=w - CROPS[w] if w in CROPS else 0, crop_bottom=h - CROPS[h] if h in CROPS else 0)
