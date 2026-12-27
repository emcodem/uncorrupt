// The page of web/ in a window of its own, with the native engine: see page/window.js for the other side.
// Nothing here uses the network: every request of the page is answered from this program, everything else is refused.
#include "run.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <deque>
#include <fstream>
#include <map>
#include <sstream>
#include <utility>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
namespace fs = std::filesystem;

namespace {

constexpr wchar_t HOME[] = L"https://uncorrupt.example/", TITLE[] = L"uncorrupt";      // .example belongs to nobody
constexpr wchar_t POLICY[] = L"Content-Security-Policy: default-src 'none'; script-src 'self'; worker-src 'self'; connect-src 'self'; style-src 'self'; "
    L"img-src 'self' blob:; media-src 'self' blob:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\nX-Content-Type-Options: nosniff\r\nCache-Control: no-store\r\n";
constexpr UINT WM_DELIVER = WM_APP, WM_BEGIN = WM_APP + 1;
constexpr uint64_t PIECE = 4 << 20;             // of a video, per request of the player

HWND window;
ComPtr<ICoreWebView2Environment> environment;
ComPtr<ICoreWebView2Controller> controller;
ComPtr<ICoreWebView2> view;
std::wstring given;                             // file from the command line

// Switches for gui/test/run.mjs, which only the test program has
std::wstring test([[maybe_unused]] const wchar_t *name)
{
#ifdef UNCORRUPT_GUI_TEST
    wchar_t b[1024];
    const DWORD n = GetEnvironmentVariableW(name, b, 1024);
    if (n && n < 1024) return b;
#endif
    return {};
}

// For tests while somebody works on the same computer: the window is there and draws, but is not on the screen or in the taskbar and
// does not take the keyboard. A desktop of its own is no way to do that, WebView2 then does not find the window.
bool hidden() { return !test(L"UNCORRUPT_GUI_HIDDEN").empty(); }
void hide(HWND w)
{
    const BOOL on = TRUE;
    DwmSetWindowAttribute(w, DWMWA_CLOAK, &on, sizeof on);
    SetWindowLongPtrW(w, GWL_EXSTYLE, (GetWindowLongPtrW(w, GWL_EXSTYLE) & ~WS_EX_APPWINDOW) | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
}

// ---- what the page may fetch: pictures and sounds once, results as often as it likes ----

struct Shelf {
    std::mutex lock;
    int last = 0;
    std::map<std::string, std::vector<uint8_t>> data;
    std::map<std::string, std::wstring> files;
    std::string keep(std::vector<uint8_t> v)
    {
        const std::lock_guard<std::mutex> hold(lock);
        const std::string url = "data/" + std::to_string(++last);
        data[url] = std::move(v);
        return url;
    }
    std::string serve(const std::wstring &path)
    {
        const std::lock_guard<std::mutex> hold(lock);
        const std::string url = "file/" + std::to_string(++last);
        files[url] = path;
        return url;
    }
    std::vector<uint8_t> take(const std::string &url)
    {
        const std::lock_guard<std::mutex> hold(lock);
        const auto node = data.extract(url);
        return node ? std::move(node.mapped()) : std::vector<uint8_t>();
    }
    std::wstring path(const std::string &url)
    {
        const std::lock_guard<std::mutex> hold(lock);
        const auto i = files.find(url);
        return i == files.end() ? std::wstring() : i->second;
    }
    void clear() { const std::lock_guard<std::mutex> hold(lock); data.clear(); files.clear(); }
} shelf;

// ---- messages to the page: WebView2 wants them from the window's thread ----

std::mutex mail_lock;
std::deque<std::string> mail;

void post(const std::string &json)
{
    bool first;
    { const std::lock_guard<std::mutex> hold(mail_lock); first = mail.empty(); mail.push_back(json); }
    if (first) PostMessageW(window, WM_DELIVER, 0, 0);
}

void deliver()
{
    std::deque<std::string> all;
    { const std::lock_guard<std::mutex> hold(mail_lock); all.swap(mail); }
    for (const std::string &m : all) if (view) view->PostWebMessageAsJson(wide(m).c_str());
}

// ---- dialogs ----

int dialog(const wchar_t *head, const std::wstring &text, std::initializer_list<TASKDIALOG_BUTTON> buttons, PCWSTR icon = nullptr, int standard = 0)
{
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof c;
    c.hwndParent = window;
    c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    c.pszWindowTitle = TITLE; c.pszMainInstruction = head; c.pszContent = text.c_str(); c.pszMainIcon = icon;
    c.cButtons = UINT(buttons.size()); c.pButtons = buttons.begin(); c.nDefaultButton = standard;
    if (hidden()) c.pfCallback = [](HWND w, UINT m, WPARAM, LPARAM, LONG_PTR) { if (m == TDN_DIALOG_CONSTRUCTED) hide(w); return S_OK; };
    int button = IDCANCEL;
    TaskDialogIndirect(&c, &button, nullptr, nullptr);
    return button;
}

std::wstring choose_folder(const std::wstring &input)
{
    if (const std::wstring t = test(L"UNCORRUPT_GUI_FOLDER"); !t.empty()) return t == L"none" ? L"" : t;
    ComPtr<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return {};
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    d->SetTitle((L"I cannot write next to " + fs::path(input).filename().wstring() + L". Where should the result go?").c_str());
    d->SetOkButtonLabel(L"Save it here");
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (d->Show(window) != S_OK || FAILED(d->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    const std::wstring out = path;
    CoTaskMemFree(path);
    return out;
}

// ---- recoveries ----

struct Request { std::string run; std::wstring input, reference; uncorrupt::Hints hints; };
std::unique_ptr<Run> run;                       // of the file in the page
std::vector<std::unique_ptr<Run>> ending;       // stopped, but still in the middle of something
std::string run_id;                             // the page's number for it
std::optional<Request> request;

void stop()
{
    std::erase_if(ending, [](const std::unique_ptr<Run> &r) { return r->wait(0); });
    if (run) run->stop(), ending.push_back(std::move(run));
    request.reset();
}

std::string envelope(const std::string &id, const Json &message) { return "{\"run\":" + id + ",\"message\":" + message.text() + "}"; }

void begin()
{
    if (!request) return;
    const Request q = *std::exchange(request, {});
    if (q.input.empty()) {
        uncorrupt::Report r;
        r.status = "failed"; r.error = "cannot open the input file: Windows gives no path for it";
        return post(envelope(q.run, Json::object().set("type", "done").set("report", json(r)).set("files", Json::array())));
    }
    std::wstring dir = make_folder(fs::path(q.input).parent_path().wstring(), q.input);
    while (dir.empty()) {
        const std::wstring parent = choose_folder(q.input);
        if (parent.empty()) return post("{\"noFolder\":" + q.run + "}");
        dir = make_folder(extended(parent), q.input);
    }
    // The page may have gone on to something else while the dialog was open
    if (run_id != q.run) { RemoveDirectoryW(dir.c_str()); return; }
    ULARGE_INTEGER room{};
    std::error_code e;
    const uint64_t size = fs::file_size(q.input, e);
    if (!e && GetDiskFreeSpaceExW(dir.c_str(), &room, nullptr, nullptr) && room.QuadPart < size)
        post(envelope(q.run, Json::object().set("type", "note").set("text", "The disk has only " + std::to_string(room.QuadPart / 1000000) + " MB left. The result can need as much as the file itself.")));
    run = std::make_unique<Run>(Run::Job{q.input, q.reference, dir, q.hints, [id = q.run](const Json &m) { post(envelope(id, m)); },
        [](std::vector<uint8_t> v) { return shelf.keep(std::move(v)); }, [](const std::wstring &p) { return shelf.serve(p); }});
}

// name=value, one per line, as page/engine.js writes them. Unknown names are left out.
uncorrupt::Hints hints(const std::map<std::string, std::string> &m)
{
    uncorrupt::Hints h;
    auto number = [&](const char *name) { const auto i = m.find(name); return i == m.end() ? 0 : std::strtod(i->second.c_str(), nullptr); };
    auto whole = [&](const char *name) { return int(std::clamp(number(name), 0., 1e9)); };
    h.video_only = number("videoOnly") != 0; h.sound_only = number("soundOnly") != 0;
    h.width = whole("width"); h.height = whole("height"); h.tracks = whole("tracks"); h.channels = whole("channels"); h.rate = whole("rate");
    h.fps = number("fps");
    if (const auto i = m.find("codec"); i != m.end()) h.codec = i->second;
    if (const auto i = m.find("container"); i != m.end()) h.container = i->second;
    for (const auto &[k, v] : m) if (k.starts_with("set.")) h.set[k.substr(4)] = int(std::clamp(std::strtod(v.c_str(), nullptr), -1e9, 1e9));
    return h;
}

void show(const std::wstring &path, bool play)
{
    if (path.empty()) return;
    HRESULT r = E_FAIL;
    if (play) r = reinterpret_cast<INT_PTR>(ShellExecuteW(window, L"open", shown(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32 ? S_OK : E_FAIL;
    else if (PIDLIST_ABSOLUTE id = nullptr; SUCCEEDED(r = SHParseDisplayName(shown(path).c_str(), nullptr, &id, 0, nullptr))) {
        r = SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
        CoTaskMemFree(id);
    }
    if (FAILED(r)) dialog(play ? L"Windows has no program for this file" : L"I cannot open the folder", shown(path), {{IDOK, L"OK"}});
}

// The page gets name and size of the file from the command line, and says "given" when it wants to start with it
void send_given()
{
    if (given.empty()) return;
    std::error_code e;
    const uint64_t size = fs::file_size(given, e);
    const std::string name = utf8(fs::path(given).filename().wstring());
    post((e ? Json::object().set("missing", name) : Json::object().set("open", name).set("size", double(size))).text());
}

HRESULT heard(ICoreWebView2WebMessageReceivedEventArgs *a)
{
    PWSTR text = nullptr;
    if (FAILED(a->TryGetWebMessageAsString(&text)) || !text) return S_OK;
    std::istringstream lines(utf8(text));
    CoTaskMemFree(text);
    std::string what;
    std::getline(lines, what);
    std::map<std::string, std::string> m;
    for (std::string line; std::getline(lines, line);) if (const size_t k = line.find('='); k != std::string::npos) m[line.substr(0, k)] = line.substr(k + 1);
    if (what == "hello") send_given();
    else if (what == "stop") stop(), run_id.clear();
    else if (what == "again") { if (run && m["run"] == run_id) run->again(hints(m)); }
    else if (what == "play" || what == "folder") show(shelf.path(m["url"]), what == "play");
    else if (what == "start") {
        stop();
        shelf.clear();
        std::vector<std::wstring> paths(m.count("given") ? 1 : 0, given);
        ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> more;
        ComPtr<ICoreWebView2ObjectCollectionView> list;
        UINT32 n = 0;
        if (SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&more))) && SUCCEEDED(more->get_AdditionalObjects(&list)) && list) list->get_Count(&n);
        for (UINT32 i = 0; i < n; ++i) {
            ComPtr<IUnknown> x;
            ComPtr<ICoreWebView2File> file;
            PWSTR path = nullptr;
            if (SUCCEEDED(list->GetValueAtIndex(i, &x)) && x && SUCCEEDED(x.As(&file)) && SUCCEEDED(file->get_Path(&path)) && path) paths.push_back(extended(path));
            else paths.emplace_back();
            CoTaskMemFree(path);
        }
        paths.resize(2);
        run_id = std::to_string(std::atoi(m["run"].c_str()));
        request = Request{run_id, paths[0], paths[1], hints(m)};
        PostMessageW(window, WM_BEGIN, 0, 0);           // a dialog must not open inside this call
    }
    return S_OK;
}

// ---- requests of the page ----

const wchar_t *type(const std::wstring &path)
{
    static const std::map<std::wstring, const wchar_t *> types{{L".html", L"text/html; charset=utf-8"}, {L".js", L"text/javascript; charset=utf-8"}, {L".css", L"text/css; charset=utf-8"}, {L".svg", L"image/svg+xml"},
        {L".mp4", L"video/mp4"}, {L".mkv", L"video/x-matroska"}, {L".mov", L"video/quicktime"}, {L".m4a", L"audio/mp4"}, {L".mka", L"audio/x-matroska"}};
    const auto i = types.find(fs::path(path).extension().wstring());
    return i == types.end() ? L"application/octet-stream" : i->second;
}

HRESULT serve(ICoreWebView2WebResourceRequestedEventArgs *a)
{
    ComPtr<ICoreWebView2WebResourceRequest> q;
    PWSTR address = nullptr;
    if (FAILED(a->get_Request(&q)) || FAILED(q->get_Uri(&address))) return S_OK;
    std::wstring url = address;
    CoTaskMemFree(address);
    if (url.starts_with(L"blob:") || url.starts_with(L"data:")) return S_OK;
    int status = 200;
    std::wstring head = POLICY;
    std::vector<uint8_t> body;
    bool ok = false;
    if (url.starts_with(HOME)) {
        url = url.substr(std::size(HOME) - 1);
        url = url.substr(0, url.find_first_of(L"?#"));
        if (url.empty()) url = L"index.html";
        if (url.starts_with(L"data/")) body = shelf.take(utf8(url)), ok = !body.empty();
        else if (const std::wstring path = shelf.path(utf8(url)); !path.empty()) {
            // A player asks for "from here to the end": it gets one piece and asks again
            ComPtr<ICoreWebView2HttpRequestHeaders> h;
            PWSTR range = nullptr;
            unsigned long long from = 0, to = ~0ull;
            if (SUCCEEDED(q->get_Headers(&h)) && SUCCEEDED(h->GetHeader(L"Range", &range)) && range) (void)swscanf_s(range, L"bytes=%llu-%llu", &from, &to);
            CoTaskMemFree(range);
            std::ifstream f(fs::path(path), std::ios::binary | std::ios::ate);
            const uint64_t size = f ? uint64_t(f.tellg()) : 0;
            url = path;
            if (from < size) {
                to = std::min({uint64_t(to), size - 1, from + PIECE - 1});
                body.resize(size_t(to - from + 1));
                f.seekg(std::streamoff(from));
                ok = bool(f.read(reinterpret_cast<char *>(body.data()), std::streamsize(body.size())));
                status = 206;
                head += L"Accept-Ranges: bytes\r\nContent-Range: bytes " + std::to_wstring(from) + L"-" + std::to_wstring(to) + L"/" + std::to_wstring(size) + L"\r\n";
            }
        } else if (const HRSRC r = FindResourceW(nullptr, (L"page/" + url).c_str(), RT_RCDATA)) {
            const auto *p = static_cast<const uint8_t *>(LockResource(LoadResource(nullptr, r)));
            const DWORD n = SizeofResource(nullptr, r);
            ok = true;
            if (!url.starts_with(L"licenses/")) body.assign(p, p + n);
            else {                                      // plain text would have no way back
                std::string s = R"(<!DOCTYPE html><html lang="en"><meta charset="utf-8"><title>uncorrupt</title><link rel="stylesheet" href="../style.css"><main class="legal"><p><a href="../licenses.html">Back</a></p><pre>)";
                for (const uint8_t *c = p; c < p + n; ++c) if (*c == '<') s += "&lt;"; else if (*c == '&') s += "&amp;"; else s += char(*c);
                s += "</pre></main></html>";
                body.assign(s.begin(), s.end());
                url = L"text.html";
            }
        }
        head += std::wstring(L"Content-Type: ") + type(url) + L"\r\n";
    }
    if (!ok) status = 404, body.clear();
    head += L"Content-Length: " + std::to_wstring(body.size());
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(body.data(), UINT(body.size())));
    ComPtr<ICoreWebView2WebResourceResponse> answer;
    if (SUCCEEDED(environment->CreateWebResourceResponse(stream.Get(), status, status == 404 ? L"Not Found" : status == 206 ? L"Partial Content" : L"OK", head.c_str(), &answer))) a->put_Response(answer.Get());
    return S_OK;
}

// ---- the window ----

bool dark()
{
    if (const std::wstring t = test(L"UNCORRUPT_GUI_THEME"); !t.empty()) return t == L"dark";
    DWORD light = 1, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    return !light;
}

void colours()
{
    const BOOL d = dark();
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &d, sizeof d);
    // What shows before the page is there: its --stage colour
    ComPtr<ICoreWebView2Controller2> c;
    if (controller && SUCCEEDED(controller.As(&c))) c->put_DefaultBackgroundColor(d ? COREWEBVIEW2_COLOR{255, 10, 52, 56} : COREWEBVIEW2_COLOR{255, 13, 74, 79});
}

void fit()
{
    RECT r;
    GetClientRect(window, &r);
    if (controller) controller->put_Bounds(r);
}

void full(bool on)      // a video fills the screen
{
    static WINDOWPLACEMENT before{sizeof before, 0, 0, {}, {}, {}};
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if (on == !(style & WS_OVERLAPPEDWINDOW)) return;
    if (on) {
        MONITORINFO m{sizeof m, {}, {}, 0};
        GetWindowPlacement(window, &before);
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
        SetWindowLongPtrW(window, GWL_STYLE, style & ~LONG_PTR(WS_OVERLAPPEDWINDOW));
        SetWindowPos(window, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top, m.rcMonitor.right - m.rcMonitor.left, m.rcMonitor.bottom - m.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(window, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(window, &before);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
}

fs::path home()         // for the size of the window and what WebView2 keeps
{
    if (const std::wstring t = test(L"UNCORRUPT_GUI_DATA"); !t.empty()) return t;
    PWSTR p = nullptr;
    fs::path out = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) ? fs::path(p) / TITLE : fs::temp_directory_path() / TITLE;
    CoTaskMemFree(p);
    return out;
}

void remember()
{
    WINDOWPLACEMENT p{sizeof p, 0, 0, {}, {}, {}};
    if (!GetWindowPlacement(window, &p)) return;
    const RECT &r = p.rcNormalPosition;
    std::error_code e;
    fs::create_directories(home(), e);
    std::ofstream(home() / "window.txt", std::ios::trunc) << r.left << ' ' << r.top << ' ' << r.right << ' ' << r.bottom << ' ' << (p.showCmd == SW_SHOWMAXIMIZED || p.flags & WPF_RESTORETOMAXIMIZED) << '\n';
}

void place(int show)
{
    WINDOWPLACEMENT p{sizeof p, 0, UINT(show), {}, {}, {}};
    RECT &r = p.rcNormalPosition;
    bool large = false;
    std::ifstream f(home() / "window.txt");
    if (f >> r.left >> r.top >> r.right >> r.bottom >> large && r.right - r.left >= 200 && r.bottom - r.top >= 200) {
        if (large && show != SW_SHOWMINIMIZED && show != SW_SHOWMINNOACTIVE) p.showCmd = SW_SHOWMAXIMIZED;
        SetWindowPlacement(window, &p);                 // Windows brings it back if that screen is gone
        return;
    }
    MONITORINFO m{sizeof m, {}, {}, 0};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
    const RECT &w = m.rcWork;
    const int dpi = int(GetDpiForWindow(window)), cx = std::min(MulDiv(1240, dpi, 96), int(w.right - w.left)), cy = std::min(MulDiv(860, dpi, 96), int(w.bottom - w.top));
    SetWindowPos(window, nullptr, (w.left + w.right - cx) / 2, (w.top + w.bottom - cy) / 2, cx, cy, SWP_NOZORDER);
    ShowWindow(window, show);
}

void fail(const wchar_t *head, HRESULT r)
{
    wchar_t code[32];
    swprintf_s(code, L"0x%08X", unsigned(r));
    dialog(head, std::wstring(L"The part of Windows that shows the window's contents (WebView2) reported ") + code + L". Starting the computer again or updating Microsoft Edge may help.", {{IDOK, L"Close"}}, TD_ERROR_ICON);
    DestroyWindow(window);
}

// Everything a browser has that this window should not
void restrict()
{
    ComPtr<ICoreWebView2Settings> s;
    if (FAILED(view->get_Settings(&s))) return;
    s->put_AreDevToolsEnabled(!test(L"UNCORRUPT_GUI_PORT").empty());
    s->put_AreHostObjectsAllowed(FALSE);
    s->put_IsStatusBarEnabled(FALSE);
    s->put_IsBuiltInErrorPageEnabled(FALSE);
    if (ComPtr<ICoreWebView2Settings3> x; SUCCEEDED(s.As(&x))) x->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    if (ComPtr<ICoreWebView2Settings4> x; SUCCEEDED(s.As(&x))) x->put_IsPasswordAutosaveEnabled(FALSE), x->put_IsGeneralAutofillEnabled(FALSE);
    if (ComPtr<ICoreWebView2Settings6> x; SUCCEEDED(s.As(&x))) x->put_IsSwipeNavigationEnabled(FALSE);
    if (ComPtr<ICoreWebView2Settings8> x; SUCCEEDED(s.As(&x))) x->put_IsReputationCheckingRequired(FALSE);      // would ask Microsoft about addresses

    EventRegistrationToken t;
    const auto leave = Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *a) {
        PWSTR url = nullptr;
        a->get_Uri(&url);
        if (!url || !std::wstring(url).starts_with(HOME)) a->put_Cancel(TRUE);
        else stop();                                    // the page that asked for it is gone
        CoTaskMemFree(url);
        return S_OK;
    });
    view->add_NavigationStarting(leave.Get(), &t);
    view->add_FrameNavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *a) { return a->put_Cancel(TRUE); }).Get(), &t);
    view->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *a) { return a->put_Handled(TRUE); }).Get(), &t);
    view->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>([](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *a) { return a->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY); }).Get(), &t);
    if (ComPtr<ICoreWebView2_4> x; SUCCEEDED(view.As(&x)))
        x->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>([](ICoreWebView2 *, ICoreWebView2DownloadStartingEventArgs *a) { a->put_Handled(TRUE); return a->put_Cancel(TRUE); }).Get(), &t);
    // Of the menu on the right mouse button only what helps with text
    if (ComPtr<ICoreWebView2_11> x; SUCCEEDED(view.As(&x)))
        x->add_ContextMenuRequested(Callback<ICoreWebView2ContextMenuRequestedEventHandler>([](ICoreWebView2 *, ICoreWebView2ContextMenuRequestedEventArgs *a) {
            ComPtr<ICoreWebView2ContextMenuItemCollection> items;
            UINT32 n = 0, left = 0;
            if (FAILED(a->get_MenuItems(&items))) return a->put_Handled(TRUE);
            items->get_Count(&n);
            while (n--) {
                ComPtr<ICoreWebView2ContextMenuItem> item;
                PWSTR name = nullptr;
                if (SUCCEEDED(items->GetValueAtIndex(n, &item))) item->get_Name(&name);
                const std::wstring s = name ? name : L"";
                CoTaskMemFree(name);
                if (s == L"copy" || s == L"cut" || s == L"paste" || s == L"selectAll") ++left;
                else items->RemoveValueAtIndex(n);
            }
            return left ? S_OK : a->put_Handled(TRUE);
        }).Get(), &t);
}

