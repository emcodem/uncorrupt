class Bits:
    """MSB-first reader. Reading past the end yields zeros and sets .over."""
    __slots__ = ("v", "n", "p", "over")
    def __init__(s, b): s.v = int.from_bytes(b, "big"); s.n = len(b) * 8; s.p = 0; s.over = False
    def u(s, k):
        s.p += k
        if s.p > s.n: s.over = True; return 0
        return (s.v >> (s.n - s.p)) & ((1 << k) - 1)
    def ue(s):
        z = 0
        while not s.u(1):
            z += 1
            if s.over or z > 31: s.over = True; return 0
        return (1 << z) - 1 + s.u(z)
    def se(s):
        k = s.ue(); return (k + 1) // 2 if k & 1 else -(k // 2)
