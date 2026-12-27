// Motion JPEG: complete JPEG pictures one after the other, with sound between them.
#include "clip.h"
#include <map>

namespace uncorrupt {
namespace {

struct Jpeg { uint64_t end = 0; uint32_t size = 0; };      // size: height and width as stored

bool starts(const uint8_t *b) { return b[1] == 0xd8 && b[2] == 0xff && (b[3] == 0xdb || b[3] == 0xe0 || b[3] == 0xe1 || b[3] == 0xc0 || b[3] == 0xc4 || b[3] == 0xfe); }

// Follows the segments of the picture at p. end is 0 if it does not go on to its end mark.
Jpeg follow(Window &d, uint64_t p)
{
    Jpeg j;
    for (p += 2;;) {
        const auto b = d.from(p, 9);
        if (b.size() < 2 || b[0] != 0xff) return {};
        const uint8_t type = b[1];
        if (type == 0xd9) { j.end = p + 2; return j; }
        if (type == 0xff) { ++p; continue; }
        if (type < 0xc0 || (type >= 0xd0 && type <= 0xd8) || b.size() < 9) return {};
        if (type <= 0xcf && type != 0xc4 && type != 0xc8 && type != 0xcc) j.size = big32(&b[5]);
        p += 2 + (uint64_t(b[2]) << 8 | b[3]);
        // coded data: a marker in there is always real
        if (type == 0xda) p = d.find(p, 0xff, 2, [](const uint8_t *k) { return k[1] && k[1] != 0xff && !(k[1] >= 0xd0 && k[1] <= 0xd7); });
    }
}

// Pictures of the most common size; what else there was is left out.
std::optional<Clip> clip(std::vector<std::pair<uint64_t, Jpeg>> all, Clip c)
{
    std::map<uint32_t, size_t> sizes;
    for (const auto &x : all) ++sizes[x.second.size];
    if (sizes.empty()) return {};
    const auto top = std::max_element(sizes.begin(), sizes.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
    if (top->second < 3 || !top->first) return {};
    std::vector<size_t> before = {0};           // pictures kept up to each one
    for (const auto &[begin, j] : all) {
        if (j.size == top->first) c.shots.push_back({begin, j.end});
        before.push_back(c.shots.size());
    }
    for (size_t &n : c.at) n = before[n];
    c.codec = "mjpeg"; c.title = "Motion JPEG"; c.every = c.shots.size();
    c.height = int(top->first >> 16); c.width = int(top->first & 0xffff);
    return c;
}

}

std::optional<Clip> find_jpeg(Work &w)
{
    std::vector<std::pair<uint64_t, Jpeg>> all;
    Clip c;
    Window d(w.src);
    w.src.stage = "scan";
    uint64_t end = 0;
    for (uint64_t p = 0; (p = d.find(p, 0xff, 4, starts)) < d.size;) {
        const Jpeg j = follow(d, p);
        if (!j.end) { ++p; continue; }
        c.gap(end, p, all.size());
        all.push_back({p, j}); p = end = j.end;
    }
    w.src.stage = nullptr;
    c.gap(end, d.size, all.size());
    c.container = "JPEG pictures"; c.looks = text("%zu JPEG pictures lie in the file one after the other.", all.size());
    return clip(std::move(all), std::move(c));
}

std::optional<Clip> find_avi(Work &w)
{
    auto name = [](const uint8_t *b) { return b[0] == '0' && b[1] >= '0' && b[1] <= '9' && ((b[2] == 'd' && (b[3] == 'c' || b[3] == 'b')) || (b[2] == 'w' && b[3] == 'b')); };
    std::vector<std::pair<uint64_t, Jpeg>> all;
    Clip c;
    size_t chunks = 0;
    Window d(w.src);
    w.src.stage = "scan";
    for (uint64_t p = 0; (p = d.find(p, '0', 8, name)) < d.size;) {
        const auto b = d.from(p, 8);
        const bool sound = b[2] == 'w';
        const uint64_t begin = p + 8, end = begin + little32(&b[4]), next = end + (end - begin) % 2;
        ++p;
        if (next > d.size) continue;
        if (const auto n = d.from(next, 4); n.size() >= 4 ? !name(n.data()) && std::memcmp(n.data(), "idx1", 4) && std::memcmp(n.data(), "ix0", 3) && std::memcmp(n.data(), "JUNK", 4) && std::memcmp(n.data(), "LIST", 4) : next != d.size) continue;
        ++chunks; p = next;
        if (sound) c.gap(begin, end, all.size());
        else if (const auto k = d.from(begin, 4); end - begin >= 4 && starts(k.data()))
            if (Jpeg j = follow(d, begin); j.end && j.end <= end) all.push_back({begin, j});
    }
    w.src.stage = nullptr;
    c.container = "AVI"; c.looks = text("It is an AVI file: %zu pieces of it are still there.", chunks);
    return clip(std::move(all), std::move(c));
}

}
