"""Broken recordings that were also transferred as text: carriage returns before every line feed, or zeros turned into spaces."""
import json, os, subprocess, sys
import av
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [ROOT, ROOT + "/tests/full"]
from real import cut, frames

if __name__ == "__main__":
    good = n = 0
    for f in ("old/mp4v.mp4", "old/amr_122.3gp", "phone_dl/call_on_me.3gp"):
        d, end, _ = cut(open(f"{ROOT}/corpus/{f}", "rb").read())
        with av.open(f"{ROOT}/corpus/{f}") as c: whole = sum(1 for p in c.demux(video=0) if p.size and p.pos + p.size <= end)
        P = frames(f"{ROOT}/corpus/{f}", whole)
        for kind, bad, need in (("crlf", d.replace(b"\n", b"\r\n"), .97), ("spaces", d.replace(b"\0", b" "), 0)):
            if kind == "spaces" and "call" not in f: continue      # leaves an error every 250 bytes: only a format with this many headers survives it
            n += 1; out = f"{ROOT}/out/text_{os.path.basename(f)}_{kind}"; os.makedirs(out, exist_ok=True); open(out + "/broken.bin", "wb").write(bad)
            r = subprocess.run([sys.executable, "-W", "ignore", "-m", "uncorrupt", out + "/broken.bin", "-o", out], cwd=ROOT, capture_output=True, text=True, timeout=100)
            rep = json.load(open(out + "/report.json")) if not r.returncode else {}; v = rep.get("video"); told = any("transfer" in u or "space" in u for u in rep.get("uncertain", []))
            Q = {q[1].tobytes() for q in frames(rep["outputs"][0])} if v else set(); same = sum(p[1].tobytes() in Q for p in P); ok = v is not None and told and same >= need * len(P); good += ok
            print("PASS" if ok else "FAIL", f, kind, f"exact pictures {same}/{len(P)}, recognised {told}, sound {rep.get('audio') and rep['audio']['codec']}", r.stderr[-200:], flush=True)
    print(good, "of", n); sys.exit(good != n)
