"""Damage done by programs that took the file for text. Counting bytes shows it beyond doubt."""
import re

def undo(d):
    """(repaired data, what was wrong) or (d, None)"""
    n = len(d)
    if n < 1 << 14: return d, None
    lf, crlf = d.count(b"\n"), d.count(b"\r\n")
    if lf > 40 and crlf == lf: return d.replace(b"\r\n", b"\n"), "a carriage return had been put before every line feed (transfer in text mode): removed"
    if n >= 1 << 16 and not d.count(b"\0"):
        c = [d.count(bytes((i,))) for i in range(1, 256)]; usual = sorted(c)[len(c) // 2]
        if c[31] > 1.4 * usual and c[31] == max(c): return d.replace(b" ", b"\0"), f"every zero byte had been turned into a space: turned back, but about {usual} real spaces cannot be told apart and leave errors"
    return d, None
