#include "camera.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace uncorrupt {
namespace {

constexpr uint16_t SOUND = 0x0400;
bool picture(const Label &l) { return l.kind >= 1 && l.kind <= 3; }      // keyframe, further reference picture, other picture

uint32_t big(const uint8_t *b, int n) { uint32_t v = 0; while (n--) v = v << 8 | *b++; return v; }

class Part : public Source {                    // of another one
public:
    Part(Source &src, uint64_t from, uint64_t to) : src(src), from(from), n(to - from) {}
    uint64_t size() const override { return n; }
    size_t chunk() const override { return src.chunk(); }
    size_t read(uint64_t at, uint8_t *to, size_t k) override { return at < n ? src.read(from + at, to, size_t(std::min<uint64_t>(k, n - at))) : 0; }
private:
    Source &src;
    uint64_t from, n;
};

// Units that fill [a, b) without a gap, or nothing.
std::optional<std::vector<Unit>> split(Source &src, uint64_t a, uint64_t b, const Codec &codec)
{
    std::vector<Unit> out;
    uint8_t h[6], tail[256];
    auto trimmed = [&](uint64_t from, uint64_t to) {      // without zeros at the end
        while (to > from) {
            const size_t k = size_t(std::min<uint64_t>(sizeof tail, to - from));
            src.read(to - k, tail, k);
            size_t n = k;
            while (n && !tail[n - 1]) --n;
            to -= k - n;
            if (n) break;
        }
        return to;
    };
    while (a + 4 < b) {
        const size_t have = src.read(a, h, sizeof h);
        const uint64_t n = have < 5 ? 0 : big(h, 4);
        if (!n || a + 4 + n > b) break;
        const uint64_t size = trimmed(a + 4, a + 4 + n) - a - 4;
        if (size < 2 || !codec.header_ok[h[4]] || (codec.second_ok && !(*codec.second_ok)[h[5]])) return {};
        out.push_back({a, a + 4 + n, size, 4});
        a += 4 + n;
    }
    if (out.empty() || trimmed(a, b) != a) return {};
    return out;
}

}

// Everything looked for has a zero byte in a known place, which makes the pass fast.
Marks marks(Work &w)
{
    constexpr size_t BACK = 32, AHEAD = 32;
    Marks m;
    const uint64_t n = w.src.size();
    std::map<std::string, size_t> names;        // of all that delivers telemetry, such as a lens
    std::vector<uint8_t> buf(BACK + w.src.chunk() + AHEAD);
    w.src.stage = "scan";
    for (uint64_t from = 0; from < n; from += w.src.chunk()) {
        const size_t back = size_t(std::min<uint64_t>(BACK, from)), len = w.src.read(from - back, buf.data(), back + w.src.chunk() + AHEAD), stop = std::min(len, back + w.src.chunk());
        if (!from) for (size_t i = 0; i + 4 <= std::min<size_t>(len, 4096); ++i) m.xavc = m.xavc || !std::memcmp(&buf[i], "XAVC", 4);
        size_t zero = 0;                        // how many in a row
        for (size_t i = back; i < stop; ++i) {
            if (buf[i]) {
                const void *z = std::memchr(&buf[i], 0, stop - i);
                if (!z) break;
                i = size_t(static_cast<const uint8_t *>(z) - buf.data()); zero = 0;
            }
            if (++zero > 24 && i + 8 < len && !std::memcmp(&buf[i], "\0\0\0\0\0\0\0\0", 8)) { i += 4; continue; }      // nothing has that many
            const uint8_t *b = &buf[i];
            const uint64_t at = from - back + i;
            const size_t have = len - i;
            if (i >= 8 && b[-8] == 'G' && b[-7] == 'P' && b[-6] < 16 && b[-5] < 16 && have >= 8) {      // the first byte of the duration
                const uint32_t size = big(b - 4, 4);
                if (size && size < 1 << 26) m.labels.push_back({at + 8, at + 8 + size, big(b, 4), uint16_t(big(b - 6, 2)), false});
            }
            if (have >= 20 && !std::memcmp(b, "\0\x1c\1\0", 4) && !std::memcmp(b + 8, "\xf0\1\0\x10", 4)) {
                m.blocks.push_back({at, at, {}});
                std::copy_n(b, 20, m.blocks.back().head.begin());
            }
            // the length of the first unit in there: an SPS that repeats the three bytes in front of it, or a VPS
            if (i >= 6 && have > 8 && b[1] >= 4 && b[-6] == 1 && (b[2] & 0x9f) == 7 && !std::memcmp(b - 5, b + 3, 3) && (b[-1] & 31) == 1) m.avcc.push_back(at - 6);
            if (i >= 24 && have > 8 && !std::memcmp(b, "\0\1\0", 3) && b[4] == 0x40 && b[5] == 1 && (b[-1] & 63) == 32 && b[-2] >= 3 && b[-24] == 1) m.hvcc.push_back(at - 24);
            if (i >= 6 && have > 2 && !std::memcmp(b - 6, "DVNMc", 5)) {      // size and number of the pieces: letters, or one name since HERO9
                std::string name(reinterpret_cast<const char *>(b + 2), std::min<size_t>(size_t(b[-1]) * b[1], have - 2));
                while (!name.empty() && (!name.back() || name.back() == ' ')) name.pop_back();
                if (!name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= 32 && c < 127; })) ++names[name];
            }
        }
        if (len < back + w.src.chunk()) break;
    }
    w.src.stage = nullptr;
    size_t most = 0;
    for (const auto &[name, times] : names) if (name != "Camera" && times > most) m.camera = name, most = times;
    if (!most && !names.empty()) m.camera = "Camera";      // all that a HERO5 says
    return m;
}

