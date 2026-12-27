// uncorrupt FILE: recover video from bytes whose container is broken or missing.
#include "recover.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
using namespace uncorrupt;
namespace fs = std::filesystem;

static const char *USAGE =
    "usage: uncorrupt FILE [options]\n"
    "Recovers video with its sound from a file whose container is broken or missing: H.264, HEVC,\n"
    "ProRes, Motion JPEG, MPEG-1, 2 and 4, H.263, VP8, VP9 and AV1.\n"
    "  -o DIR             where to put the result, default out/NAME\n"
    "  --video-only       leave the sound out\n"
    "  --sound-only       leave the pictures out\n"
    "  --width N --height N --fps N --tracks N --channels N --rate N\n"
    "                     what you know about the recording; dropped if the data says otherwise.\n"
    "                     Tracks are separate sounds side by side, channels are those of each track\n"
    "  --set NAME=VALUE   use this decoder setting instead of judging it, e.g. chroma_qp=-2;\n"
    "                     report.json lists the settings and the values worth trying\n"
    "  --reference FILE   a file that works, from the same camera or program: its settings are used if they fit\n"
    "  --ignore-headers   work out the decoder settings even if they are still in the file\n"
    "  --wav              also write the sound as audio.wav\n"
    "  --container KIND   mp4, mov or mkv for the new file; default: like FILE's name says, or else mkv\n"
    "  -v                 tell more about the search\n";

static int usage(const std::string &problem)
{
    fprintf(stderr, "uncorrupt: %s\n\n%s", problem.c_str(), USAGE);
    return 2;
}

static bool number(const std::string &s, double &v)
{
    char *e;
    v = strtod(s.c_str(), &e);
    return !s.empty() && !*e && v > -1e6 && v < 1e6;
}

static fs::path path(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

// Windows opens files with more than 260 characters in their path only if it is absolute and marked
static fs::path usable(const fs::path &p)
{
#ifdef _WIN32
    const std::wstring full = fs::absolute(p).wstring();      // a folder needs room for the names in it
    if (full.size() > 230 && !full.starts_with(LR"(\\?\)")) return full.starts_with(LR"(\\)") ? LR"(\\?\UNC)" + full.substr(1) : LR"(\\?\)" + full;
#endif
    return p;
}

static int run(const std::vector<std::string> &args)      // in UTF-8
{
    std::string file, out, like;
    Options o;
    Callbacks cb;
    Hints &h = o.hints;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        auto value = [&](std::string &to) { return i + 1 < args.size() && (to = args[++i], true); };
        std::string s;
        double v = 0;
        if (a == "-h" || a == "--help") { fputs(USAGE, stdout); return 0; }
        else if (a == "--video-only") h.video_only = true;
        else if (a == "--sound-only") h.sound_only = true;
        else if (a == "--ignore-headers") o.ignore_headers = true;
        else if (a == "--reference") { if (!value(like) || like.empty()) return usage(a + " needs a file"); }
        else if (a == "--wav") o.wav = true;
        else if (a == "--container") { if (!value(h.container) || (h.container != "mp4" && h.container != "mov" && h.container != "mkv")) return usage("--container needs mp4, mov or mkv"); }
        else if (a == "-v") cb.note = [](const std::string &s) { printf("  %s\n", s.c_str()); fflush(stdout); };
        else if (a == "-o" || a == "--out") { if (!value(out) || out.empty()) return usage(a + " needs a folder"); }
        else if (a == "--set") {
            const size_t k = value(s) ? s.find('=') : std::string::npos;
            if (k == std::string::npos || !number(s.substr(k + 1), v) || v != int(v)) return usage("--set needs NAME=VALUE with a whole number");
            h.set[s.substr(0, k)] = int(v);
        } else if (a == "--fps" || a == "--width" || a == "--height" || a == "--tracks" || a == "--channels" || a == "--rate") {
            if (!value(s) || !number(s, v) || v <= 0 || (a != "--fps" && v != int(v))) return usage(a + " needs a number");
            if (a == "--fps") h.fps = v;
            else (a == "--width" ? h.width : a == "--height" ? h.height : a == "--tracks" ? h.tracks : a == "--channels" ? h.channels : h.rate) = int(v);
        } else if (a.size() > 1 && a[0] == '-') return usage("unknown option " + a);
        else if (!file.empty()) return usage("only one file at a time");
        else file = a;
    }
    if (file.empty()) return usage("no file given");
    if (h.video_only && h.sound_only) return usage("--video-only and --sound-only exclude each other");

    const fs::path in = usable(path(file)), dir = usable(out.empty() ? fs::path("out") / in.stem() : path(out)), known = like.empty() ? fs::path() : usable(path(like));
    std::error_code e;
    if (!fs::is_regular_file(in, e)) { fprintf(stderr, "uncorrupt: cannot open %s\n", file.c_str()); return 2; }
    o.file = file;
    FileSource src(in);
    std::optional<FileSource> reference;
    if (!like.empty()) {
        if (!fs::is_regular_file(known, e)) { fprintf(stderr, "uncorrupt: cannot open %s\n", like.c_str()); return 2; }
        o.reference = &reference.emplace(known);
    }
    if (fs::equivalent(dir / "report.json", known, e) || fs::equivalent(dir / "report.json", in, e)) { fprintf(stderr, "uncorrupt: report.json would replace a file you gave me, choose another folder with -o\n"); return 2; }
    std::map<std::string, std::string> said;    // some findings only become more certain
    cb.found = [&](const char *key, const std::string &, Sure, const std::string &text) { if (std::exchange(said[key], text) != text) printf("%s\n", text.c_str()), fflush(stdout); };
    // no one to ask: suggestions are used, and report.json lists the alternatives
    Recovery r(src, o, cb, folder(dir, {in, known}));
    const Report rep = r.run();
    for (const std::string &u : rep.uncertain) printf("? %s\n", u.c_str());
    if (rep.ok()) {
        printf("recovered in %.1f s:", rep.seconds);
        for (const std::string &f : rep.outputs) printf(" %s", f.c_str());
        printf("\n");
    } else if (!rep.looks.empty()) printf("identified only: %s\n", file.c_str());
    else if (rep.status == "nothing found") printf("nothing found: no pictures and no sound I know in %s\n", file.c_str());
    fflush(stdout);
    if (!rep.error.empty()) fprintf(stderr, "uncorrupt: %s\n", rep.error.c_str());
    fs::create_directories(dir, e);
    std::ofstream f(dir / "report.json", std::ios::binary | std::ios::trunc);
    f << json(rep);
    f.close();
    if (!f) { fprintf(stderr, "uncorrupt: cannot write report.json\n"); return 2; }
    return rep.ok() ? 0 : rep.error.empty() ? 1 : 2;
}

static int guarded(const std::vector<std::string> &args)
{
    try { return run(args); }
    catch (const std::exception &e) { fprintf(stderr, "uncorrupt: %s\n", e.what()); return 2; }
}

#ifdef _WIN32
int wmain(int n, wchar_t **a)
{
    std::vector<std::string> args;
    for (int i = 1; i < n; ++i) {
        const int k = WideCharToMultiByte(CP_UTF8, 0, a[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(size_t(k > 0 ? k : 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, a[i], -1, s.data(), k, nullptr, nullptr);
        s.pop_back();
        args.push_back(s);
    }
    const UINT before = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    const int r = guarded(args);
    SetConsoleOutputCP(before);
    return r;
}
#else
int main(int n, char **a) { return guarded({a + 1, a + n}); }
#endif
