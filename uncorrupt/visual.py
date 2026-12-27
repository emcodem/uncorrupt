"""Parameters the decoder cannot check (chroma QP, CAVLC base QP), judged by eye.

Wrong values drift away over a group of pictures, then jump back at the next keyframe.
Right values make each keyframe look like the picture before it.
"""
from concurrent.futures import ThreadPoolExecutor
import numpy as np

def planes(f):
    """Luma and chroma samples, scaled to 8 bits, for any planar format."""
    deep = f.format.components[0].bits; out = []
    for p in f.planes[:3]:
        a = np.frombuffer(p, np.uint16 if deep > 8 else np.uint8).reshape(p.height, -1)[:, :p.width]
        out.append(a.astype(np.int32) if deep <= 8 else a.astype(np.float32) / (1 << deep - 8))
    return out

def runs(cfg, pics, count=3, longest=60):
    keys = [i for i, p in enumerate(pics) if cfg.key(p)]
    r = [pics[a:b + 1] for a, b in zip(keys, keys[1:]) if 2 <= b - a]
    r = [x for x in r if cfg.complete(x)]
    return sorted(r, key=len)[:count] if r and len(min(r, key=len)) <= longest * 5 else []

def jump(cfg, run, which):
    im = cfg.judge(run, keep=True).images
    if len(im) < 3: return 9.0
    a, b, z = (np.concatenate([planes(f)[p].ravel() for p in which]).astype(float) for f in (im[-1], im[-2], im[-3]))
    return (np.abs(a - b).mean() + 0.5 * np.abs(b - z).mean()) / (a.std() + 1)

def seams(cfg, run):
    """Where a new keyframe follows in a run of pictures that refer to each other: (log of jump in brightness, the same step
    against the usual one, parameter set ids since the keyframe before)."""
    from .infer import Slice
    im = cfg.judge(run, keep=True).images; out = []; ss = [Slice(p[0]) for p in run]
    if len(im) != len(run): return out
    y = [planes(f)[0].astype(np.float32) for f in im]; step = [float(np.abs(a - b).mean()) for a, b in zip(y, y[1:])]
    usual = np.median([d for d, s in zip(step, ss[1:]) if s.type != "I"] or [9]); last = 0
    for i, s in enumerate(ss):
        if s.type != "I" or not i: continue
        if i - last > 2: out.append((float(np.log((step[i - 1] + .5 * step[i - 2]) / (y[i].std() + 1) + 1e-9)), step[i - 1] / (usual + .01), {x.pps for x in ss[last:i]}))
        last = i
    return out

def jumps(cfg, run, which):
    """The same as jump, for each plane by itself."""
    im = cfg.judge(run, keep=True).images
    if len(im) < 3: return [9.0] * len(which)
    out = []
    for p in which:
        a, b, z = (planes(f)[p].astype(np.float32) for f in (im[-1], im[-2], im[-3]))
        out.append((np.abs(a - b).mean() + 0.5 * np.abs(b - z).mean()) / (a.std() + 1))
    return out

def rank(cfg, field, values, which, rs, prior):
    jobs = [(v, r) for v in values for r in rs]
    with ThreadPoolExecutor(6) as ex:
        s = list(ex.map(lambda j: jump(cfg.with_(**{field: j[0]}), j[1], which), jobs))
    tot = {v: np.median([np.log(x) for (w, _), x in zip(jobs, s) if w == v]) for v in values}   # one odd keyframe must not decide
    return sorted(((round(float(tot[v]) + prior(v), 3), v) for v in values))

