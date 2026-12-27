"""Holds a result against the healthy recording, and nothing else: no stored results, no other version of the program.

What can be asked for depends on the damage. So the recording's own packets are looked up in what is left of it, and those that
are still whole are given to a decoder together with the recording's own settings. Nobody can get more pictures than that."""
import hashlib, json, os
from fractions import Fraction

def _digest(f):
    """Of all samples as they are, without what may lie between the lines"""
    h = hashlib.md5(f"{f.width}x{f.height} {f.format.name.replace('yuvj', 'yuv')}".encode())
    for p, c in zip(f.planes, f.format.components):
        b, n = memoryview(p), c.width * ((c.bits + 7) // 8)
        for y in range(c.height): h.update(b[y * p.line_size:y * p.line_size + n])
    return h.digest()

def pictures(path, left=None):
    """[(seconds, digest)] of what a player shows. left: only from packets that are in these bytes"""
    import av
    out = []
    with av.open(path) as c:
        if not c.streams.video: return out
        s = c.streams.video[0]; s.codec_context.thread_count = 1                       # several threads mishandle damaged pictures
        begun = left is None
        for p in c.demux(s):
            if left is not None and p.size and bytes(p) not in left: continue
            begun = begun or p.is_keyframe
            if not begun: continue                                                     # some decoders do not get over a start without one
            try: out += [(f.time or 0, _digest(f)) for f in p.decode()]
            except av.error.FFmpegError: pass
    return out

def sounds(path):
    """For every track: name, rate, channels, packets [(seconds, bytes)]"""
    import av
    with av.open(path) as c:
        S = list(c.streams.audio); out = {s.index: (s.codec_context.name, s.codec_context.sample_rate, s.codec_context.layout.nb_channels, []) for s in S}
        for p in c.demux(*S) if S else ():
            if p.size: out[p.stream.index][3].append((float((p.pts or 0) * p.time_base), bytes(p)))
    return list(out.values())

def samples(path, track):
    """Uncompressed sound as whole numbers of 16 bits, one row per channel, and when it starts"""
    import av, numpy as np
    with av.open(path) as c:
        s = c.streams.audio[track]; ch = s.codec_context.layout.nb_channels; start = None; out = []
        for f in c.decode(s):
            x = f.to_ndarray(); x = x if f.format.is_planar else x.reshape(-1, ch).T; start = f.time if start is None else start
            out.append((np.clip(x, -1, 1).astype(float) * 32767).astype(np.int32) if x.dtype.kind == "f" else x.astype(np.int64) << 32 - 8 * x.dtype.itemsize >> 16)
    return (np.concatenate(out, 1) if out else np.zeros((ch, 0), np.int64)), start or 0

def find(true, mine):
    """Where mine begins in true"""
    import numpy as np
    n = mine.shape[1]
    for a in (n // 3, n // 2, n // 5, n // 8, n * 3 // 4):
        k = mine[:, a:a + 200]
        if k.shape[1] < 200 or not k.any(): continue
        for i in np.flatnonzero((true[:, :max(0, true.shape[1] - 200)] == k[:, :1]).all(0)):
            if (true[:, i:i + 200] == k).all(): return int(i) - a

def middle(x): x = sorted(x); return x[len(x) // 2] if x else None

def sound_share(original, result, track, have, got, left):
    """(share of the sound still there that came back, seconds it was moved)"""
    if have[0].startswith("pcm"):
        import av
        true, t0 = samples(original, track); mine, t1 = samples(result, track)
        if true.shape[0] != mine.shape[0]: return 0., None
        there = sum(len(b) for _, b in have[3] if b in left) / max(1, sum(len(b) for _, b in have[3])); off = find(true, mine)
        parts = [true[:, i:i + 256].T.tobytes() for i in range(0, true.shape[1] - 255, 256) if true[:, i:i + 256].any()]; all_ = mine.T.tobytes()
        return min(1., sum(p in all_ for p in parts) / max(1, len(parts)) / there) if there else 1., None if off is None else t1 - t0 - off / have[1]
    head = 7 if original.endswith((".ts", ".aac")) and have[0] == "aac" else 0          # every packet there has a header of its own
    want = [(t, b[head:]) for t, b in have[3] if b in left]; all_ = b"".join(b for _, b in got[3]); at = {b: t for t, b in got[3]}
    return sum(b in all_ for _, b in want) / max(1, len(want)), middle([at[b] - t for t, b in want if b in at])

def judge(case, original, left, folder):
    """[what is wrong], one line about the result"""
    try: r = json.load(open(os.path.join(folder, "report.json"), encoding="utf-8"))
    except (OSError, ValueError) as e: return [f"no report: {e}"], ""
    bad, said = [], []; need = lambda ok, what: ok or bad.append(what)
    v, a = r.get("video"), r.get("audio"); words = json.dumps(r, ensure_ascii=False)
    need(r["status"] == case.status, f"{r['status']} instead of {case.status}")
    for x in case.says: need(x in words, f"the report does not say {x!r}")
    for x in case.silent: need(x not in words, f"the report says {x!r}")
    for k, x in case.offers.items(): need(x in r.get("choices", {}).get(k, {}).get("values", []), f"{k}={x} is not offered: {r.get('choices')}")
    for f in case.files: need(os.path.getsize(os.path.join(folder, f)) if os.path.exists(os.path.join(folder, f)) else 0, f"no {f}")
    names = [os.path.basename(x.replace("\\", "/")) for x in r.get("outputs", [])]; main = next((x for x in names if x.startswith("recovered.")), None)
    if case.status != "recovered": need(not main, f"but there is a {main}"); return bad, r["status"]
    if not main: return bad + ["no new file"], ""
    need(main.endswith("." + case.ending) if case.ending else True, f"{main} instead of .{case.ending}"); result = os.path.join(folder, main)
    said.append(main)
    # pictures
    P = pictures(original) if case.pictures is not None else []; Q = pictures(result); moved = None
    if case.pictures is None: need(not Q, "there are pictures")
    else:
        import av
        with av.open(original) as c: s = c.streams.video[0]; fps = float(s.average_rate); codec = s.codec_context.codec.canonical_name if hasattr(s.codec_context.codec, "canonical_name") else s.codec_context.name.replace("libdav1d", "av1")
        true = dict((d, t) for t, d in P)
        possible = P if case.of_all else [p for p in pictures(original, left) if p[1] in true]
        hit = {d: t for t, d in Q if d in true}; same = sum(d in hit for _, d in possible); least = case.pictures * len(possible) - case.slack; strange = sum(d not in true for _, d in Q)
        off = [hit[d] - true[d] for _, d in possible if d in hit]; moved = middle(off)
        said.append(f"{same} of {len(possible)} pictures exact, {strange} others")
        need(possible, "nothing to compare with"); need(same >= least, f"needs {least:.0f} pictures")
        if case.strange is not None: need(strange <= case.strange, f"{strange} pictures that are not in the recording")
        need(v and v["codec"] == codec, f"video is {v and v['codec']} instead of {codec}")
        if case.timing:
            need(v and v.get("fps") and abs(v["fps"] / fps - 1) < 5e-4, f"{v and v.get('fps')} pictures a second instead of {fps:.3f}")
            inner = off[5:-5]                    # at a torn end the order can be unclear
            if inner: need(max(inner) - min(inner) < .05, f"pictures drift by {max(inner) - min(inner):.2f} s")
    # sound
    S = sounds(original) if case.sound is not None else []; G = sounds(result)
    if not case.listen: return bad, ", ".join(said)
    if not S: need(not G, "there is sound"); return bad, ", ".join(said)
    need(len(G) == len(S), f"{len(G)} sound tracks instead of {len(S)}")
    for i, (x, y) in enumerate(zip(S, G)):
        need(y[1:3] == x[1:3], f"sound with {y[1]} Hz and {y[2]} channels instead of {x[1]} and {x[2]}")
        share, late = sound_share(original, result, i, x, y, left) if not case.of_all or x[0].startswith("pcm") else (sum(p[1] in (b := b"".join(q[1] for q in x[3])) for p in y[3]) / max(1, len(x[3])), None)
        said.append(f"{share:.0%} of the {x[0]} sound"); need(share >= case.sound, f"needs {case.sound:.0%} of the sound")
        if case.timing and moved is not None and late is not None:
            need(abs(late - moved) <= case.sync, f"sound and pictures are {late - moved:+.2f} s apart")
    return bad, ", ".join(said)