GoPro::GoPro(Source &src, const std::vector<Label> &labels)
{
    if (std::count_if(labels.begin(), labels.end(), [](const Label &l) { return l.kind == 3; }) < 3) return;
    const uint64_t n = src.size();
    auto follows = [&](const Label &l) {        // another label, or the end of the file
        if (l.end == n) return true;
        const auto k = std::lower_bound(labels.begin(), labels.end(), l.end + 16, [](const Label &x, uint64_t v) { return x.begin < v; });
        return k != labels.end() && k->begin == l.end + 16;
    };
    uint64_t p = 0, sum = 0;
    for (size_t i = 0, k = 0; i < labels.size(); ++i) {      // k: the next one that fits, found once for all in front of it
        Label l = labels[i];
        if (l.begin < p + 16) continue;
        if (l.end <= n && follows(l)) { l.sure = true; all.push_back(l); p = l.end; continue; }
        // bytes were lost, or something else was stored in between: up to the next pair of labels that fits
        k = std::max(k, i + 1);
        while (k < labels.size() && !(labels[k].end > n || follows(labels[k]))) ++k;
        p = l.end = std::max(l.begin, std::min(l.end, k < labels.size() ? labels[k].begin - 16 : n));
        all.push_back(l);
    }
    for (const Label &l : all) {
        sum += l.end - l.begin;
        if (l.sure && l.kind == SOUND) sound.push_back(l);
        if (l.sure && picture(l)) video.push_back(l);
        uint8_t h[8];
        if (picture(l) || l.kind == SOUND || src.read(l.begin, h, 8) != 8 || std::memcmp(h, "DEVC", 4)) continue;
        if (l.sure || 8 + uint64_t(h[5]) * big(h + 6, 2) == l.end - l.begin) telemetry.push_back({l.begin, l.end});
    }
    share = double(sum) / double(n);
    ok = std::count_if(all.begin(), all.end(), [](const Label &l) { return l.sure; }) >= 8 && share > .6;
}

