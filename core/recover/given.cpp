#include "given.h"
#include "visual.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <string_view>

namespace uncorrupt {

std::vector<Given> leftovers(Source &src, const std::vector<Unit> &units, const std::vector<uint64_t> &records, bool hevc)
{
    std::vector<std::pair<Given, size_t>> found;      // with how often
    auto add = [&](std::vector<Nal> set, Given::From from) {
        if (hevc ? hevc_configs(set).empty() : avc_configs(set).empty()) return;
        const auto k = std::find_if(found.begin(), found.end(), [&](const auto &x) { return x.first.units == set; });
        if (k == found.end()) found.push_back({{std::move(set), from}, 1}); else if (++k->second; from == Given::stream) k->first.from = from;
    };
    std::vector<Nal> set;                       // units that lie together; a new one starts with the first kind of them
    bool full = false;                          // something else came since
    for (const Unit &u : units) {
        uint8_t h;
        if (u.size < 4 || u.size > 1 << 16 || src.read(u.data(), &h, 1) != 1) continue;
        const int t = hevc ? h >> 1 : h & 31;
        if (hevc ? t < 32 || t > 34 : t != 7 && t != 8) { full = !set.empty(); continue; }
        if ((hevc ? t == 32 || (t == 33 && full) : t == 7) && !set.empty()) add(std::move(set), Given::stream), set.clear();
        full = false;
        Nal b(size_t(u.size));
        if (src.read(u.data(), b.data(), b.size()) == b.size() && std::find(set.begin(), set.end(), b) == set.end()) set.push_back(std::move(b));
        if (set.size() > 300) set.clear();
    }
    if (!set.empty()) add(std::move(set), Given::stream);
    for (uint64_t at : records) {
        std::vector<uint8_t> b(1 << 16);
        b.resize(src.read(at, b.data(), b.size()));
        std::vector<Nal> sets = parameter_sets(b, hevc);
        uint8_t e[300];                         // the entry of the index it lies in: some cameras tell the visible size only there
        const uint64_t from = at - std::min<uint64_t>(at, sizeof e);
        const std::string_view s(reinterpret_cast<char *>(e), src.read(from, e, size_t(at - from)));
        if (const size_t p = s.rfind("avc1"); !hevc && p != s.npos && p + 90 <= s.size() && s.ends_with("avcC"))
            for (Nal &u : sets) u = shown(u, e[p + 28] << 8 | e[p + 29], e[p + 30] << 8 | e[p + 31]);
        add(std::move(sets), Given::index);
    }
    std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    std::vector<Given> out;
    for (auto &x : found) if (out.size() < 8) out.push_back(std::move(x.first));
    return out;
}

bool looks_right(const Work &w, const std::vector<Nal> &units, bool hevc, bool contrast, size_t groups, unsigned most,
                 const std::function<std::array<double, 2>(const std::vector<Nal> &, size_t)> &jump)
{
    // How much better another value has to be. In some 40 files with their own settings another one was better by .07 at most for
    // matrices, never for smoothing, by .05 for the others; with foreign settings by .23, .07 and .65 at least. Smoothing rests
    // on a single foreign example.
    constexpr double MATRICES = .12, SMOOTHING = .04, CLEAR = .35;
    struct Try { size_t plane; double margin; std::vector<Nal> units; };
    std::vector<Try> tries{{0, 0, units}};
    auto add = [&](size_t plane, Alter what, int by) { if (auto x = alter(units, hevc, what, by)) tries.push_back({plane, what == Alter::scaling ? MATRICES : what == Alter::smoothing ? SMOOTHING : CLEAR, std::move(*x)}); };
    add(0, Alter::scaling, 0);
    if (hevc) add(0, Alter::smoothing, 0);
    if (contrast) for (int by : {-12, -9, -6, -4, -2, 2, 4, 6, 9, 12}) add(0, Alter::luma_qp, by);
    for (int by : {-9, -6, -4, -2, 2, 4, 6, 9}) add(1, Alter::chroma_qp, by);
    std::vector<std::array<double, 2>> s(tries.size() * groups);
    w.each(s.size(), [&](size_t i) { s[i] = jump(tries[i / groups].units, i % groups); }, most);
    auto score = [&](size_t i, size_t plane) {
        std::vector<double> v;
        for (size_t g = 0; g < groups; ++g) v.push_back(std::log(s[i * groups + g][plane] + 1e-6));
        return median(v);
    };
    for (size_t i = 1; i < tries.size(); ++i) if (score(i, tries[i].plane) < score(0, tries[i].plane) - tries[i].margin) return false;
    return true;
}

std::optional<int> told_weights(Source &src, const std::vector<Unit> &units)
{
    for (size_t i = 0; i < std::min<size_t>(units.size(), 20); ++i) {
        char b[2048];
        const std::string_view s(b, src.read(units[i].data(), reinterpret_cast<uint8_t *>(b), size_t(std::min<uint64_t>(sizeof b, units[i].size))));
        const size_t at = s.find("weightb=");
        if (at != s.npos && at + 8 < s.size() && (s[0] & 31) == 6) return s[at + 8] == '1' ? 2 : 0;
    }
    return {};
}

std::optional<Accepted> accept(Work &w, const Index &ix, const std::vector<Given> &all)
{
    if (ix.pics.empty()) return {};
    std::map<uint32_t, size_t> ids;
    for (const Slice &s : ix.slices) ++ids[s.pps];
    const uint32_t id = std::max_element(ids.begin(), ids.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    std::vector<size_t> keys;
    for (size_t i = 0; i < ix.pics.size() && keys.size() < 6; ++i) if (ix.key(i)) keys.push_back(i);
    if (keys.empty()) keys.push_back(0);
    std::vector<Loaded> starts;                 // long enough for a wrong number of reference pictures to show
    for (size_t k : keys) starts.push_back(w.load(ix, std::span(ix.pics).subspan(k, std::min<size_t>(12, ix.pics.size() - k))));
    const std::optional<int> weights = told_weights(w.src, ix.units);
    for (const Given &g : all) {
        w.check();
        const auto configs = avc_configs(g.units);
        const auto c = configs.find(id);
        if (c == configs.end() || (weights && c->second.weighted_bipred != 1 && c->second.weighted_bipred != *weights)) continue;
        std::vector<char> clean(starts.size());
        w.each(starts.size(), [&](size_t i) { clean[i] = judge(c->second, starts[i].pics).clean(); }, crowd(c->second));
        if (size_t(std::count(clean.begin(), clean.end(), 1)) * 2 < clean.size()) continue;
        const std::vector<Loaded> rs = runs(w, ix, c->second);
        const bool right = rs.empty() || looks_right(w, g.units, false, !c->second.cabac, rs.size(), crowd(c->second), [&](const std::vector<Nal> &units, size_t k) {
            Config x = c->second;
            x.ready = avc_configs(units)[id].ready;      // empty if a damaged one lost its number, which then shows nothing
            const std::vector<media::Image> im = judge(x, rs[k].pics, 3).images;
            if (im.size() < 3) return std::array<double, 2>{9, 9};
            return std::array<double, 2>{jump(im[2], im[1], im[0], 0, 1), im[2].planes() > 1 ? jump(im[2], im[1], im[0], 1, 3) : 0};
        });
        if (right) return Accepted{c->second, g.from, !rs.empty()};
    }
    return {};
}

}
