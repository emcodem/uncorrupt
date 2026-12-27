// Test of file access and of both libraries inside a browser worker, driven by web/build/test/worker.js.
// Every function returns 0 or prints the problem and returns 1.
#include "analysis/h264.h"
#include "analysis/infer.h"
#include "browser_file.h"
#include "media.h"
#include <cstdio>
#include <emscripten.h>
#include <exception>
#include <unistd.h>
#include <fcntl.h>

using namespace uncorrupt;

template <class F> static int guarded(F f)
{
    try { return f(); } catch (const std::exception &e) { std::printf("exception: %s\n", e.what()); return 1; }
}
static uint32_t sum(const uint8_t *p, size_t n, uint32_t h = 2166136261u) { for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u; return h; }
static uint8_t pattern(uint64_t at) { const uint64_t x = at * 0x9E3779B97F4A7C15ull; return uint8_t(x >> 56 ^ at >> 32); }

extern "C" {

// Checksum of a part of the input, read with the given piece size
EMSCRIPTEN_KEEPALIVE uint32_t probe_sum(int id, double from, double to, int piece)
{
    uint32_t h = 0;
    guarded([&] {
        BrowserFile f(id);
        std::vector<uint8_t> b(size_t(piece), uint8_t(0));
        h = 2166136261u;
        for (uint64_t at = uint64_t(from); at < uint64_t(to);) {
            const size_t n = f.read(at, b.data(), size_t(std::min<uint64_t>(uint64_t(piece), uint64_t(to) - at)));
            if (!n) break;
            h = sum(b.data(), n, h); at += n;
        }
        return 0;
    });
    return h;
}

EMSCRIPTEN_KEEPALIVE double probe_read_all(int id, int piece)      // bytes read
{
    double done = 0;
    guarded([&] {
        BrowserFile f(id);
        std::vector<uint8_t> b(size_t(piece), uint8_t(0));
        for (size_t n; (n = f.read(uint64_t(done), b.data(), b.size())); ) done += double(n);
        return 0;
    });
    return done;
}

// Finds the pictures of an H.264 1920x1080 stream (corpus/broken/nvenc.bin, alone or somewhere in a big file), judges
// them and writes them to path.
EMSCRIPTEN_KEEPALIVE int probe_recover(int id, const char *path)
{
    return guarded([&] {
        BrowserFile f(id);
        const double t0 = emscripten_get_now();
        const std::vector<Unit> units = length_prefixed(f);
        const double t1 = emscripten_get_now();
        std::vector<Slice> slices;
        std::vector<Unit> used;
        for (const Unit &u : units) { const Slice s = read_slice(f, u); if (AVC.vcl(s.header) && u.size > 1) { slices.push_back(s); used.push_back(u); } }
        const std::vector<Guess> g = infer(slices);
        if (g.empty()) { std::printf("no settings\n"); return 1; }
        const double t2 = emscripten_get_now();
        Config c = g[0].cfg;
        c.width_mbs = 120; c.height_mbs = 68; c.crop_bottom = 8; c.nref0 = 3;      // what only trial decoding tells
        std::vector<Slice> firsts;
        std::vector<std::vector<uint8_t>> bytes;
        std::vector<media::Picture> pics;
        const std::vector<Picture> groups = pictures(slices);
        for (const Picture &p : groups) {
            firsts.push_back(slices[p.first]);
            pics.emplace_back();
            for (size_t i = p.first; i < p.first + p.count; ++i) {
                bytes.emplace_back(size_t(used[i].size));
                f.read(used[i].data(), bytes.back().data(), bytes.back().size());
                pics.back().push_back(bytes.back());
            }
        }
        const std::vector<size_t> o = order(firsts, c);
        const std::vector<int64_t> shown(o.begin(), o.end());
        c.reorder = int(media::reorder_delay(shown));
        const std::vector<uint8_t> headers = c.headers();
        const double t3 = emscripten_get_now();
        const media::Verdict v = media::judge(headers, c.width_mbs, c.height_mbs, pics);
        const double t4 = emscripten_get_now();
        media::VideoSource video;
        video.headers = headers; video.order = shown; video.fps = {30, 1};
        video.picture = [&](size_t i, media::Picture &out) { out = pics[i]; return true; };
        const media::Written w = media::write(path, video);
        const double t5 = emscripten_get_now();
        std::printf("units %zu first %llu pictures %zu frames %d bad %d concealed %lld errors %lld written %zu %s\n", units.size(), units.empty() ? 0ull : (unsigned long long)units[0].pos,
                    pics.size(), v.frames, v.bad_frames, (long long)v.concealed, (long long)v.errors, w.pictures, w.error.c_str());
        std::printf("ms: scan %.0f settings %.0f load %.0f judge %.0f write %.0f\n", t1 - t0, t2 - t1, t3 - t2, t4 - t3, t5 - t4);
        return int(!w.error.empty() || !v.clean());
    });
}

EMSCRIPTEN_KEEPALIVE int probe_pattern(double at) { return pattern(uint64_t(at)); }

// Writes size bytes in pieces like a container writer does, then goes back and changes the first 8 and the 8 across the middle.
// Returns the errno, 0 if all went well.
EMSCRIPTEN_KEEPALIVE int probe_write(const char *path, double size, int piece)
{
    const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return errno;
    std::vector<uint8_t> b(size_t(piece), uint8_t(0));
    auto put = [&](size_t n) { for (size_t i = 0; i < n;) { const ssize_t k = write(fd, b.data() + i, n - i); if (k <= 0) return errno ? errno : EIO; i += size_t(k); } return 0; };
    int e = 0;
    const uint64_t all = uint64_t(size);
    // Only the first and last MB carry the pattern, computing it everywhere would be most of the time
    for (uint64_t at = 0; at < all && !e; at += b.size()) {
        const size_t n = size_t(std::min<uint64_t>(b.size(), all - at));
        if (at < 1 << 20 || at + (1 << 20) > all) for (size_t i = 0; i < n; ++i) b[i] = pattern(at + i);
        else if (at - b.size() < 1 << 20) std::fill(b.begin(), b.end(), uint8_t(7));
        e = put(n);
    }
    for (uint64_t at : {uint64_t(0), all / 2 - 4}) {
        if (e || lseek(fd, off_t(at), SEEK_SET) != off_t(at)) { e = e ? e : errno; break; }
        b.assign({'c', 'h', 'a', 'n', 'g', 'e', 'd', '!'});
        e = put(8);
    }
    uint8_t back[8] = {};
    if (!e && (lseek(fd, off_t(all / 2 - 4), SEEK_SET) < 0 || read(fd, back, 8) != 8 || back[7] != '!' || lseek(fd, 0, SEEK_END) != off_t(all))) e = EIO;
    close(fd);
    return e;
}

}
