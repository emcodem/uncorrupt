"""Whether two files hold the same pictures and sound: compare.py A B. For engine.mjs and gui/test/run.mjs."""
import os, sys
from itertools import zip_longest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tests"))
from suite.check import pictures, sounds

a, b = ([d for _, d in pictures(f)] for f in sys.argv[1:3]); x, y = (sounds(f) for f in sys.argv[1:3])
same = sum(p == q for p, q in zip_longest(a, b)); heard = x == y
print(f"{same} of {max(len(a), len(b))} pictures the same, {len(x)} sound tracks {'the same' if heard else 'DIFFERENT'}")
sys.exit(not (same == max(len(a), len(b)) and heard and (a or x)))
