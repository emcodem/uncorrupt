"""The test of uncorrupt: recordings are made, broken in many ways, recovered, and compared with what they were.

    python tests/run.py                       everything on the command line program
    python tests/run.py h264 sony             only cases whose names begin like this
    python tests/run.py --on web              the same cases through the web page in a headless browser
    python tests/run.py --make                only make the recordings and the broken files
    python tests/run.py --features            what is tested by which case

Needs Python with tests/requirements.txt. The web page needs Node 22 and Chrome or Edge. See tests/README.md."""
import argparse, json, os, shutil, subprocess, sys, time, traceback
from concurrent.futures import ProcessPoolExecutor, as_completed
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE); sys.path.insert(0, HERE)
from suite import check, damage, features, sources
from suite.cases import CASES

EXE = ".exe" if os.name == "nt" else ""
PROGRAMS = [os.path.join(ROOT, b, "core", "cli", "uncorrupt" + EXE) for b in ("build_gui", "build_cli", "build_native/cli-linux")]

def original(x, a): return sources.path(x, os.path.join(a.out, "sources"))
def fill(x, a): return original(x[1:-1], a) if isinstance(x, str) and x[:1] == "{" else x
def needed(c):
    """Sources of a case, also those in its options"""
    return {x for x in [c.source, *(o[1:-1] for o in [*c.options, *(c.damage[1:] if isinstance(c.damage, tuple) else ())] if isinstance(o, str) and o[:1] == "{")] if x}

def broken(name, a):
    """(folder of the case, broken file, bytes of the recording that are in it)"""
    c = CASES[name]; d = os.path.join(a.out, "cases", name); os.makedirs(d, exist_ok=True); f = os.path.join(d, c.input)
    b = open(original(c.source, a), "rb").read() if c.source else None
    if isinstance(c.damage, str): bad, left = damage.DAMAGE[c.damage](b)
    elif c.damage[0] is damage.foreign_index: bad, left = damage.foreign_index(b, open(fill(c.damage[1], a), "rb").read())
    elif c.damage[0] is damage.nothing: bad = left = damage.nothing(c.damage[1])
    else: bad, left = c.damage[0](b, original(c.source, a), *c.damage[1:])
    open(f, "wb").write(bad); return d, f, left

def prepare(name, a): broken(name, a); return name

def command_line(name, a):
    d, f, left = broken(name, a); c = CASES[name]; out = os.path.join(d, "result"); shutil.rmtree(out, ignore_errors=True); t = time.time()
    try: r = subprocess.run([a.exe, f, "-o", out, *(fill(x, a) for x in c.options)], capture_output=True, text=True, encoding="utf-8", timeout=300, env=os.environ | c.environment, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired: return name, ["not ready after 300 s"], "", 300
    t = time.time() - t; wrong = [f"exit code {r.returncode}: {(r.stderr or r.stdout).strip()[-300:]}"] if r.returncode not in (0, 1) else []
    if open(f, "rb").read(1 << 20) != open(broken(name, a)[1], "rb").read(1 << 20): wrong.append("the input was changed")
    bad, said = check.judge(c, c.source and original(c.source, a), left, out)
    return name, wrong + bad, said, t

def judged(name, a, seconds):
    d, f, left = broken(name, a); c = CASES[name]; return (name, *check.judge(c, c.source and original(c.source, a), left, os.path.join(d, "result")), seconds)

def safely(work, name, *more):
    """A case that upsets the test itself is a failure of its own and does not stop the others"""
    try: return work(name, *more)
    except Exception: return name, ["the test failed: " + traceback.format_exc(limit=-3)], "", 0

def show(r):
    name, bad, said, t = r; print(f"{'FAIL' if bad else 'PASS'} {name:22} {t:5.1f} s  {said}" + "".join(f"\n       - {x}" for x in bad), flush=True); return not bad

def web(names, a, pool):
    """The page works on all files in one go, then the results are judged like those of the command line"""
    names = [n for n in names if CASES[n].web]; list(pool.map(prepare, names, [a] * len(names))); jobs = []
    for n in names:
        d = os.path.join(a.out, "cases", n); shutil.rmtree(os.path.join(d, "result"), ignore_errors=True)
        jobs.append(dict(name=n, file=os.path.join(d, CASES[n].input), options=[fill(x, a) for x in CASES[n].options], out=os.path.join(d, "result")))
    f = os.path.join(a.out, "web.json"); json.dump(jobs, open(f, "w", encoding="utf-8"))
    r = subprocess.run(["node", os.path.join(ROOT, "web/test/cases.mjs"), f, *(["--site", a.site] if a.site else []), "-j", str(a.j)], stdout=subprocess.PIPE, text=True, encoding="utf-8", stdin=subprocess.DEVNULL)
    times = {}; problems = []
    for l in r.stdout.splitlines(): x = json.loads(l); (times.__setitem__(x["name"], x["seconds"]) if "seconds" in x else problems.append(x["problem"]))
    good = [show(x.result()) for x in as_completed([pool.submit(safely, judged, n, a, times.get(n, 0)) for n in names])]
    for p in problems: print("FAIL page:", p)
    return good + [False] * len(problems) + ([False] if r.returncode else [])

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*"); ap.add_argument("--on", choices=("cli", "web"), default="cli"); ap.add_argument("--exe", help="command line program; default: the one built last")
    ap.add_argument("--site", help="folder of the web page; default build_web/site"); ap.add_argument("--out", default=os.path.join(ROOT, "out", "suite")); ap.add_argument("-j", type=int, default=max(1, (os.cpu_count() or 4) // 4 if (os.cpu_count() or 4) > 8 else 3))
    ap.add_argument("--part", default="1/1", help="K/N: only every Nth case, beginning with the Kth"); ap.add_argument("--make", action="store_true"); ap.add_argument("--features", action="store_true")
    a = ap.parse_args(); a.out = os.path.abspath(a.out); a.site = a.site and os.path.abspath(a.site); os.environ.setdefault("UNCORRUPT_THREADS", "2")
    sys.stdout.reconfigure(encoding="utf-8")
    table, wrong = features.overview(CASES)
    if a.features:
        for f, l in table.items(): print(f"{f:32} {', '.join(l) or 'NOT TESTED HERE: ' + features.MISSING.get(f, '?')}")
    for x in wrong: print("FAIL", x)
    if a.features or wrong: return 1 if wrong else 0
    k, n = map(int, a.part.split("/")); names = [x for x in CASES if not a.names or any(x.startswith(y) for y in a.names)][k - 1::n]
    if not names: print("no such case"); return 2
    if a.on == "cli" and not a.make:
        a.exe = os.path.abspath(a.exe) if a.exe else max((p for p in PROGRAMS if os.path.exists(p)), key=os.path.getmtime, default=None)
        if not a.exe or not os.path.exists(a.exe): print("no program: build it first, see README.md, or name it with --exe"); return 2
        print("testing", a.exe)
    t = time.time()
    with ProcessPoolExecutor(a.j) as pool:
        todo = sorted({s for n in names for s in needed(CASES[n])}); made = list(pool.map(sources.make, todo, [os.path.join(a.out, "sources")] * len(todo)))
        print(f"{len(made)} recordings ready after {time.time() - t:.0f} s", flush=True)
        if a.make: list(pool.map(prepare, names, [a] * len(names))); return 0
        good = web(names, a, pool) if a.on == "web" else [show(r.result()) for r in as_completed([pool.submit(safely, command_line, n, a) for n in names])]
    print(f"{sum(good)} of {len(good)} passed, {time.time() - t:.0f} s"); return 0 if all(good) else 1

if __name__ == "__main__": sys.exit(main())