HRESULT ready(HRESULT r, ICoreWebView2Controller *c)
{
    if (!IsWindow(window)) return S_OK;
    if (FAILED(r)) return fail(L"The window cannot be shown", r), S_OK;
    controller = c;
    controller->get_CoreWebView2(&view);
    ComPtr<ICoreWebView2_22> web;                       // the newest thing used here: requests of workers
    if (FAILED(view.As(&web))) return fail(L"Microsoft Edge WebView2 is too old", E_NOINTERFACE), S_OK;
    restrict();
    colours();
    fit();
    if (const std::wstring theme = test(L"UNCORRUPT_GUI_THEME"); !theme.empty()) {
        ComPtr<ICoreWebView2Profile> p;
        if (SUCCEEDED(web->get_Profile(&p))) p->put_PreferredColorScheme(theme == L"dark" ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);
    }
    EventRegistrationToken t;
    web->AddWebResourceRequestedFilterWithRequestSourceKinds(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
    view->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>([](ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *a) { return serve(a); }).Get(), &t);
    view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *a) { return heard(a); }).Get(), &t);
    view->add_ContainsFullScreenElementChanged(Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>([](ICoreWebView2 *w, IUnknown *) {
        BOOL on = FALSE;
        w->get_ContainsFullScreenElement(&on);
        full(on);
        return S_OK;
    }).Get(), &t);
    view->add_DocumentTitleChanged(Callback<ICoreWebView2DocumentTitleChangedEventHandler>([](ICoreWebView2 *w, IUnknown *) {
        PWSTR title = nullptr;
        if (SUCCEEDED(w->get_DocumentTitle(&title)) && title) SetWindowTextW(window, title);
        CoTaskMemFree(title);
        return S_OK;
    }).Get(), &t);
    view->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>([](ICoreWebView2 *w, ICoreWebView2ProcessFailedEventArgs *a) {
        COREWEBVIEW2_PROCESS_FAILED_KIND kind;
        a->get_ProcessFailedKind(&kind);
        if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) { controller = nullptr; view = nullptr; PostMessageW(window, WM_CLOSE, 1, 0); }
        else if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) w->Reload();
        return S_OK;
    }).Get(), &t);
    view->Navigate(HOME);
    if (!hidden()) controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    return S_OK;
}

