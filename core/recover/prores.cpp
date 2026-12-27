// ProRes: every frame starts with its size and "icpf", and says everything else as well.
#include "clip.h"
#include <map>

namespace uncorrupt {

std::optional<Clip> find_prores(Work &w)
{
    struct Frame { uint64_t begin, end; uint32_t size; uint8_t chroma, rate; };
    std::vector<Frame> all;
    std::map<std::pair<uint32_t, uint8_t>, size_t> kinds;
    Window d(w.src);
    w.src.stage = "scan";
    for (uint64_t p = 4; (p = d.find(p, 'i', 4, [](const uint8_t *b) { return !std::memcmp(b, "icpf", 4); })) < d.size;) {
        const auto b = d.from(p - 4, 26);       // size, name, then the header: its own size, version, maker, width, height, flags, rates
        const uint64_t begin = p - 4, end = begin + big32(b.data());
        ++p;
        if (b.size() < 26 || end < begin + 100 || end > d.size) continue;
        const int head = b[8] << 8 | b[9], width = b[16] << 8 | b[17], height = b[18] << 8 | b[19];
        if (head < 20 || head > 200 || width < 16 || width > 16384 || height < 16 || height > 16384) continue;
        all.push_back({begin, end, big32(&b[16]), uint8_t(b[20] >> 6), uint8_t(b[21] & 15)});
        ++kinds[{all.back().size, all.back().chroma}];
        p = end + 4;
    }
    w.src.stage = nullptr;
    if (all.size() < 2) return {};
    const auto kind = std::max_element(kinds.begin(), kinds.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    std::erase_if(all, [&](const Frame &f) { return std::pair(f.size, f.chroma) != kind; });
    Clip c;
    c.codec = "prores"; c.title = "ProRes"; c.mov = true;
    c.width = int(kind.first >> 16); c.height = int(kind.first & 0xffff);
    const double rates[16] = {0, 24000 / 1001., 24, 25, 30000 / 1001., 30, 50, 60000 / 1001., 60, 100, 120000 / 1001., 120};
    c.fps = rates[all[0].rate];
    uint64_t p = 0;
    for (const Frame &f : all) c.gap(p, f.begin, c.shots.size()), c.shots.push_back({f.begin, p = f.end});
    c.gap(p, d.size, c.shots.size());
    c.every = c.shots.size();
    c.container = "ProRes frames"; c.looks = text("%zu ProRes pictures lie in the file.", c.every);
    return c;
}

}
