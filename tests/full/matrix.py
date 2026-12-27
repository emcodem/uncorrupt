"""Every kind of damage applied to every kind of file: python tests/full/matrix.py [file-filter] [fault-filter]

Each recovered picture is matched to the original by content, wherever it ended up. Reported per cell:
  got   share of the original pictures that came back intact
  bad   share of the output pictures that match nothing in the original
"""
import glob, json, os, random, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FRAMES = 150                                             # compare at most this many, to keep a cell quick


def _boxes(b):
    p, out = 0, []
    while p + 8 <= len(b):
        n, t = int.from_bytes(b[p:p + 4], "big"), b[p + 4:p + 8]
        if n == 1: n = int.from_bytes(b[p + 8:p + 16], "big")
        n = n or len(b) - p
        if n < 8: break
        out.append((t, p, min(n, len(b) - p))); p += n
    return out


def no_index(b):
    """Drop moov when there is one; other containers have no single index to lose."""
    if b[4:8] not in (b"ftyp", b"wide", b"mdat", b"moov"): return b
    return b"".join(b[p:p + n] for t, p, n in _boxes(b) if t != b"moov")


def _swap(b, size, rnd):
    """Clusters written back in the wrong order, as after file-system damage."""
    c = [b[i:i + size] for i in range(0, len(b), size)]
    i = len(c) // 3
    if len(c) > i + 3: c[i], c[i + 2] = c[i + 2], c[i]
    return b"".join(c)


def _flip(b, count, rnd):
    a = bytearray(b)
    for _ in range(count): a[rnd.randrange(len(a))] ^= 1 << rnd.randrange(8)
    return bytes(a)