HRESULT start_view()
{
    const auto o = Make<CoreWebView2EnvironmentOptions>();
    // No updates of components, no name of a computer is ever looked up
    std::wstring arguments = L"--disable-background-networking --disable-component-update --no-proxy-server --host-resolver-rules=\"MAP * ~NOTFOUND\"";
    if (const std::wstring port = test(L"UNCORRUPT_GUI_PORT"); !port.empty()) arguments += L" --remote-debugging-port=" + port;
    o->put_AdditionalBrowserArguments(arguments.c_str());
    o->put_TargetCompatibleBrowserVersion(L"122.0.2365.46");
    o->put_IsCustomCrashReportingEnabled(TRUE);         // crash reports stay here
    return CreateCoreWebView2EnvironmentWithOptions(nullptr, (home() / "WebView2").c_str(), o.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT r, ICoreWebView2Environment *e) {
            if (!IsWindow(window)) return S_OK;
            if (FAILED(r)) return fail(L"The window cannot be shown", r), S_OK;
            environment = e;
            return e->CreateCoreWebView2Controller(window, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(ready).Get());
        }).Get());
}

LRESULT CALLBACK handle(HWND w, UINT m, WPARAM a, LPARAM b)
{
    switch (m) {
    case WM_DELIVER: deliver(); return 0;
    case WM_BEGIN: begin(); return 0;
    case WM_SIZE: fit(); return 0;
    case WM_MOVE: case WM_MOVING: if (controller) controller->NotifyParentWindowPositionChanged(); break;
    case WM_SETFOCUS: if (controller) controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return 0;
    case WM_SETTINGCHANGE: if (b && !wcscmp(reinterpret_cast<const wchar_t *>(b), L"ImmersiveColorSet")) colours(); break;
    case WM_DPICHANGED: {
        const RECT &r = *reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        const int dpi = int(GetDpiForWindow(w));
        reinterpret_cast<MINMAXINFO *>(b)->ptMinTrackSize = {MulDiv(420, dpi, 96), MulDiv(420, dpi, 96)};
        return 0;
    }
    case WM_CLOSE:
        if (static bool asking = false; !a && run && run->working()) {
            if (asking) return 0;
            asking = true;
            const int k = dialog(L"Stop the recovery?", L"I am still working on the file. If you close the window now, that work is lost. Your file stays as it is.", {{IDOK, L"Stop and close"}, {IDCANCEL, L"Keep working"}}, TD_WARNING_ICON, IDCANCEL);
            asking = false;
            if (k != IDOK) return 0;
        }
        full(false);
        remember();
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_as)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (int n = 0; PWSTR *args = CommandLineToArgvW(GetCommandLineW(), &n)) {
        if (n > 1) given = extended(args[1]);
        LocalFree(args);
    }
    // A recovery runs for minutes behind other windows, where Windows would otherwise move it to the slow cores
    PROCESS_POWER_THROTTLING_STATE fast{PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &fast, sizeof fast);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = handle; c.hInstance = instance; c.lpszClassName = L"uncorrupt.window";
    c.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED));
    c.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = CreateSolidBrush(dark() ? RGB(20, 25, 26) : RGB(255, 255, 255));
    RegisterClassExW(&c);
    if (hidden()) SetWindowsHookExW(WH_CBT, [](int n, WPARAM a, LPARAM b) -> LRESULT { return n == HCBT_ACTIVATE ? 1 : CallNextHookEx(nullptr, n, a, b); }, nullptr, GetCurrentThreadId());      // no window becomes the active one
    window = CreateWindowExW(0, c.lpszClassName, TITLE, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    PWSTR version = nullptr;
    const std::wstring other = test(L"UNCORRUPT_GUI_RUNTIME");
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(other.empty() ? nullptr : other.c_str(), &version)) || !version) {
        if (dialog(L"Microsoft Edge WebView2 is missing", L"This program shows its window with the WebView2 Runtime, which is normally part of Windows 11 and of Microsoft Edge. "
            L"You get it free of charge from Microsoft:\n\nhttps://developer.microsoft.com/microsoft-edge/webview2/", {{IDYES, L"Open that page"}, {IDCANCEL, L"Close"}}, TD_ERROR_ICON) == IDYES)
            ShellExecuteW(nullptr, L"open", L"https://developer.microsoft.com/microsoft-edge/webview2/", nullptr, nullptr, SW_SHOWNORMAL);
        return 1;
    }
    CoTaskMemFree(version);
    colours();
    if (hidden()) hide(window);
    place(hidden() ? SW_SHOWNOACTIVATE : show_as);
    if (const HRESULT r = start_view(); FAILED(r)) fail(L"The window cannot be shown", r);
    for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }

    // The window is gone. A stopped run ends at its next check and clears up behind itself.
    if (controller) controller->Close();
    stop();
    for (const auto &r : ending) if (!r->wait(60000)) TerminateProcess(GetCurrentProcess(), 1);
    ending.clear();
    view = nullptr; controller = nullptr; environment = nullptr;
    CoUninitialize();
    return 0;
}