def full_range(cfg, pics, whiter=False):
    """True / False when the brightness values prove it, None when they fit both ranges.
    whiter: this make goes beyond white in the narrow range too, so only the dark end proves anything."""
    keys = [p for p in pics if cfg.key(p)]
    im = cfg.judge(keys[::max(1, len(keys) // 6)][:8], keep=True).images
    if not im: return None
    h = sum(np.bincount(planes(f)[0].astype(np.int64).ravel(), minlength=256) for f in im)[:256]; h = h / h.sum()
    if whiter: h[235:] = 0
    if h[:14].sum() + h[239:].sum() > .01 or (h[:11] > 1e-5).sum() >= 8 or (h[241:] > 1e-5).sum() >= 8: return True
    # footage that reaches both ends of the narrow range and stops there
    return False if h[14:22].sum() > 1e-4 and h[229:239].sum() > 1e-4 else None

def settle(cfg, pics, nrefs=()):
    """Returns (config, {field: ranked [(score, value)]}). An empty dict means nothing could be compared."""
    rs, info = runs(cfg, pics), {}
    if cfg.fmt == "hevc" and not rs and cfg.apple(): return cfg.with_(scaling=1, strong_intra=0, chroma_cr=-12 if cfg.bit_depth > 8 else 0), info
    if not rs: return cfg, info
    if cfg.fmt == "hevc": return settle_hevc(cfg, rs)
    if not cfg.cabac:
        info["init_qp"] = rank(cfg, "init_qp", range(14, 41), (0,), rs, lambda q: 0 if q == 26 else 0.1)
        cfg = cfg.with_(init_qp=info["init_qp"][0][1])
    if len(nrefs) > 1:                                   # several reference counts decode without complaint
        r = rank(cfg, "nref0", nrefs, (0,), rs, lambda v: 0.05 * (v != cfg.nref0))
        cfg = cfg.with_(nref0=r[0][1])
        if .001 < r[1][0] - r[0][0] < .04: info["nref0"] = r
    r = rank(cfg, "scaling", (0, 1), (0,), rs, lambda v: 0.1 * v)
    cfg = cfg.with_(scaling=r[0][1])
    if r[0][1] or r[1][0] - r[0][0] < .2: info["scaling"] = r
    info["chroma_qp"] = rank(cfg, "chroma_qp", range(-6, 7), (1, 2), rs, lambda q: {0: 0, -2: 0.05}.get(q, 0.1))
    return cfg.with_(chroma_qp=info["chroma_qp"][0][1]), info

def settle_hevc(cfg, rs):
    """Settings that leave the symbols unchanged but alter the picture."""
    info = {}; phone = cfg.apple()
    if phone: cfg = cfg.with_(scaling=1, strong_intra=0)
    if cfg.depth_open:
        r = rank(cfg, "bit_depth", (8, 10), (0, 1, 2), rs, lambda v: 0.05 * (v != 8)); info["bit_depth"] = r; cfg = cfg.with_(bit_depth=r[0][1])
    for field, values, prior in (("scaling", (0, 1), .08), ("merge_level", (2, 3, 4, 5, 6), .2), ("deblock_off", (0, 1), .05), ("strong_intra", (0, 1), .001)):
        r = rank(cfg, field, values, (0,), rs, lambda v: prior * (v != getattr(cfg, field)))
        cfg = cfg.with_(**{field: r[0][1]})
        if r[0][1] or r[1][0] - r[0][0] < .2: info[field] = r
    hdr = phone and cfg.bit_depth > 8; seen = {}         # HDR phones shift the two colours differently
    def look(values):
        jobs = [(v, r) for v in values if v not in seen for r in rs]
        with ThreadPoolExecutor(6) as ex: s = list(ex.map(lambda j: jumps(cfg.with_(chroma_qp=j[0], chroma_cr=j[0]), j[1], (1, 2)), jobs))
        for v in {v for v, _ in jobs}: seen[v] = [float(np.median([np.log(x[n]) for (w, _), x in zip(jobs, s) if w == v])) for n in (0, 1)]
    def order(n):
        prior = lambda q: 0 if q == (-12 if hdr and n else 0) else .3 if phone else .1
        return sorted((round(s[n] + prior(v), 3), v) for v, s in seen.items())
    look((-12, -9, -6, -4, -2, -1, 0, 1, 2, 4, 6, 9, 12))
    look({v + d for n in (0, 1) for v in [order(n)[0][1]] for d in (-1, 1) if abs(v + d) <= 12})
    info["chroma_qp"], info["chroma_cr"] = order(0), order(1)
    return cfg.with_(chroma_qp=info["chroma_qp"][0][1], chroma_cr=info["chroma_cr"][0][1]), info

def contrast(cfg, pics):
    """A wrong QP base only scales the contrast, which no single picture can disprove. But few recordings clip,
    and most come close to it, so the value just below the onset of clipping is a fair first guess."""
    key = [p for p in pics if cfg.key(p)][:1]; best = None
    if not key: return None
    for q in range(10, 46):
        im = cfg.with_(init_qp=q).judge(key, keep=True).images
        if not im: continue
        y = planes(im[0])[0]; lo, hi = (3, 252) if cfg.full_range else (14, 240)
        if ((y <= lo - 6) | (y >= hi + 7)).mean() > .001 or np.percentile(y, .5) < lo or np.percentile(y, 99.5) > hi: return max(10, (best or q) - 1)
        best = q
    return best
