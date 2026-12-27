"""Helper of run.mjs for what lies outside the page. window.py list|close|size X Y W H|click ID|shot FILE|plain  PID
Only touches windows of that process."""
import ctypes, struct, sys, zlib
from ctypes import wintypes as w
u, g = ctypes.windll.user32, ctypes.windll.gdi32
u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u.PostMessageW.argtypes = u.SendMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
for f, a in ((g.CreateCompatibleDC, [w.HDC]), (g.CreateCompatibleBitmap, [w.HDC, w.INT, w.INT]), (g.SelectObject, [w.HDC, w.HGDIOBJ])): f.argtypes, f.restype = a, w.HGDIOBJ
g.GetDIBits.argtypes = [w.HDC, w.HBITMAP, w.UINT, w.UINT, ctypes.c_void_p, ctypes.c_void_p, w.UINT]
u.GetDC.restype = w.HDC; u.PrintWindow.argtypes = [w.HWND, w.HDC, w.UINT]

def windows(pid):
    out = []
    def each(h, _):
        p = w.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(h):
            c, t = ctypes.create_unicode_buffer(99), ctypes.create_unicode_buffer(300)
            u.GetClassNameW(h, c, 99); u.GetWindowTextW(h, t, 300)
            r = w.RECT(); u.GetWindowRect(h, ctypes.byref(r))
            out.append((h, c.value, t.value, r.left, r.top, r.right - r.left, r.bottom - r.top))
        return True
    u.EnumWindows(ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)(each), 0)
    return out

def shot(h, x, y, path):
    dc = u.GetDC(None); m = g.CreateCompatibleDC(dc); b = g.CreateCompatibleBitmap(dc, x, y); g.SelectObject(m, b)
    u.PrintWindow(h, m, 2)
    head = struct.pack("<IiiHHIIiiII", 40, x, -y, 1, 32, 0, 0, 0, 0, 0, 0); data = ctypes.create_string_buffer(x * y * 4)
    g.GetDIBits(m, b, 0, y, data, ctypes.create_string_buffer(head, 60), 0)
    d = bytearray(data.raw); d[0::4], d[2::4] = d[2::4], d[0::4]; d[3::4] = b"\xff" * (x * y)
    rows = b"".join(b"\0" + bytes(d[i * x * 4:(i + 1) * x * 4]) for i in range(y))
    part = lambda t, v: struct.pack(">I", len(v)) + t + v + struct.pack(">I", zlib.crc32(t + v))
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", x, y, 8, 6, 0, 0, 0)) + part(b"IDAT", zlib.compress(rows, 6)) + part(b"IEND", b""))

def plain(pid):
    """An administrator's right to restore files ignores what a folder forbids. Takes it from the process."""
    k, a = ctypes.WinDLL("kernel32", use_last_error=True), ctypes.WinDLL("advapi32", use_last_error=True)
    k.OpenProcess.restype = w.HANDLE; a.OpenProcessToken.argtypes = [w.HANDLE, w.DWORD, ctypes.POINTER(w.HANDLE)]
    a.AdjustTokenPrivileges.argtypes = [w.HANDLE, w.BOOL, ctypes.c_void_p, w.DWORD, ctypes.c_void_p, ctypes.c_void_p]
    token = w.HANDLE()
    if not a.OpenProcessToken(k.OpenProcess(0x1000, False, pid), 0x28, ctypes.byref(token)): raise ctypes.WinError(ctypes.get_last_error())
    for right in (17, 18): a.AdjustTokenPrivileges(token, False, struct.pack("<IIII", 1, right, 0, 0), 0, None, None)      # SeBackup, SeRestore

what, *rest, pid = sys.argv[1:]
all = windows(int(pid)); main = [x for x in all if x[1] == "uncorrupt.window"]; box = [x for x in all if x[1] == "#32770"]
sys.stdout.reconfigure(encoding="utf8")
if what == "list": print("\n".join("|".join(map(str, x[1:])) for x in all))
elif what == "close": u.PostMessageW(main[0][0], 0x10, 0, 0)
elif what == "plain": plain(int(pid))
elif what == "size": u.SetWindowPos(main[0][0], None, *map(int, rest), 0x14)
elif what == "click": u.PostMessageW(box[0][0], 0x400 + 102, int(rest[0]), 0)      # TDM_CLICK_BUTTON
elif what == "shot": h = (box or main)[0]; shot(h[0], h[5], h[6], rest[0])
