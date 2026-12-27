"""Helper of saving.mjs: runs a browser on a desktop of its own, which nobody sees, and works its real "Save as" dialog there.
desktop.py PROGRAM ARGUMENT...   then one JSON list per line on standard input, each answered by one JSON line:
["dialog"] waits for a dialog, tells its title, suggested name and the kinds of files it can list, the present one first | ["save", PATH] ["cancel"] end it | ["answer", N] presses the
N-th button of the question on top of it, ["question"] waits for that one | ["none"] waits until no dialog is left
["lock", PATH] keeps other programs from writing or replacing a file, ["unlock"] ends that"""
import ctypes, json, subprocess, sys, time
from ctypes import wintypes as w
u, k = ctypes.WinDLL("user32", use_last_error=True), ctypes.WinDLL("kernel32", use_last_error=True)
u.CreateDesktopW.argtypes, u.CreateDesktopW.restype = [w.LPCWSTR, w.LPCWSTR, ctypes.c_void_p, w.DWORD, w.DWORD, ctypes.c_void_p], w.HANDLE
u.SetThreadDesktop.argtypes = [w.HANDLE]
u.SendMessageW.argtypes = u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, ctypes.c_void_p]
u.GetWindow.argtypes, u.GetWindow.restype = [w.HWND, w.UINT], w.HWND
u.GetDlgCtrlID.argtypes = u.GetWindowTextLengthW.argtypes = u.IsWindowVisible.argtypes = u.IsWindowEnabled.argtypes = [w.HWND]
k.CreateFileW.argtypes, k.CreateFileW.restype = [w.LPCWSTR, w.DWORD, w.DWORD, ctypes.c_void_p, w.DWORD, w.DWORD, w.HANDLE], w.HANDLE
k.CloseHandle.argtypes = [w.HANDLE]
EACH = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
WM_SETTEXT, WM_GETTEXT, BM_CLICK = 0x0C, 0x0D, 0xF5

class Startup(ctypes.Structure):
    _fields_ = [("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR), ("numbers", w.DWORD * 8), ("show", w.WORD), ("more", w.WORD), ("extra", ctypes.c_void_p), ("handles", w.HANDLE * 3)]
class Process(ctypes.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]

name = f"uncorrupt-test-{k.GetCurrentProcessId()}"
desktop = u.CreateDesktopW(name, None, None, 0, 0x10000000, None)
if not desktop or not u.SetThreadDesktop(desktop): raise ctypes.WinError(ctypes.get_last_error())

def children(parent=None):
    out = []
    call = EACH(lambda h, _: out.append(h) or True)
    u.EnumDesktopWindows(w.HANDLE(desktop), call, 0) if parent is None else u.EnumChildWindows(w.HWND(parent), call, 0)
    return out
def kind(h): b = ctypes.create_unicode_buffer(99); u.GetClassNameW(w.HWND(h), b, 99); return b.value
def text(h): b = ctypes.create_unicode_buffer(2000); u.SendMessageW(h, WM_GETTEXT, 2000, b); return b.value
def boxes(): return [h for h in children() if kind(h) == "#32770" and u.IsWindowVisible(h)]
def item(h, id, cls): return next((c for c in children(h) if u.GetDlgCtrlID(c) == id and kind(c) == cls), None)
def wait(f, seconds=8):
    end = time.time() + seconds
    while time.time() < end:
        if (r := f()): return r
        time.sleep(.05)
    raise TimeoutError("waited in vain; windows: " + str([(kind(h), text(h)) for h in children() if u.IsWindowVisible(h)]))
def chooser(): return next((h for h in boxes() if item(h, 1001, "Edit") and u.IsWindowEnabled(h)), None)
def question(): return next((h for h in boxes() if not item(h, 1001, "Edit")), None)
def buttons(h): return [c for c in children(h) if kind(c) == "Button" and u.IsWindowVisible(c)]

locked = []
def do(what, *a):
    if what == "dialog":
        h = wait(chooser); time.sleep(.3)
        def entries(c):
            for i in range(u.SendMessageW(c, 0x146, 0, None)):                      # CB_GETCOUNT, CB_GETLBTEXT
                b = ctypes.create_unicode_buffer(2000); u.SendMessageW(c, 0x148, i, b); yield b.value
        return {"title": text(h), "name": text(item(h, 1001, "Edit")), "lists": [e for c in children(h) if kind(c) == "ComboBox" and "(*" in text(c) for e in [text(c), *entries(c)]]}
    if what == "save":
        h = wait(chooser)
        u.SendMessageW(item(h, 1001, "Edit"), WM_SETTEXT, 0, ctypes.create_unicode_buffer(a[0]))
        u.PostMessageW(item(h, 1, "Button"), BM_CLICK, 0, None)
    elif what == "cancel": u.PostMessageW(item(wait(chooser), 2, "Button"), BM_CLICK, 0, None)
    elif what == "question":
        h = wait(question)
        return {"title": text(h), "buttons": [text(b) for b in wait(lambda: buttons(h))]}
    elif what == "answer": u.PostMessageW(wait(lambda: buttons(wait(question)))[a[0]], BM_CLICK, 0, None)
    elif what == "none": wait(lambda: not boxes())
    elif what == "lock":
        h = k.CreateFileW(a[0], 0x80000000, 1, None, 3, 0, None)
        if h == w.HANDLE(-1).value: raise ctypes.WinError(ctypes.get_last_error())
        locked.append(h)
    elif what == "unlock": k.CloseHandle(locked.pop())
    elif what == "windows": return [(kind(h), text(h), [(kind(c), u.GetDlgCtrlID(c), text(c)) for c in children(h)]) for h in children() if u.IsWindowVisible(h)]
    return "ok"

sys.stdin.reconfigure(encoding="utf8")
start, process = Startup(desktop=name), Process()
start.cb = ctypes.sizeof(start)
if not k.CreateProcessW(None, ctypes.create_unicode_buffer(subprocess.list2cmdline(sys.argv[1:])), None, None, False, 0, None, None, ctypes.byref(start), ctypes.byref(process)): raise ctypes.WinError(ctypes.get_last_error())
print(json.dumps({"pid": process.pid}), flush=True)
for line in sys.stdin:
    try: r = {"ok": do(*json.loads(line))}
    except Exception as e: r = {"error": f"{type(e).__name__}: {e}"}
    print(json.dumps(r), flush=True)