# name -> (damage(bytes, random), least share of pictures that should survive)
FAULTS = {
    "no_index":     (lambda b, r: no_index(b), .95),
    "end_missing":  (lambda b, r: no_index(b)[:int(len(b) * .7) + 1], .55),
    "short_stub":   (lambda b, r: no_index(b)[:int(len(b) * .25) + 1], .15),
    "start_missing":(lambda b, r: no_index(b)[len(b) // 5 + 1:], .45),
    "middle_only":  (lambda b, r: no_index(b)[int(len(b) * .3) + 1:int(len(b) * .8) + 1], .2),
    "zero_hole":    (lambda b, r: (lambda d, q, k: d[:q] + bytes(k) + d[q + k:])(no_index(b), len(b) // 2, min(65536, len(b) // 20)), .4),
    "many_holes":   (lambda b, r: _holes(no_index(b), 6, r), .15),
    "bytes_lost":   (lambda b, r: (lambda d, q: d[:q] + d[q + 4097:])(no_index(b), len(b) // 2), .4),
    "bit_errors":   (lambda b, r: _flip(no_index(b), 5, r), .2),
    "swapped":      (lambda b, r: _swap(no_index(b), 32768, r), .3),
    "junk_around":  (lambda b, r: r.randbytes(200001) + no_index(b) + r.randbytes(100003), .95),
}


def _holes(b, count, rnd):
    a = bytearray(b)
    k = min(16384, len(b) // 100)
    for _ in range(count):
        q = rnd.randrange(len(a) - k); a[q:q + k] = rnd.randbytes(k)
    return bytes(a)


def signature(f):
    import numpy as np
    p = f.planes[0]; deep = "10" in f.format.name or "12" in f.format.name      # raw samples, no range conversion
    y = np.frombuffer(p, np.uint16 if deep else np.uint8).reshape(p.height, -1)[:f.height, :f.width].astype(np.float32) / (4 if deep else 1)
    h, w = y.shape[0] // 8 * 8, y.shape[1] // 8 * 8
    return y[:h, :w].reshape(h // 8, 8, w // 8, 8).mean((1, 3))


def decode(path, limit):
    import av
    out = []
    with av.open(path) as c:
        if not c.streams.video: return out
        c.streams.video[0].codec_context.thread_count = 1        # slice threading mishandles damaged pictures
        for p in c.demux(video=0):
            try: out += [signature(f) for f in p.decode()]
            except av.error.FFmpegError: pass
            if len(out) >= limit: break
    return out[:limit]


def oracle(path, damaged, W):
    """Share of the original pictures a decoder gets from the surviving packets when it has the original header.
    Nobody can do better without repairing data, so no cell may demand more."""
    import av
    import numpy as np
    hit = set()
    with av.open(path) as c:
        c.streams.video[0].codec_context.thread_count = 1
        for p in c.demux(video=0):
            if p.size and bytes(p) not in damaged: continue
            try: fs = p.decode()
            except av.error.FFmpegError: continue
            for f in fs:
                d = np.abs(W - signature(f).reshape(1, -1)).mean(1); k = int(d.argmin())
                if d[k] < .5: hit.add(k)
    return len(hit) / len(W)


def cell(job, chosen=None):
    path, fault = job
    import numpy as np
    name = os.path.splitext(os.path.basename(path))[0]
    out = f"{ROOT}/out/matrix/{name}.{fault}"; os.makedirs(out, exist_ok=True)
    damage, least = FAULTS[fault]
    f = out + "/input.bin"
    open(f, "wb").write(damage(open(path, "rb").read(), random.Random(name + fault)))
    t = time.time()
    try: r = subprocess.run([sys.executable, "-m", "uncorrupt", f, "-o", out, *(["--set", f"init_qp={chosen}"] if chosen else [])], cwd=ROOT, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired: return name, fault, False, "timeout"
    t = time.time() - t
    if r.returncode: return name, fault, False, "crash: " + (r.stderr.strip().splitlines() or ["?"])[-1][:150]
    rep = json.load(open(out + "/report.json"))
    want = decode(path, 10 ** 6)
    if not rep["outputs"]:
        best = oracle(path, open(f, "rb").read(), np.stack(want).reshape(len(want), -1)) if want else 1
        return name, fault, best == 0, f"{rep['status']} {[x['name'] for x in rep['formats']]}, {best:.0%} possible"
    have = decode(rep["outputs"][0], 10 ** 6)
    if not want: return name, fault, True, "audio only: " + str(rep.get("audio"))
    if not have:
        best = oracle(path, open(f, "rb").read(), np.stack(want).reshape(len(want), -1))
        return name, fault, best == 0, f"no pictures, {best:.0%} possible"
    if want[0].shape != have[0].shape: return name, fault, False, f"size {have[0].shape} instead of {want[0].shape} (/8)"
    W = np.stack(want).reshape(len(want), -1)
    step = max(1, len(have) // FRAMES)
    hit, bad, seen = set(), 0, 0
    for h in have[::step]:
        d = np.abs(W - h.reshape(1, -1)).mean(1); i = int(d.argmin()); seen += 1
        if d[i] < .5: hit.add(i)
        else: bad += 1
    got = min(1, len(hit) * step / len(want))
    if got < least:
        best = oracle(path, open(f, "rb").read(), W)
        if best < least: least = .8 * best               # only where the usual target is out of reach for anyone
    offers = rep.get("choices", {}).get("init_qp", {}).get("values", [])
    if got < least and any("brightness/contrast" in u for u in rep["uncertain"]) and offers and not chosen:
        for v in offers:                                 # what the user would see after picking the right picture
            r = cell((path, fault), v)
            if r[2]: return name, fault, None, f"asks the user; choice {v} of {offers} gives: {r[3]}"
        return name, fault, False, f"got {got:.0%}, and none of the offered {offers} helps"
    return name, fault, got >= least, f"got {got:.0%} (needs {least:.0%}), bad {bad / seen:.0%}, {t:.1f}s"


if __name__ == "__main__":
    ff, xf = (sys.argv[1:] + ["", ""])[:2]
    files = [p for p in sorted(glob.glob(f"{ROOT}/corpus/src/*") + glob.glob(f"{ROOT}/corpus/gopro_dl/*.mp4")) if any(f in "/" + os.path.basename(p) for f in ff.split(","))]
    jobs = [(p, x) for p in files for x in FAULTS if xf in x]
    with ThreadPoolExecutor(4) as ex: res = list(ex.map(cell, jobs))
    for i, r in enumerate(res):                          # the limit is meant for the tool, not for a crowded computer
        if r[3] == "timeout": n, x, ok, m = cell(jobs[i]); res[i] = n, x, ok, m + " (alone, after a timeout next to others)"
    for n, x, ok, m in res: print("PASS" if ok else "ASK " if ok is None else "FAIL", f"{n:16} {x:14}", m)
    print(sum(r[2] is True for r in res), "of", len(res), "passed,", sum(r[2] is None for r in res), "left to the user")
    sys.exit(any(r[2] is False for r in res))