std::vector<Unit> GoPro::units(Source &src, const Codec &codec) const
{
    std::vector<std::optional<std::vector<Unit>>> parts;
    size_t good = 0;
    for (const Label &l : video) parts.push_back(split(src, l.begin, l.end, codec)), good += parts.back().has_value();
    if (good * 2 < parts.size()) return {};     // the other codec
    std::vector<Unit> out;
    auto look = [&](uint64_t a, uint64_t b) {
        Part part(src, a, b);
        for (Unit u : length_prefixed(part, codec)) u.pos += a, u.end += a, out.push_back(u);
    };
    uint64_t p = 0;
    for (const Label &l : all) if (l.sure) { if (l.begin - 16 > p + 64) look(p, l.begin - 16); p = l.end; }
    if (src.size() > p + 64) look(p, src.size());
    for (size_t i = 0; i < parts.size(); ++i) if (parts[i]) out.insert(out.end(), parts[i]->begin(), parts[i]->end()); else look(video[i].begin, video[i].end);
    std::stable_sort(out.begin(), out.end(), [](const Unit &a, const Unit &b) { return a.pos < b.pos; });
    return out;
}

// Labels give the duration in ticks; sound against pictures tells how fast those tick.
std::optional<double> GoPro::fps(int rate) const
{
    if (sound.size() < 8 || video.size() < 8) return {};
    std::map<uint32_t, size_t> steps;
    for (const Label &l : video) ++steps[l.ticks];
    const double step = std::max_element(steps.begin(), steps.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    if (step == 0) return {};
    const uint64_t lo = std::max(video[0].begin, sound[0].begin), hi = std::min(video.back().begin, sound.back().begin);
    double pictures = 0, samples = 0;
    for (const Label &l : video) pictures += lo <= l.begin && l.begin <= hi;
    for (const Label &l : sound) if (lo <= l.begin && l.begin <= hi) samples += l.ticks;
    const double real = pictures / std::max(1.0, samples) * rate;
    double best = 0;
    for (double clock : {24000, 25000, 30000, 50000, 60000, 90000, 100000, 120000, 240000}) if (!best || std::fabs(clock / step / real - 1) < std::fabs(best / real - 1)) best = clock / step;
    if (std::fabs(best / real - 1) < .08) return best;
    return {};
}

Sony::Sony(const Marks &m, uint64_t size)
{
    marked = m.xavc;
    const std::vector<Block> &b = m.blocks;
    if (b.size() < 4) return;
    std::map<uint64_t, size_t> steps;
    for (size_t i = 0; i + 1 < b.size(); ++i) ++steps[b[i + 1].begin - b[i].begin];
    const auto [step, times] = *std::max_element(steps.begin(), steps.end(), [](const auto &x, const auto &y) { return x.second < y.second; });
    if (times < 2 || step > 1 << 16) return;
    blocks = b;
    for (size_t i = 0; i < b.size(); ++i) blocks[i].end = std::min(b[i].begin + step, i + 1 < b.size() ? b[i + 1].begin : size);
    marked = marked || blocks.size() >= 8;
    // behind the marker: hours, minutes, seconds, picture and how many of them make a second
    std::map<uint32_t, size_t> rates;
    for (const Block &x : b) ++rates[big(&x.head[18], 2)];
    const auto [fps, votes] = *std::max_element(rates.begin(), rates.end(), [](const auto &x, const auto &y) { return x.second < y.second; });
    static const uint32_t USUAL[] = {24, 25, 30, 50, 60, 100, 120};
    if (double(votes) <= .9 * double(b.size()) || std::find(std::begin(USUAL), std::end(USUAL), fps) == std::end(USUAL)) return;
    for (const Block &x : b) if (x.head[19] == fps && x.head[17] >= fps) return;
    tick = int(fps);
}

std::pair<double, std::string> Sony::rate() const
{
    if (tick % 24 && tick % 30) return {tick, ""};
    return {tick * 1000 / 1001., text("%.3f fps rather than exactly %d is what this make usually records", tick * 1000 / 1001., tick)};
}

}
