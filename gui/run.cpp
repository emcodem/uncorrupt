#include "run.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <utility>
using namespace uncorrupt;
namespace fs = std::filesystem;

std::string utf8(const std::wstring &s)
{
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}

std::wstring wide(const std::string &s)
{
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}

std::wstring extended(const std::wstring &path)
{
    if (path.empty() || path.starts_with(LR"(\\?\)")) return path;
    std::wstring full(GetFullPathNameW(path.c_str(), 0, nullptr, nullptr), L'\0');
    full.resize(GetFullPathNameW(path.c_str(), DWORD(full.size()), full.data(), nullptr));
    if (full.empty() || full.starts_with(LR"(\\.\)")) return path;
    return full.starts_with(LR"(\\)") ? LR"(\\?\UNC)" + full.substr(1) : LR"(\\?\)" + full;
}

std::wstring shown(const std::wstring &path)
{
    if (path.starts_with(LR"(\\?\UNC\)")) return L"\\" + path.substr(7);
    return path.starts_with(LR"(\\?\)") ? path.substr(4) : path;
}

std::wstring make_folder(const std::wstring &parent, const std::wstring &input)
{
    const std::wstring stem = fs::path(input).stem().wstring().substr(0, 200);      // names end at 255
    for (int n = 1; n < 1000; ++n) {
        const std::wstring dir = (fs::path(parent) / (stem + L" recovered" + (n > 1 ? L" " + std::to_wstring(n) : L""))).wstring();
        if (!CreateDirectoryW(dir.c_str(), nullptr)) { if (GetLastError() == ERROR_ALREADY_EXISTS) continue; return {}; }
        // Windows' protection against ransomware allows the folder but no files in it
        const HANDLE f = CreateFileW((dir + L"\\test.part").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return dir; }
        RemoveDirectoryW(dir.c_str());
        return {};
    }
    return {};
}

namespace {

bool look(const std::wstring &path, uint64_t &size, uint64_t &time)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return false;
    size = uint64_t(d.nFileSizeHigh) << 32 | d.nFileSizeLow;
    time = uint64_t(d.ftLastWriteTime.dwHighDateTime) << 32 | d.ftLastWriteTime.dwLowDateTime;
    return true;
}

}

Run::Run(Job j) : job(std::move(j)), thread([this] { work(); }) {}
Run::~Run() { stop(); thread.join(); }

void Run::again(const Hints &hints)
{
    { const std::lock_guard<std::mutex> hold(lock); next = hints; busy = true; }
    wake.notify_one();
}

void Run::stop()
{
    { const std::lock_guard<std::mutex> hold(lock); stopped = true; }
    wake.notify_one();
}

bool Run::wait(unsigned ms) { return WaitForSingleObject(thread.native_handle(), ms) == WAIT_OBJECT_0; }

void Run::work()
{
    struct Make {
        using Value = Json;
        const Job *job = nullptr;
        Json object() const { return Json::object(); }
        Json array() const { return Json::array(); }
        void push(Json &list, const Json &v) const { list.push(v); }
        std::string buffer(const std::vector<uint8_t> &v) const { return job->keep(v); }
    };
    const fs::path dir = job.folder;
    try {
        FileSource in(job.input);
        std::optional<FileSource> like;
        Options o;
        o.hints = job.hints; o.file = utf8(fs::path(job.input).filename().wstring());
        if (!job.reference.empty()) o.reference = &like.emplace(job.reference);
        Callbacks cb = Messages<Make>{job.emit, {&job}}.callbacks();
        cb.cancelled = [this] { return stopped.load(); };
        // Under another name until complete, so that whatever a crash leaves behind is no result
        Recovery r(in, o, cb, [this, open = folder(dir)](const std::string &name) {
            parts.push_back(name);
            Output out = open(name + ".part");
            out.name = name;
            return out;
        });
        for (std::optional<Hints> told;;) {
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            Report rep = told ? r.again(*told) : r.run();
            SetThreadExecutionState(ES_CONTINUOUS);
            if (!stopped) deliver(std::move(rep));
            std::unique_lock<std::mutex> hold(lock);
            busy = next.has_value();
            wake.wait(hold, [&] { return stopped || next; });
            if (stopped) break;
            told = std::exchange(next, {});
        }
    } catch (const std::exception &e) {
        Report rep;
        rep.status = "failed"; rep.error = e.what();
        if (!stopped) deliver(std::move(rep));
    }
    for (const std::string &name : parts) DeleteFileW((dir / wide(name + ".part")).c_str());
    RemoveDirectoryW(dir.c_str());                      // only if nothing is in it
    busy = false;
}

// Gives a complete file its name. Only a file that this run made before and nobody has changed since is replaced.
std::wstring Run::settle(const std::string &name)
{
    const fs::path part = fs::path(job.folder) / wide(name + ".part"), plain = wide(name);
    for (int n = 1; n < 1000; ++n) {
        const std::wstring to = (fs::path(job.folder) / (plain.stem().wstring() + (n > 1 ? L" " + std::to_wstring(n) : L"") + plain.extension().wstring())).wstring();
        uint64_t size = 0, time = 0;
        const bool there = look(to, size, time);
        const auto own = std::find_if(made.begin(), made.end(), [&](const Made &m) { return m.path == to && m.size == size && m.time == time; });
        if (there && own == made.end()) continue;
        if (MoveFileExW(part.c_str(), to.c_str(), there ? MOVEFILE_REPLACE_EXISTING : 0)) {
            if (own != made.end()) made.erase(own);
            if (look(to, size, time)) made.push_back({to, size, time});
            return to;
        }
        if (!there && GetLastError() != ERROR_ALREADY_EXISTS) break;       // else a player has it open: take another name
    }
    return {};
}

void Run::deliver(Report rep)
{
    Json files = Json::array();
    if (rep.ok()) {
        std::vector<std::string> outputs;
        for (const std::string &name : rep.outputs) {
            const std::wstring path = settle(name);
            uint64_t size = 0, time = 0;
            if (path.empty() || !look(path, size, time)) { rep.status = "failed"; rep.error = "cannot write " + name; break; }
            const std::wstring file = fs::path(path).filename().wstring();
            outputs.push_back(utf8(file));
            files.push(Json::object().set("name", utf8(file)).set("size", double(size)).set("url", job.serve(path)).set("folder", utf8(shown(job.folder))));
        }
        rep.outputs = outputs;
    }
    const std::string report = json(rep);
    if (rep.ok()) {
        std::ofstream f(fs::path(job.folder) / "report.json.part", std::ios::binary | std::ios::trunc);
        f << report;
        f.close();
        if (f) settle("report.json");                   // the page shows it anyway
        parts.push_back("report.json");
    }
    job.emit(Json::object().set("type", "done").set("report", report).set("files", files));
}
