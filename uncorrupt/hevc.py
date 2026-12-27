"""HEVC without parameter sets. The native parser is the judge: a slice must end exactly on its stop bit."""
import os, re, time
from bisect import bisect_left
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from itertools import combinations, product
import numpy as np
from . import core
from .bits import Bits
from .h264 import SC, BitWriter, Verdict

IRAP = range(16, 24)
THREADS = int(os.environ.get("UNCORRUPT_THREADS", 0)) or max(1, (os.cpu_count() or 2) // 2)
def kind(u): return u[0] >> 1 & 63
class Rbsp(bytes):
    """Unit without its emulation prevention bytes; cuts says where they were."""
    cuts = ()
def rbsp(u):
    b = Rbsp(u.replace(b"\0\0\3", b"\0\0"))
    if len(b) < len(u): b.cuts = [m.start() + 2 for m in re.finditer(b"\0\0\3", u)]
    return b
def first_row_end(b, o):
    """Where the first separately coded row ends; the sizes in the header count the removed bytes too."""
    raw = o["start"]
    while raw - bisect_left(b.cuts, raw) < o["start"]: raw += 1
    raw += o["offsets"][0]
    return raw - bisect_left(b.cuts, raw)

LAYOUT = dict(extra=0, output=0, poc=8, nsets=0, rps_bits=0, lt=0, tmvp=0, sao=1, lists_mod=0, cabac_init=0, wp=0, wb=0, n0=1, n1=1,
              chroma_off=0, override=0, lf=1, wpp=0, addr=0, dependent=0)

def header(b, H, curr_=None, npred=None):
    """Read one slice header under layout H. None if it is not legal. b: rbsp.
    Lists kept in the lost sps leave two unknowns: curr_, how many pictures the named list holds, and
    npred, the length of the list this one is predicted from. Without npred such headers are "unsure"."""
    r = Bits(b[:1500]); r.p = 16; t = b[0] >> 1 & 63; o = {}
    o["first"] = r.u(1)
    if t in IRAP: r.u(1)
    o["pps"] = r.ue()
    if o["pps"] > 63: return None
    if not o["first"]:
        dep = H["dependent"] and r.u(1)
        o["addr"] = r.u(H["addr"])
        if dep: return None
    r.u(H["extra"]); st = o["type"] = r.ue()
    if st > 2 or t in IRAP and st != 2: return None
    if H["output"]: r.u(1)
    curr = 0; tm = 0
    if t not in (19, 20):
        o["poc"] = r.u(H["poc"])
        o["rps_at"] = r.p
        if r.u(1):
            if not H["nsets"]: return None
            o["set"] = r.u(H["rps_bits"]); curr = curr_ or H.get("curr_of", {}).get(o["set"], 2)
            if o["set"] >= H["nsets"]: return None
        elif H["nsets"] and r.u(1):
            if r.ue() >= H["nsets"]: return None
            r.u(1)
            if r.ue() > 64: return None
            if npred is None: return dict(unsure=1, poc=o["poc"], type=st, first=o["first"], pps=o["pps"])
            o["predicted"] = npred
            for _ in range(npred + 1):
                if r.u(1): curr += 1
                else: r.u(1)
        else:
            neg, pos = r.ue(), r.ue()
            if neg + pos > 16: return None
            o["refs"] = []
            for n, sign in ((neg, -1), (pos, 1)):
                d = 0
                for _ in range(n):
                    d += r.ue() + 1; use = r.u(1); curr += use; o["refs"].append((sign * d, use))
                if d > 64: return None
        o["rps_end"] = r.p; o["curr"] = curr
        if H["lt"]:
            if k := H.get("lt_sps", 0):                  # long-term pictures listed in the sps, only known from a reference file
                if (m := r.ue()) > k: return None
            else: m = 0
            n = r.ue()
            if n + m > 8: return None
            for i in range(m):
                r.u((k - 1).bit_length()); curr += 1
                if r.u(1): r.ue()
            for _ in range(n):
                r.u(H["poc"]); curr += r.u(1)
                if r.u(1): r.ue()
        if H["tmvp"]: tm = r.u(1)
    o["sao"] = (r.u(1), r.u(1)) if H["sao"] else (0, 0)
    o["n0"], o["n1"] = H["n0"], H["n1"]
    o["cabac_init"] = o["mvd0"] = 0; o["merge"] = 5
    if st != 2:
        if not curr: return None
        if o.setdefault("over", r.u(1)):
            o["n0"] = r.ue() + 1
            if st == 0: o["n1"] = r.ue() + 1
            if max(o["n0"], o["n1"]) > 16: return None
        if H["lists_mod"] and curr > 1:
            k = (curr - 1).bit_length()
            for n in (o["n0"], o["n1"])[:2 - st]:
                if r.u(1): r.u(k * n)
        if st == 0: o["mvd0"] = r.u(1)
        if H["cabac_init"]: o["cabac_init"] = r.u(1)
        if tm:
            l0 = r.u(1) if st == 0 else 1
            n = o["n0"] if l0 else o["n1"]
            if n > 1 and r.ue() >= n: return None
        if st == 1 and H["wp"] or st == 0 and H["wb"]:
            if r.ue() > 7 or abs(r.se()) > 7: return None
            for n in (o["n0"], o["n1"])[:2 - st]:
                l = [r.u(1) for _ in range(n)]; c = [r.u(1) for _ in range(n)]
                for i in range(n):
                    for _ in range(2 * l[i] + 4 * c[i]):
                        if abs(r.se()) > 1024: return None
        m = r.ue()
        if m > 4: return None
        o["merge"] = 5 - m
    o["delta"] = r.se()
    if abs(o["delta"]) > 51: return None
    if H["chroma_off"] and (abs(r.se()) > 12 or abs(r.se()) > 12): return None
    if H["override"] and r.u(1) and not r.u(1) and (abs(r.se()) > 6 or abs(r.se()) > 6): return None
    if H["lf"]: r.u(1)
    o["entries"] = 0
    if H["wpp"]:
        n = o["entries"] = r.ue()
        if n > 600: return None
        if n:
            k = r.ue() + 1
            if k > 32: return None
            o["offsets"] = [r.u(k) + 1 for _ in range(n)]
            if sum(o["offsets"]) >= len(b): return None
    o["end"] = r.p
    if r.u(1) != 1 or r.u(-r.p % 8) or r.over or r.p // 8 >= len(b): return None
    o["start"] = r.p // 8
    return o

COMMON = [(1920, 1080), (1280, 720), (3840, 2160), (2704, 1520), (2688, 1512), (2560, 1440), (4096, 2160), (2720, 1530), (4000, 3000), (2704, 2028), (5312, 2988), (5120, 2880),
          (1920, 1440), (2592, 1944), (1440, 1080), (854, 480), (848, 480), (960, 540), (640, 360), (640, 480), (1024, 576), (720, 480), (720, 576), (800, 600), (960, 720), (7680, 4320), (3072, 1728), (2304, 1296), (1600, 900), (1366, 768), (480, 270), (320, 240)]
SHAPES = [(6, 3, 5), (5, 4, 5), (5, 3, 5), (4, 3, 4), (6, 3, 4), (6, 4, 5), (5, 3, 4), (5, 4, 4), (4, 3, 3)]      # block, smallest block, largest transform (log2)

def structures():
    for d in product(SHAPES, ((1, 0), (1, 1), (1, 2), (0, 0), (1, 3)), (0, 1, 2, 3), (1, 0), (0, 1)):
        (c, m, x), (q, qd), di, sh, ts = d
        if qd > c - m: continue
        yield dict(log2_ctb=c, log2_min_cb=m, log2_max_tb=x, log2_min_tb=2, cu_qp_delta=q, qp_delta_depth=qd, depth_intra=di, sign_hiding=sh, transform_skip=ts)

def try_all(b, rows, chunk=60000):
    """How far each hypothesis gets: (share of the slice's bits, exact, blocks)."""
    o = np.concatenate([core.parse(b, rows[i:i + chunk], THREADS) for i in range(0, len(rows), chunk)])
    start = rows[:, core.INDEX["start"]] * 8
    return (o[:, 2] - start) / np.maximum(1, o[:, 3] - start), (o[:, 1] == core.END) & (o[:, 2] == o[:, 3]), o[:, 0]

def grid(base, **axes):
    """Array of every combination; each axis is a list of dicts or of values for one field."""
    cols = {core.INDEX[k]: v for k, v in (core.DEFAULT | base).items()}
    lists = [[(core.INDEX[k], v),] if not isinstance(v, dict) else [(core.INDEX[a], c) for a, c in v.items()] for k, vs in axes.items() for v in vs]
    sizes = [len(vs) for vs in axes.values()]; n = int(np.prod(sizes)); out = np.zeros((n, len(core.FIELDS)), np.int32)
    for c, v in cols.items(): out[:, c] = v
    idx = np.unravel_index(np.arange(n), sizes); off = 0
    for a, s in enumerate(sizes):
        opts = lists[off:off + s]; off += s
        keys = sorted({c for o in opts for c, _ in o})
        for c in keys: out[:, c] = np.array([dict(o).get(c, 0) for o in opts], np.int32)[idx[a]]
    return out

def pictures(units):
    pics = []
    for u in units:
        if kind(u) >= 32: continue
        if u[2] & 0x80: pics.append([])
        if pics: pics[-1].append(rbsp(u))         # what precedes the first whole picture is of no use here
    return pics

def layouts(pics, limit=40, note=print):
    """Damaged or foreign units at the start can spoil everything, so begin again further on if need be."""
    for skip in (0, 2, 7, 20):
        if skip and len(pics) < skip + 3: break
        got = _layouts(pics[skip:], limit, note)
        if got: return skip, got
    return 0, []

def _layouts(pics, limit, note):
    """The usual layouts first; where none fits well, also defaults and lists that depend on the lost headers."""
    got = _legal(pics, limit)
    ps = got[0][3] if got else pics[:limit]
    if not got or got[0][0] < 1.5 * len(ps): got = sorted(got + _legal(pics, limit, True), key=lambda x: -x[0])
    if got: note(f"{len(got)} header layouts legal over {len(ps)} pictures, best scores {[round(x[0]) for x in got[:4]]}")
    return got[:120]

def _legal(pics, limit, more=False):
    """Header layouts that are legal and whose reference lists point at pictures that exist."""
    ps = [p[0] for p in pics[:limit]]
    first = next((i for i, b in enumerate(ps) if kind(b) in (19, 20)), 0); ps = ps[first:]
    common = dict(sao=(1, 0), chroma_off=(0, 1), override=(0, 1), lf=(1, 0), wpp=(0, 1), output=(0, 1))
    inter = dict(poc=(8, 7, 4, 5, 6, *range(9, 17)), tmvp=(1, 0), lt=(0, 1), sets=((0, 0), (1, 0), (2, 1), (4, 2), (8, 3), (16, 4), (32, 5), (64, 6)),
                 lists_mod=(0, 1), cabac_init=(0, 1), wp=(0, 1), wb=(0, 1))
    if more: inter |= dict(n0=(1, 2, 3), wb=(0,), lt=(0,)); common["output"] = (0,)
    def forks(H, b):
        """How many pictures a named list holds matters when lists can be reordered: assume each until refuted."""
        if not (more and H["lists_mod"] and H["nsets"]): return [H]
        o = header(b, H, 2) or header(b, H, 1); known = H.get("curr_of", {})
        if not o or "set" not in o or o["set"] in known: return [H]
        return [H | dict(curr_of=known | {o["set"]: c}) for c in (1, 2)]
    def step_all(alive, idx):
        for step, i in enumerate(idx):
            nxt = []
            for bad, H, os in ((bad, H2, os) for bad, H, os in alive for H2 in forks(H, ps[i])):
                o = header(ps[i], H)
                if o is None: bad += 1
                if bad <= (step + 4) // 8: nxt.append((bad, H, os + [(i, o)]))
            alive = nxt
            if step in (3, 8, 16):                       # layouts that read every header so far alike are one hypothesis
                # parallel rows always come with a table of row positions
                alive = [x for x in alive if not x[1]["wpp"] or any(o and o.get("entries") for _, o in x[2])]
                seen = {}
                for x in alive:
                    k = tuple((j, None if o is None else ("unsure", o["poc"]) if "unsure" in o else (o["start"], o["delta"], o["sao"], o["type"], o.get("poc"), o.get("set"), o["n0"], o["n1"], o["merge"], o["mvd0"], o["cabac_init"])) for j, o in x[2])
                    seen.setdefault((k, x[1]["lists_mod"], x[1]["nsets"], x[1]["n0"]) if step < 16 else k, x)
                alive = list(seen.values())
        return alive
    # keyframes that carry no reference lists settle the shared switches cheaply
    plain = [i for i, b in enumerate(ps) if kind(b) in (19, 20)]; rest = [i for i in range(len(ps)) if i not in plain]
    alive = step_all([(0, LAYOUT | dict(zip(common, vs)), []) for vs in product(*common.values())], plain[:6])
    def widen(alive, axes):
        both = [(bad, H | dict(zip(axes, vs)), os) for bad, H, os in alive for vs in product(*axes.values())]
        for _, H, _ in both:
            if "sets" in H: H["nsets"], H["rps_bits"] = H.pop("sets")
        return both
    if rest:
        late = {k: inter.pop(k) for k in ("lists_mod", "cabac_init", "wp", "wb")}      # mean nothing in keyframes
        if not plain: alive = [x for x in alive if not x[1]["output"] and not x[1]["chroma_off"]]
        opens = [i for i in rest if kind(ps[i]) in IRAP][:3]
        if opens: alive = widen(step_all(widen(alive, inter), opens), late)
        else: alive = widen(alive, inter | late)
        alive = step_all(alive, [i for i in rest if i not in opens])
    if not alive: return []
    alive = [(bad, 0, H, os) for bad, H, os in alive]
    out = []
    for bad, _, H, os in alive:
        os = dict(os); known, score = [], -12.0 * bad; m = 1 << H["poc"]; use = []
        for i in range(len(ps)):
            o = os.get(i)
            if o is None: continue
            if kind(ps[i]) in (19, 20): known = [0]; continue
            if "unsure" in o or "set" in o: score += 2 if "set" in o else -1
            for d, u in o.get("refs", ()): score += 4 if (o["poc"] + d) % m in known else -8
            score += -8 if o["poc"] in known else 1
            known.append(o["poc"]); use += [o] if "unsure" not in o else []
        # real encoders keep switches still from slice to slice
        for f in ("mvd0", "cabac_init", "merge", "sao"): score += sum(a[f] == b[f] for a, b in zip(use, use[1:])) * .5
        score -= sum(abs(a["delta"] - b["delta"]) for a, b in zip(use, use[1:])) * .05
        out.append((score, H, os))
    out.sort(key=lambda x: -x[0])
    return [(s, H, {i: o if o and "unsure" not in o else None for i, o in os.items()}, ps) for s, H, os in out[:120]]

def slice_rows(o, wpp):
    return dict(start=o["start"], slice_type=o["type"], sao_luma=o["sao"][0], sao_chroma=o["sao"][1], wpp=wpp, nref0=o["n0"], nref1=o["n1"],
                max_merge=o["merge"], mvd_l1_zero=o["mvd0"], cabac_init_flag=o["cabac_init"])

SIZES = [((w + k - 1) & -k, (h + k - 1) & -k) for k in (8, 16, 32) for x, y in COMMON for w, h in ((x, y), (y, x))]
SIZES = [dict(width=w, height=h) for w, h in dict.fromkeys(SIZES)]
WIDTHS = [dict(width=w, height=8640) for w in range(128, 4097, 8)]

DEFAULTS = [(1, 1), (2, 2), (2, 1), (3, 1), (3, 3), (4, 1), (4, 4), (3, 2), (4, 2)]

def total(f):
    c = f["log2_ctb"]
    return ((f["width"] + (1 << c) - 1) >> c) * ((f["height"] + (1 << c) - 1) >> c)

def later(f, u, H):
    """Header of a slice that does not start a picture, now that the address width is known."""
    return header(u, H | dict(addr=max(0, total(f) - 1).bit_length(), dependent=f.get("dependent", H["dependent"])))

def whole(f, blocks, pic, H):
    """The first slice covers the picture, or stops exactly where the next one says it starts."""
    if len(pic) == 1: return blocks == total(f)
    if blocks >= total(f): return False
    o = later(f, pic[1], H)
    return o is not None and o["addr"] == blocks

def chain(f, pic, H, os, init):
    """All slices of a picture end exactly and follow each other to the last block."""
    at = 0
    for n, u in enumerate(pic):
        o = os if n == 0 else later(f, u, H)
        if o is None or o.get("addr", 0) != at: return False
        r = core.params([f | slice_rows(o, H["wpp"]) | dict(qp=init + o["delta"], first_ctu=at)])
        _, ex, bl = try_all(u, r)
        if not ex[0]: return False
        at += int(bl[0])
    return at == total(f)

def heights(f, pic, H, o, init):
    """Heights for which the slices of a picture follow each other exactly up to its last block."""
    out = []; step = 1 << f["log2_min_cb"]; c = f["log2_ctb"]; cw = (f["width"] + (1 << c) - 1) >> c
    groups = {}
    for h in range(step, 8641, step): groups.setdefault((total(f | dict(height=h)) - 1).bit_length(), []).append(h)
    for bits, hs in groups.items():
        at = 0
        for n, u in enumerate(pic):
            q = o if n == 0 else header(u, H | dict(addr=bits, dependent=f.get("dependent", H["dependent"])))
            if q is None or q.get("addr", 0) != at: break
            g = f | slice_rows(q, H["wpp"]) | dict(qp=init + q["delta"], first_ctu=at)
            if n < len(pic) - 1:
                _, ex, bl = try_all(u, core.params([g | dict(height=8640)]))
                if not ex[0]: break
                at += int(bl[0])
            else:
                ts = [g | dict(height=h) for h in hs if total(f | dict(height=h)) > at]
                if not ts: break
                _, ex, bl = try_all(u, core.params(ts))
                out += [t["height"] for t, e, m in zip(ts, ex, bl) if e and at + m == total(t)]
    return out

def both(f, pic):
    """Whether slices may depend on earlier ones only shows in pictures made of several."""
    return [f | dict(dependent=d) for d in (0, 1)] if len(pic) > 1 else [f]

def attempt(pic, H, o, base, qps, structs, sizes):
    """Settings under which the picture's first slice ends on its last bit, at a plausible block."""
    if not qps: return []
    b = pic[0]; rows = grid(base, qp=qps, s=structs, size=sizes)
    share, exact, blocks = try_all(b, rows); out = []
    if sizes is not WIDTHS:
        for i in np.flatnonzero(exact):
            f = dict(zip(core.FIELDS, map(int, rows[i])))
            out += [g for g in both(f, pic) if whole(g, blocks[i], pic, H)]
    else:
        # unknown height: the right width gets furthest before running off the bottom edge
        for i in np.argsort(-share)[:300]:
            f = dict(zip(core.FIELDS, map(int, rows[i]))); c = f["log2_ctb"]
            n = int(blocks[i]) // ((f["width"] + (1 << c) - 1) >> c)
            hs = [f | dict(height=h) for h in range(max(1, n - 1) << c, (n + 2 << c) + 1, 1 << f["log2_min_cb"])]
            _, ex, bl = try_all(b, core.params(hs))
            out += [y for x, e, m in zip(hs, ex, bl) if e for y in both(x, pic) if whole(y, m, pic, H)]
    if len(pic) > 1: out = [f for f in out if chain(f, pic, H, o, f["qp"] - o["delta"])]
    return out

KINDS = [[{}], [dict(bit_depth=10), dict(transquant_bypass=1)],
         [dict(chroma_format=2, bit_depth=10), dict(chroma_format=3), dict(chroma_format=2), dict(chroma_format=3, bit_depth=10), dict(chroma_format=0)]]

def every_structure():
    """All block structures the standard allows (without raw pcm blocks)."""
    for c, m, x, n in product((6, 5, 4), (3, 4, 5, 6), (5, 4, 3), (2, 3, 4)):
        if m > c or x > c or n >= m or n > x: continue
        for q, d, sh, ts in product((-1, 0, 1, 2, 3), (0, 1, 2, 3, 4), (1, 0), (0, 1)):
            if q <= c - m and d <= c - n:
                yield dict(log2_ctb=c, log2_min_cb=m, log2_max_tb=x, log2_min_tb=n, cu_qp_delta=int(q >= 0), qp_delta_depth=max(q, 0), depth_intra=d, sign_hiding=sh, transform_skip=ts)

def by_signal(pic, H, o, structs, kinds, reach=512, note=print, widths="known", leads=None, memo=None):
    """Wrong settings read noise, and noise looks perfectly random to the decoder's own model. So the first
    few blocks already show which block structure and QP are right, whatever the picture size is."""
    b = pic[0]
    base = slice_rows(o, H["wpp"]) | dict(width=8192, height=8640)
    memo = {} if memo is None else memo; mk = (b[:64], len(b), str(base), len(structs), str(kinds), reach)
    if mk not in memo: memo[mk] = _strongest(b, base, structs, kinds, reach)
    rows, sig, tried = memo[mk]; top = np.arange(len(rows))
    if not len(top): return []
    if leads is not None and sig[0] > 60:                # good even if damage further on spoils this picture
        leads += [dict(zip(core.FIELDS, map(int, r))) | dict(strength=float(sig[0])) for r in rows[:4]]
    # a wrong width loses the thread at the start of the second row
    known = np.array(sorted({d["width"] for d in SIZES})); every = np.arange(128, 8193, 8); found = []
    for part, ws in dict(known=((top[:3], known),), more=((top[3:], known),), every=((top[:3], every),), deep=((top[3:10], every), (top[10:], every)))[widths]:
        if found or not len(part): break
        big = np.repeat(rows[part], len(ws), 0); big[:, core.INDEX["width"]] = np.tile(ws, len(part))
        ctb = big[:, core.INDEX["log2_ctb"]]; big[:, core.INDEX["max_ctus"]] = ((big[:, core.INDEX["width"]] - 1 >> ctb) + 1) * 2 + 2
        out = core.parse(b, big, THREADS)
        # the signal must keep growing in the second row, so judge it per root of the symbols read
        good = ~np.isin(out[:, 1], (core.ILLEGAL, core.OVERRUN)); power = out[:, 6] / np.sqrt(np.maximum(1, out[:, 4]))
        strong = np.unique(np.concatenate([np.argsort(-np.where(good, x, -1e9), kind="stable")[:40] for x in (out[:, 6], power)]))
        full = big[strong].copy(); full[:, core.INDEX["max_ctus"]] = 0
        out = core.parse(b, full, THREADS); blocks = out[:, 0]      # noise can last to the end too, but stays weak
        for i in np.argsort(-out[:, 6], kind="stable")[:12]:
            f = dict(zip(core.FIELDS, map(int, full[i]))); c = f["log2_ctb"]; cw = (f["width"] + (1 << c) - 1) >> c
            if len(pic) > 1: found += [g | dict(height=h) for g in both(f, pic) for h in heights(g, pic, H, o, f["qp"] - o["delta"])]; continue
            n = int(blocks[i]) // cw; hs = range(max(1, n - 1) << c, (n + 2 << c) + 1, 1 << f["log2_min_cb"])
            ts = [f | dict(height=h) for h in hs]
            _, ex, bl = try_all(b, core.params(ts))
            for t, e, m in zip(ts, ex, bl):
                if e and whole(t, m, pic, H): found.append(t)
    if found: note(f"noise test: strongest settings stand at {sig[0]:.0f}, {len(found)} read the whole picture")
    return found

def by_rows(pic, H, o, structs, kinds, note=print, leads=None):
    """Rows coded separately come with their sizes: the first one must end on a known byte, and there are as many as sizes."""
    b = pic[0]
    if len(pic) > 1 or not o.get("offsets") or len(o["offsets"]) < 4: return []
    n = len(o["offsets"]) + 1; I = core.INDEX
    rows = np.concatenate([grid(slice_rows(o, 1) | dict(width=8192, height=8640, row_end=first_row_end(b, o)) | k, qp=range(52), s=structs) for k in kinds])
    out = core.parse(b, rows, THREADS); hit = (out[:, 1] == core.END) & (out[:, 0] > 3)
    fit = rows[hit].copy(); fit[:, I["width"]] = out[hit, 0] << fit[:, I["log2_ctb"]]
    # a last block that hangs over the edge is split differently, so there the width has to be known beforehand
    top = rows[np.argsort(-np.where(out[:, 1] == core.ILLEGAL, -1e9, out[:, 6]), kind="stable")[:600]]
    ws = np.array(sorted({d["width"] for d in SIZES if d["width"] & 63}))
    some = np.repeat(top, len(ws), 0); some[:, I["width"]] = np.tile(ws, len(top)); some = some[some[:, I["width"]] & (1 << some[:, I["log2_ctb"]]) - 1 > 0]
    if len(some):
        out = core.parse(b, some, THREADS); c = some[:, I["log2_ctb"]]
        fit = np.concatenate([fit, some[(out[:, 1] == core.END) & (out[:, 0] == (some[:, I["width"]] - 1 >> c) + 1)]])
    if not len(fit): return []
    c = fit[:, I["log2_ctb"]]; cols = (fit[:, I["width"]] - 1 >> c) + 1; fit[:, I["row_end"]] = 0; fit[:, I["max_ctus"]] = cols * min(n - 1, 5) + 1
    out = core.parse(b, fit, THREADS); fit = fit[out[:, 1] == core.LIMIT]; found = []
    if not len(fit): return []
    fit[:, I["max_ctus"]] = 0
    for x in fit[:200]:
        f = dict(zip(core.FIELDS, map(int, x))); c = f["log2_ctb"]
        ts = [f | dict(height=h) for h in range(((n - 1) << c) + (1 << f["log2_min_cb"]), (n << c) + 1, 1 << f["log2_min_cb"])]
        _, ex, bl = try_all(b, core.params(ts)); found += [t for t, e, m in zip(ts, ex, bl) if e and whole(t, m, pic, H)]
    note(f"rows of known size: {len(fit)} settings meet the first row ends, {len(found)} read the whole picture")
    if leads is not None and not found: leads += [dict(zip(core.FIELDS, map(int, x))) | dict(strength=1e4) for x in fit[:4]]
    return found

def _strongest(b, base, structs, kinds, reach):
    rows = np.concatenate([grid(base | k, qp=range(52), s=structs) for k in kinds])
    rows[:, core.INDEX["max_ctus"]] = np.maximum(1, reach >> rows[:, core.INDEX["log2_ctb"]])
    if len(rows) > 8000:                                 # a look at a quarter of the area rules most of them out
        some = rows.copy(); some[:, core.INDEX["max_ctus"]] = np.maximum(1, rows[:, core.INDEX["max_ctus"]] // 4)
        out = core.parse(b, some, THREADS)
        rows = rows[np.argsort(-np.where(out[:, 1] == core.LIMIT, out[:, 6], -1e9), kind="stable")[:len(rows) // 6]]
    out = core.parse(b, rows, THREADS)
    sig = np.where(np.isin(out[:, 1], (core.LIMIT,)), out[:, 6] / 16, -1e9)
    top = np.argsort(-sig, kind="stable")[:24]; top = top[sig[top] > max(12, sig[top[0]] / 3)]
    return rows[top], sig[top], len(rows)

def clock():
    """Seconds of work done, not seconds passed: a busy or slow computer must not make the search give up earlier."""
    return time.process_time() / (.7 * THREADS)

def follow(leads, o, lays, pics, until, sizes_=("known", "every")):
    """Settings seen at the start of a damaged picture, tried on other pictures."""
    keep = ("log2_ctb", "log2_min_cb", "log2_max_tb", "log2_min_tb", "cu_qp_delta", "qp_delta_depth", "depth_intra", "sign_hiding", "transform_skip", "chroma_format", "bit_depth", "transquant_bypass")
    ss = list({str(d): d for d in ({k: f[k] for k in keep} | dict(amp=a, depth_inter=d) for f in leads for a in (1, 0) for d in (0, 1, 2, 3))}.values())
    inits = sorted({f["qp"] - o["delta"] for f in leads})
    for _, H, os, ps in lays[:3]:
        few = sorted((i for i, q in os.items() if q and q["type"] != 2 and (q["over"] or q["type"] == 1)), key=lambda i: len(ps[i]))
        for i in few[len(few) // 8:][:3]:
            q = os[i]
            for sizes in [dict(known=SIZES, every=WIDTHS)[x] for x in sizes_]:
                if clock() > until: return []
                qps = [x + q["delta"] for x in inits if 0 <= x + q["delta"] <= 51]
                hits = attempt(pics[i], H, q, slice_rows(q, H["wpp"]), qps, ss if sizes is SIZES else ss[:8], sizes)
                if good := confirm(hits[:3000], H, os, ps, lambda f: f["qp"] - q["delta"]): return good
    return []

def solve(units, note=print, budget=45):
    """Settings from the picture that says most, confirmed on many others; then the slow way."""
    t0 = clock(); pics = pictures(units); skip, lays = layouts(pics, note=note); pics = pics[skip:]
    if not lays: return []
    lays = [l for l in lays if l[0] > lays[0][0] - 60]
    first = next((i for i, p in enumerate(pics[:40]) if kind(p[0]) in (19, 20)), 0)
    if not any(o and o["type"] == 2 for _, _, os, _ in lays for o in os.values()):      # no keyframe: small slices say more
        if good := solve_small(units, note, 12): return good
    normal = list(structures()); wide = list(every_structure()); done = set()
    memo, open_leads, through = {}, [], False              # through: some keyframe was read to its end, so it is not damaged
    early = [(normal, KINDS[0], 512, 1, "known"), (normal, KINDS[0], 2048, 1, "known"), (normal, KINDS[1], 512, 1, "known"), (normal, KINDS[2], 512, 1, "known"), (normal, KINDS[1], 2048, 1, "known")]
    quick = early + [(normal, KINDS[0], 2048, 2, "every")] + [(normal, k, 512, 1, "more") for k in KINDS] + [(normal, KINDS[0], 512, 2, "every")] + [(normal, k, 512, 1, "every") for k in KINDS[1:]]
    deep = [(normal, KINDS[0], 256, 2, "every"), (normal, KINDS[0], 512, 1, "deep"), (wide, KINDS[0] + KINDS[1][:1], 512, 1, "every"), (normal, KINDS[1], 512, 1, "deep")]
    for n, (structs, kinds, reach, depth, more_tries) in enumerate(quick + deep):
        if n == 2 and not through and (good := solve_small(units, lambda m: note(m) if m.startswith("solved") else None, 5)): return good
        if n == len(early) or n == 2 and not through:                         # keyframes look damaged: a short turn for whatever does without whole ones
            until = t0 + budget if n > 2 else clock() + 8
            for _, i, o, leads in sorted(open_leads, key=lambda x: -x[0])[:5]:
                if good := follow(leads, o, lays, pics[first:], until, ("known",)): note(f"solved from the undamaged start of picture {i} after {clock() - t0:.1f}s"); return good
        for score, H, os, ps in lays:
            keys = sorted((i for i, o in os.items() if o and o["type"] == 2), key=lambda i: len(ps[i]), reverse=True)[:depth]
            inter = sorted((i for i, o in os.items() if o and o["type"] != 2 and (o["over"] or o["type"] == 1)), key=lambda i: len(ps[i]), reverse=True)[:depth]
            for i in keys + (inter if not keys else []):
                if clock() - t0 > budget: break
                o = os[i]; k = (i, o["start"], o["delta"], o["sao"], H["wpp"], id(structs), str(kinds), reach, more_tries, o["n0"], o["n1"])
                if k in done: continue
                done.add(k)
                ss = structs if o["type"] == 2 else [s | dict(amp=a, depth_inter=s["depth_intra"]) for s in structs for a in (1, 0)]
                leads = []; hits = by_rows(pics[first + i], H, o, ss, kinds, note, leads) if H["wpp"] and n < len(early) and reach == 512 else []
                hits = hits or by_signal(pics[first + i], H, o, ss, kinds, reach, note, more_tries, leads, memo)
                if not hits:
                    # noise stays below about 90, so this start is certainly right even if the rest is damaged
                    if leads and leads[0]["strength"] > 200 and n < len(early) and (good := follow(leads, o, lays, pics[first:], t0 + budget)): note(f"solved from the undamaged start of picture {i} after {clock() - t0:.1f}s"); return good
                    if leads and n < len(early): open_leads.append((leads[0]["strength"], i, o, leads))
                    if leads and more_tries == "every" and (good := follow(leads, o, lays, pics[first:], t0 + budget, ("every",))): note(f"solved from the undamaged start of picture {i} after {clock() - t0:.1f}s"); return good
                    continue
                through = True
                # the same bits often read equally well with another bit depth, which only shows in other pictures
                twin = [f | dict(bit_depth=18 - f["bit_depth"]) for f in hits[:20] if f["bit_depth"] in (8, 10)]
                hits = hits + [f for f, e in zip(twin, try_all(pics[first + i][0], core.params(twin))[1]) if e and f not in hits] if twin else hits
                for _, H2, os2, ps2 in [l for l in lays if l[2].get(i) and slice_rows(l[2][i], l[1]["wpp"]) == slice_rows(o, H["wpp"]) and l[2][i]["delta"] == o["delta"]]:
                    more = [f | dict(amp=a, depth_inter=d) for f in hits for a in (1, 0) for d in (0, 1, 2, 3, 4)] if o["type"] == 2 else hits
                    good = confirm(more[:3000], H2, os2, ps2, lambda f: f["qp"] - o["delta"])
                    if good: note(f"solved on picture {i} after {clock() - t0:.1f}s"); return good
    return solve_small(units, note, budget / 2)

def solve_small(units, note=print, budget=30):
    """Blind solution from the smallest useful inter slices, confirmed on others and on keyframes."""
    t0 = clock(); pics = pictures(units)
    skip, lays = layouts(pics, note=note); pics = pics[skip:]
    note(f"layouts took {clock() - t0:.1f}s")
    if not lays: return []
    first = next((i for i, p in enumerate(pics[:40]) if kind(p[0]) in (19, 20)), 0)
    lays = [l for l in lays if l[0] > lays[0][0] - 60][:8]
    full = [s | dict(amp=a, depth_inter=d) for s in structures() for a in (1, 0) for d in (0, 1, 2, 3)]
    same = [s for s in full if s["depth_inter"] == s["depth_intra"]]
    usual = [s for s in same if (s["log2_ctb"], s["log2_min_cb"], s["log2_max_tb"]) in SHAPES[:3] and not (s["depth_intra"] == 0 and s["amp"])]
    # likely settings for every layout first, then any width, then unusual QP bases
    near = [[x, -x] for x in range(1, 27)]
    kinds = [dict(bit_depth=10), dict(transquant_bypass=1), dict(chroma_format=2, bit_depth=10), dict(chroma_format=3), dict(chroma_format=2), dict(chroma_format=3, bit_depth=10), dict(chroma_format=0)]
    plan = [(0, [0], same, SIZES, l, {}) for l in lays[:3]] + [(0, [0], usual, SIZES, l, v) for v in kinds[:2] for l in lays[:2]] + [(k, [0], same, SIZES, l, {}) for k in range(2) for l in lays]
    plan += [(0, [0], usual, WIDTHS, l, {}) for l in lays[:2]] + [(0, [0], usual, SIZES, l, v) for v in kinds[2:] for l in lays[:2]]
    plan[2 * len(lays) + 7:2 * len(lays) + 7] = [(0, i, usual, SIZES, l, {}) for i in near[:9] for l in lays[:3]]
    plan += [(0, i, same, SIZES, l, {}) for i in near for l in lays] + [(k, [0], full, SIZES, l, {}) for k in range(2) for l in lays[:2]]
    done = set()
    for pick, inits, structs, sizes, (score, H, os, ps), extra in plan:
        if clock() - t0 > budget: note("gave up: time budget used"); break
        inter = [i for i, o in os.items() if o and o["type"] != 2] or [i for i, o in os.items() if o]
        inter.sort(key=lambda i: (len(ps[i]) < 200, not os[i].get("over") and os[i]["type"] == 0, len(ps[i])))
        if len(inter) <= pick: continue
        test = inter[pick]; o = os[test]
        for nd in ([(o["n0"], o["n1"])] if o.get("over") else DEFAULTS[:4]):
            base = slice_rows(o, H["wpp"]) | dict(nref0=nd[0], nref1=nd[1]) | extra
            k = (test, o["delta"], *base.values(), *inits, id(structs), id(sizes))
            if k in done: continue
            done.add(k)
            hits = attempt(pics[first + test], H, o, base, [26 + i + o["delta"] for i in inits if 0 <= 26 + i + o["delta"] <= 51], structs, sizes)
            good = confirm(hits[:3000], H, os, ps, lambda f: f["qp"] - o["delta"])
            if good: note(f"solved on slice {test} after {clock() - t0:.1f}s, {len(hits)} candidates"); return good
    return []

def confirm(hits, H, os, ps, f_init):
    """Keep hypotheses that also end exactly on every other readable slice."""
    if not hits: return []
    use = sorted((i for i, o in os.items() if o and o["type"] != 2), key=lambda i: len(ps[i]))[:24]
    if not use: use = sorted((i for i, o in os.items() if o), key=lambda i: len(ps[i]))[:24]
    keys = sorted((i for i, o in os.items() if o and o["type"] == 2), key=lambda i: len(ps[i]))[:3]
    alive = [(0, f, f_init(f)) for f in hits]
    def score(i, fs, variants=({},)):
        """Exactness of slice i for every (fields, init) under any of the variants."""
        o = os[i]; rows = [f | slice_rows(o, H["wpp"]) | dict(qp=q + o["delta"]) | v for f, q in fs for v in variants]
        return try_all(ps[i], core.params(rows))[1].reshape(len(fs), len(variants))
    for i in use[:6]:
        o = os[i]; v = [{}] if o.get("over") else [dict(nref0=a, nref1=b) for a, b in DEFAULTS]
        ex = score(i, [(f, q) for _, f, q in alive], v).any(1)
        alive = [(n + int(e), f, q) for (n, f, q), e in zip(alive, ex)]
        top = max(n for n, _, _ in alive); alive = [x for x in alive if x[0] >= top - 1]
    if len(use) > 2 and alive[0][0] < 2: return []
    out = []
    fs = [(f | dict(depth_intra=d), q) for _, f, q in alive[:400] for d in dict.fromkeys((f["depth_inter"], 0, 1, 2, 3))]
    ks = sum(score(i, fs)[:, 0].astype(int) for i in keys) if keys else np.zeros(len(fs), int)
    fs = [(x, int(k)) for x, k in zip(fs, ks) if k == ks.max()]
    fits = [score(i, [x for x, _ in fs], [{}] if os[i].get("over") else [dict(nref0=a, nref1=b) for a, b in DEFAULTS]) for i in use]
    for j, nd in enumerate(DEFAULTS):
        n = sum(e[:, j if e.shape[1] > 1 else 0].astype(int) for e in fits)
        out += [(int(m) + 3 * k, f | dict(init_qp=q, n0=nd[0], n1=nd[1]), dict(inter=f"{m}/{len(use)}", keys=f"{k}/{len(keys)}")) for ((f, q), k), m in zip(fs, n)]
    top = max(x[0] for x in out)
    return [(f, H, e) for s, f, e in out if s == top] if top >= 2 else []

class Config:
    """A complete set of assumptions, able to write the parameter sets a decoder needs."""
    fmt = "hevc"; max_refs = 15
    def __init__(c, f, H, **k):
        c.f, c.H = f, H
        c.width, c.height = f["width"], f["height"]
        c.bit_depth, c.log2_poc = f["bit_depth"], H["poc"]
        c.crop_right = c.crop_bottom = c.full_range = c.chroma_qp = c.chroma_cr = c.hdr = c.scaling = c.deblock_off = c.reorder = 0
        c.strong_intra, c.merge_level, c.sublayers, c.pps_id, c.depth_open, c.seen = int(H["tmvp"] and not H["nsets"]), 2, 1, 0, False, {}
        c.__dict__.update(k)
    def with_(c, **k):
        n = object.__new__(type(c)); n.__dict__.update(c.__dict__); n.__dict__.update(k); return n
    def key(c, p): return kind(p[0]) in IRAP
    def apple(c):
        """Header style of Apple's hardware encoder, seen in every iPhone and iPad so far. A hint for what no decoder can check."""
        H = c.H; return H["poc"] == 11 and H["wpp"] and not H["lf"] and not H["nsets"] and not c.f["sign_hiding"] and not c.f["transform_skip"]
    def starts(c, u): return kind(u) < 32 and u[2] >= 128

    def _tier(c, w):
        f = c.f; main = f["chroma_format"] == 1 and c.bit_depth <= 10
        idc = 4 if not main else 2 if c.bit_depth > 8 else 1
        w.u(3, 0); w.u(5, idc); w.u(32, 1 << 31 - idc | (1 << 29 if idc == 1 else 0)); w.u(4, 0b1001); w.u(32, 0); w.u(12, 0); w.u(8, 186)
        n = c.sublayers - 1
        if n: w.u(2 * n, 0); w.u(2 * (8 - n), 0)
    def vps(c):
        w = BitWriter(); w.u(4, 0); w.u(2, 3); w.u(6, 0); w.u(3, c.sublayers - 1); w.u(1, 1); w.u(16, 0xFFFF); c._tier(w)
        w.u(1, 0); w.ue(15); w.ue(c.reorder); w.ue(0); w.u(6, 0); w.ue(0); w.u(1, 0); w.u(1, 0)
        return b"\x40\x01" + w.rbsp()
    def sps(c):
        f, H, w = c.f, c.H, BitWriter()
        w.u(4, 0); w.u(3, c.sublayers - 1); w.u(1, 1); c._tier(w); w.ue(0); cf = f["chroma_format"]; w.ue(cf)
        if cf == 3: w.u(1, 0)
        w.ue(c.width); w.ue(c.height)
        crop = c.crop_right or c.crop_bottom; w.u(1, int(bool(crop)))
        if crop: w.ue(0); w.ue(c.crop_right // (2 if cf in (1, 2) else 1)); w.ue(0); w.ue(c.crop_bottom // (2 if cf == 1 else 1))
        w.ue(c.bit_depth - 8); w.ue(c.bit_depth - 8); w.ue(H["poc"] - 4)
        w.u(1, 0); w.ue(15); w.ue(c.reorder); w.ue(0)
        w.ue(f["log2_min_cb"] - 3); w.ue(f["log2_ctb"] - f["log2_min_cb"]); w.ue(f["log2_min_tb"] - 2); w.ue(f["log2_max_tb"] - f["log2_min_tb"])
        w.ue(f["depth_inter"]); w.ue(f["depth_intra"])
        w.u(1, c.scaling)
        if c.scaling: w.u(1, 0)
        w.u(1, f["amp"]); w.u(1, H["sao"]); w.u(1, 0)
        w.ue(H["nsets"])
        for i in range(H["nsets"]):
            if i: w.u(1, 0)
            w.ue(1); w.ue(0); w.ue(0); w.u(1, 1)         # never referred to, or the layout would not have fitted
        w.u(1, H["lt"])
        if H["lt"]: w.ue(0)
        w.u(1, H["tmvp"]); w.u(1, c.strong_intra)
        w.u(1, 1); w.u(2, 0); w.u(1, 1); w.u(3, 5); w.u(1, c.full_range); w.u(1, c.hdr)
        if c.hdr: w.u(8, 9); w.u(8, 18); w.u(8, 9)       # BT.2020 with HLG
        w.u(1, 0); w.u(1, 0); w.u(3, 0); w.u(1, 0); w.u(1, 0); w.u(1, 0)
        w.u(1, 0)
        return b"\x42\x01" + w.rbsp()
    def pps(c):
        f, H, w = c.f, c.H, BitWriter()
        w.ue(c.pps_id); w.ue(0); w.u(1, H["dependent"]); w.u(1, H["output"]); w.u(3, H["extra"]); w.u(1, f["sign_hiding"]); w.u(1, H["cabac_init"])
        w.ue(f["n0"] - 1); w.ue(f["n1"] - 1); w.se(f["init_qp"] - 26); w.u(1, 0); w.u(1, f["transform_skip"]); w.u(1, f["cu_qp_delta"])
        if f["cu_qp_delta"]: w.ue(f["qp_delta_depth"])
        w.se(c.chroma_qp); w.se(c.chroma_cr); w.u(1, H["chroma_off"]); w.u(1, H["wp"]); w.u(1, H["wb"]); w.u(1, f["transquant_bypass"])
        w.u(1, 0); w.u(1, H["wpp"]); w.u(1, H["lf"])
        ctl = H["override"] or c.deblock_off; w.u(1, ctl)
        if ctl:
            w.u(1, H["override"]); w.u(1, c.deblock_off)
            if not c.deblock_off: w.se(0); w.se(0)
        w.u(1, 0); w.u(1, H["lists_mod"]); w.ue(c.merge_level - 2); w.u(1, 0); w.u(1, 0)
        return b"\x44\x01" + w.rbsp()
    def headers(c): return b"".join(SC + x for x in (c.vps(), c.sps(), c.pps()))

    def judge(c, pics, keep=False, log=False):
        import av
        d = av.CodecContext.create("hevc", "r"); d.thread_count = 1
        v = Verdict(images=[], log=[])
        with av.logging.Capture(True) as logs:
            for n, p in enumerate([*pics, None]):
                try:
                    k = av.Packet((c.headers() if n == 0 else b"") + b"".join(SC + u for u in p)) if p is not None else None
                    if k: k.pts = n
                    out = d.decode(k)
                except av.error.FFmpegError: v.errors += 1; continue
                v.frames += len(out)
                if keep: v.images += out
        if log: v.log = [m.strip() for _, _, m in logs]
        return v

    def read(c, u): return c._look(u)[:2]
    def intact(c, u):
        """Share of the slice's own bits that read correctly: 1 exact, 0 not a slice of this stream."""
        return c._look(u)[2]
    def _look(c, u):
        k = (id(c.f), id(c.H), u)
        if k not in c.seen: c.seen[k] = c._try(u)
        return c.seen[k]
    def _try(c, u):
        b = rbsp(u); H = c.H if u[2] & 0x80 else c.H | dict(addr=max(0, total(c.f) - 1).bit_length())
        o = header(b, H)
        ways = [o]
        if o and "unsure" in o: ways = [header(b, H, None, n) for n in range(17)]
        elif H["lists_mod"] and H["nsets"]: ways = [header(b, H, 2), header(b, H, 1)]
        ways = [w for w in ways if w]
        if not ways: return None, b, 0
        rows = []
        for o in ways:
            r = c.f | slice_rows(o, c.H["wpp"]) | dict(qp=c.f["init_qp"] + o["delta"], first_ctu=o.get("addr", 0))
            if o["type"] != 2 and not o["over"]: r |= dict(nref0=c.f["n0"], nref1=c.f["n1"])
            rows.append(r)
        s, ex, _ = try_all(b, core.params(rows)); i = int(np.argmax(ex)) if ex.any() else int(np.argmax(s))
        return ways[i], b, 1 if ex[i] else min(.99, float(s[i]))
    def complete(c, run):
        """True if every slice is intact and no picture is missing in between."""
        if any(c.intact(u) < 1 for p in run for u in p): return False
        v = sorted((c.read(p[0])[0] or {}).get("poc", 0) for p in run[1:-1]); d = [b - a for a, b in zip(v, v[1:])]
        return not d or max(d) == min(d)
    def order(c, pics):
        pts, base, group, prev, m = [0] * len(pics), 0, [], 0, 1 << c.log2_poc
        def flush():
            nonlocal base
            for r, (_, i) in enumerate(sorted(group)): pts[i] = base + r
            base += len(group); group.clear()
        for i, p in enumerate(pics):
            o = c.read(p[0])[0] or {}; t = kind(p[0])
            if t in (19, 20) or t in IRAP and i == 0: flush(); prev = 0 if t in (19, 20) else o.get("poc", 0)
            v = o.get("poc", 0 if t in (19, 20) else (prev + 1) % m)
            poc = prev + (v - prev + m // 2) % m - m // 2
            if p[0][1] & 7 == 1 and not (6 <= t <= 9 or t < 16 and t % 2 == 0): prev = poc
            group.append((poc, i))
        flush()
        return pts

def insert(u, o, neg, pos):
    """The slice with an explicit reference list. neg, pos: [(distance, used)] nearest first."""
    b = rbsp(u); n = o["start"] * 8; bits = bin(int.from_bytes(b"\1" + b[:o["start"]], "big"))[3:]
    w = BitWriter(); w.u(1, 0); w.ue(len(neg)); w.ue(len(pos))
    for l in (neg, pos):
        at = 0
        for d, use in l: w.ue(d - at - 1); w.u(1, use); at = d
    head = bits[:o["rps_at"]] + "".join(map(str, w.b)) + bits[o["rps_end"]:o["end"]] + "1"
    head += "0" * (-len(head) % 8)
    raw = int(head, 2).to_bytes(len(head) // 8, "big") + b[o["start"]:]
    return raw[:2] + re.sub(rb"\0\0(?=[\0-\3])", b"\0\0\3", raw[2:])

def explicit(cfg, pics, note=print):
    """Replace reference lists that lived in the lost sps. Which pictures existed is known; which of them
    a list names is guessed from the nearest ones and, where that leaves a choice, by looking at the result."""
    os = [cfg.read(p[0])[0] or {} for p in pics]
    if not any("set" in o or "predicted" in o for o in os): return cfg, pics, {}
    m = 1 << cfg.log2_poc; out, dpb, prev = [], [], 0
    new = cfg.with_(H=cfg.H | dict(nsets=0, rps_bits=0), seen={}); chosen, info = {}, {}
    def score(im, n):
        """How far picture n is from those shown right before and after it."""
        at = next((k for k, f in enumerate(im) if f.pts == n), None)
        if at is None: return 1e3
        y = planes(im[at])[0].astype(np.float32)
        d = [np.abs(y - planes(im[k])[0]) for k in (at - 1, at + 1) if 0 <= k < len(im)]
        return float(np.minimum(*d).mean() if len(d) == 2 else d[0].mean()) if d else 1e3
    from .visual import planes
    # first pass, headers only: what every list could mean at each place it is used
    plan, near = [], {}
    for i, (p, o) in enumerate(zip(pics, os)):
        t = kind(p[0]); step = None
        if t in (19, 20): dpb, prev = [0], 0; plan.append(None); continue
        poc = prev + (o.get("poc", prev + 1) - prev + m // 2) % m - m // 2
        if "refs" in o:                                  # says itself what is kept
            keep = {poc + d for d, _ in o["refs"]}; dpb = [x for x in dpb if x in keep]
        elif "rps_at" in o:
            before = sorted((poc - x for x in dpb if x < poc)); after = sorted(x - poc for x in dpb if x > poc)
            n0, n1 = (o["n0"], o["n1"]) if o.get("over") else (cfg.f["n0"], cfg.f["n1"])
            if o["type"] != 0: n1 = 0
            one = o["curr"] == 1; key = ("set", o["set"]) if "set" in o else ("picture", i)
            ways = []
            for x in combinations(before, min(len(before), max(n0, n1 if not after else 0))):
                for y in combinations(after, min(len(after), max(n1, n0 if not before else 0))):
                    ways.append((x[:1], y) if one and not y else ((), y[:1]) if one and not x else (x, y))
            ways = sorted(dict.fromkeys(ways), key=lambda v: sum(v[0]) + sum(v[1])) or [((), ())]
            near.setdefault(key, Counter())[ways[0]] += 1; step = key, ways, before, after
        plan.append(step)
        if t % 2 or t in IRAP: dpb = (dpb + [poc])[-8:]
        if p[0][1] & 7 == 1 and not 6 <= t <= 9 and (t >= 16 or t % 2): prev = poc
    # where pictures were lost a list seems to mean something else, so its usual meaning counts
    usual = {k: max(c, key=lambda v: (c[v], -sum(v[0]) - sum(v[1]))) for k, c in near.items()}
    def make(p, step, v):
        lists = [[(d, int(d in used)) for d in sorted({*l, *used})][:8] for l, used in ((step[2], v[0]), (step[3], v[1]))]
        return [insert(u, cfg.read(u)[0], *lists) if cfg.read(u)[0] else u for u in p]
    def write(p, o, step, chosen):
        if step: return make(p, step, chosen.get(step[0], usual[step[0]]))
        if "refs" not in o: return p
        own = [(-d, u) for d, u in o["refs"] if d < 0], [(d, u) for d, u in o["refs"] if d > 0]
        return [insert(u, cfg.read(u)[0], *own) if cfg.read(u)[0] else u for u in p]       # drops a flag tied to the lost lists
    start = 0
    for i, (p, o, step) in enumerate(zip(pics, os, plan)):
        if kind(p[0]) in (19, 20): start = i
        if step and step[0] not in chosen and step[1][0] == usual[step[0]]:
            key, ways = step[:2]; chosen[key] = usual[key]
            if len(ways) > 1:
                past = out[max(start, len(out) - 40):]
                with ThreadPoolExecutor(THREADS) as ex: res = sorted((x, k) for k, x in enumerate(ex.map(lambda w: score(new.judge([*past, make(p, step, w)], keep=True).images, len(past)), ways[:24])))
                if res[0][0] < 1e3: chosen[key] = ways[res[0][1]]
                info[str(key)] = [(round(a, 3), ways[k]) for a, k in res[:3]]
        out.append(write(p, o, step, chosen))
    # One picture proves little, but wrong references spread until the next keyframe. So wherever the look of a picture
    # disagrees with the encoders' habit of using the nearest ones, whole groups of pictures decide.
    open_ = [k for k, v in chosen.items() if v != usual[k]]
    if open_:
        keys = [i for i, p in enumerate(pics) if kind(p[0]) in IRAP] + [len(pics)]
        groups = [(a, min(b + 1, a + 61, len(pics))) for a, b in zip(keys, keys[1:]) if b - a > 1]
        groups = sorted(groups, key=lambda g: -len({s[0] for s in plan[g[0]:g[1]] if s} & set(open_)))[:2]
        def harm(c):
            r = []
            for a, b in groups:
                im = new.judge([write(*x, c) for x in zip(pics[a:b], os[a:b], plan[a:b])], keep=True).images
                y = [planes(f)[0].astype(np.float32) for f in im[1:]]
                if len(y) < 2: return 1e9
                r.append(20 * (1 - len(im) / (b - a)))       # wrong lists point at pictures that are gone, so some never appear
                rough = [np.abs(4 * q[1:-1, 1:-1] - q[:-2, 1:-1] - q[2:, 1:-1] - q[1:-1, :-2] - q[1:-1, 2:]).mean() for q in y[::2]]
                r += [np.log(np.mean(rough) + .01)] + ([np.log(np.abs(y[-1] - y[-2]).mean() + .01)] if kind(pics[b - 1][0]) in IRAP else [])      # the jump at the next keyframe, and roughness
            return float(np.mean(r))
        near_all = chosen | {k: usual[k] for k in open_}
        with ThreadPoolExecutor(max(1, THREADS // 2)) as ex:
            h = list(ex.map(harm, (chosen, near_all))); best, chosen = (h[0], chosen) if h[0] < h[1] - .002 else (h[1], near_all)
            for _ in range(2):
                tries = [chosen | {k: (usual[k] if chosen[k] != usual[k] else tuple(map(tuple, info[str(k)][0][1])))} for k in open_]
                h = list(ex.map(harm, tries)); j = int(np.argmin(h))
                if h[j] > best - .002: break
                best, chosen = h[j], tries[j]
        out = [write(*x, chosen) for x in zip(pics, os, plan)]
        for k in open_: info[str(k)].insert(0, ("whole groups chose", chosen[k]))
    note(f"rewrote reference lists: {len(chosen)} lists were stored in the lost header")
    return new, out, info

CROP = [(w, h) for x, y in COMMON for w, h in ((x, y), (y, x))]

def refine(sols, units):
    """Settle what the test slices left open by reading many more slices."""
    f, H, ev = sols[0]; H = H | dict(dependent=f.get("dependent", 0))
    many = [p for p in pictures(units) if len(p) > 1][:16]
    if many:                                             # a picture that lost its last slice looks complete but too low
        votes = Counter()
        for p in many:
            o = header(p[0], H)
            if o and "unsure" not in o: votes.update(heights(f, p, H, o, f["init_qp"]))
        tall = [h for h, n in votes.items() if n >= max(votes.values()) / 4 and n >= min(2, max(votes.values()))]
        if tall: sols = [(g | dict(height=max(tall)), h, e) for g, h, e in sols]; f = sols[0][0]
    firsts = [u for u in units if kind(u) < 32 and u[2] & 0x80]
    keys = [u for u in firsts if kind(u) in IRAP][:6]; rest = sorted((u for u in firsts if kind(u) not in IRAP), key=len, reverse=True)[:18]
    best = []
    opts = {}
    for g, h, _ in sols[:40]: opts.setdefault(tuple(g[k] for k in ("depth_intra", "depth_inter", "amp", "transform_skip", "sign_hiding", "qp_delta_depth", "cu_qp_delta", "n0", "n1", "width", "height")), g)
    for g in opts.values():
        for depth in (8, 10):
            for by in {g["transquant_bypass"], 0}:
                c = Config(g | dict(bit_depth=depth, transquant_bypass=by), H)
                best.append((0, depth == f["bit_depth"], -by, -len(best), c))
    look = keys + rest
    def exact(cs, us):
        with ThreadPoolExecutor(THREADS) as ex: r = list(ex.map(lambda x: x[0].intact(x[1]) == 1, [(c, u) for c in cs for u in us]))
        return [sum(r[i:i + len(us)]) for i in range(0, len(r), len(us))] if us else [0] * len(cs)
    for part in (look[::4], look[1::4] + look[2::4] + look[3::4]):      # a quarter of the slices already rules most out
        best = [(b[0] + n, *b[1:]) for b, n in zip(best, exact([b[4] for b in best], part))]
        top = max(b[0] for b in best); best = [b for b in best if b[0] >= top - 1]
    best.sort(key=lambda x: x[:4], reverse=True); n, _, _, _, c = best[0]
    # "deblocking overridden and off" in every slice reads the same as "colour offsets, both zero", which encoders do write
    if H["override"] and not H["chroma_off"]:
        other = c.with_(H=H | dict(override=0, chroma_off=1), seen={}); m = exact([other], look)[0]
        if m >= n: n, c = m, other; H = c.H
    # a header switch the first pictures did not reveal shows up as slices that do not end properly
    for _ in range(3):
        if n == len(keys + rest): break
        flips = [c.with_(H=H | {k: 1 - H[k]}, seen={}) for k in ("wp", "wb", "cabac_init", "tmvp", "lt", "lists_mod", "override", "chroma_off", "lf", "output")]
        m, k = max((v, -i) for i, v in enumerate(exact(flips, look)))
        if m <= n: break
        n, c = m, flips[-k]; H = c.H
    c.depth_open = any(b[0] == n and b[4].bit_depth != c.bit_depth for b in best)
    c.pps_id = header(rbsp(firsts[0]), H)["pps"]; c.sublayers = max(u[1] & 7 for u in units)
    if (c.width, c.height) not in CROP:
        fits = [(w, h) for w, h in CROP if any(((w + k - 1) & -k, (h + k - 1) & -k) == (c.width, c.height) for k in (8, 16, 32))]
        if fits: c.crop_right, c.crop_bottom = c.width - fits[0][0], c.height - fits[0][1]
    return c, ev | dict(exact=f"{n}/{len(keys + rest)}")
