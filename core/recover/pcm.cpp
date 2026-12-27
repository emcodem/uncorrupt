#include "pcm.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace uncorrupt {
namespace {
struct Named { const char *name; Pcm f; };
const Named KINDS[] = {{"pcm_f32be", {4, false, true}}, {"pcm_f32le", {4, true, true}}, {"pcm_s16be", {2, false, false}}, {"pcm_s16le", {2, true, false}},
                       {"pcm_s24be", {3, false, false}}, {"pcm_s24le", {3, true, false}}, {"pcm_s32be", {4, false, false}}, {"pcm_s32le", {4, true, false}}};
}

std::optional<Pcm> pcm_format(const std::string &codec)
{
    for (const Named &k : KINDS) if (codec == k.name) return k.f;
    return {};
}

std::optional<media::Places> find_pcm(const media::Gaps &gaps, int channels)
{
    constexpr uint64_t PIECE = 24576;
    std::vector<size_t> use;                    // shorter ones are headers
    uint64_t total = 0;
    for (size_t g = 0; g < gaps.sizes.size(); ++g) if (gaps.sizes[g] >= 256) use.push_back(g), total += gaps.sizes[g];
    if (total < 4096) return {};
    std::vector<std::vector<uint8_t>> pieces;
    for (size_t i = 0; i < use.size(); i += std::max<size_t>(1, use.size() / 24)) {
        const uint64_t n = gaps.sizes[use[i]];
        for (uint64_t p = 0; p < n && pieces.size() < 48; p += std::max(PIECE, n / 240 * 24)) gaps.read(use[i], p, pieces.emplace_back(size_t(std::min(PIECE, n - p))));
    }
    struct Vote { double score; size_t kind; int channels; };
    std::vector<Vote> votes;
    for (size_t k = 0; k < std::size(KINDS); ++k)
        for (int ch : channels ? std::vector<int>{channels} : std::vector<int>{1, 2}) {
            std::vector<double> v;
            for (const auto &p : pieces) if (const auto r = rough(p, KINDS[k].f, size_t(ch))) v.push_back(*r);
            if (double(v.size()) <= .3 * double(pieces.size())) continue;
            std::sort(v.begin(), v.end());
            const size_t n = v.size();
            votes.push_back({n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2, k, ch});
        }
    if (votes.empty()) return {};
    auto before = [](const Vote &a, const Vote &b) { return std::tie(a.score, a.kind, a.channels) < std::tie(b.score, b.kind, b.channels); };
    const Vote best = *std::min_element(votes.begin(), votes.end(), before);
    // sound at low rates is rough even when read right, but still far smoother than read any other way
    double other = 9, twin = 9;
    for (const Vote &v : votes) if (v.kind != best.kind) other = std::min(other, v.score); else if (v.channels != best.channels) twin = v.score;
    if (!(best.score < .5 || (best.score < .8 && best.score < .7 * other))) return {};
    media::Places t;
    t.codec = KINDS[best.kind].name; t.channels = best.channels; t.rates = {48000, 44100, 32000, 96000, 22050, 16000, 8000}; t.clean = 1 - best.score;
    // Mono read as stereo moves nearly twice as far from one sample to the next, only in noise less. But two channels that
    // differ by less than one such step pass for mono, by a third at most.
    t.channels_open = twin < 1.36 * best.score;
    // Single stretches far longer than usual hold damaged pictures or other things as well. The sound lies right before the
    // next picture, or at the end of the file right behind the last one.
    std::vector<uint64_t> sizes;
    for (size_t g : use) sizes.push_back(gaps.sizes[g]);
    std::nth_element(sizes.begin(), sizes.begin() + ptrdiff_t(sizes.size() / 2), sizes.end());
    const uint64_t usual = sizes[sizes.size() / 2] / 24 * 24;      // whole samples of every format
    const bool odd = usual && size_t(std::count_if(sizes.begin(), sizes.end(), [&](uint64_t n) { return n > 4 * usual; })) <= sizes.size() / 20;
    for (size_t g : use) {
        const uint64_t n = gaps.sizes[g];
        if (!odd || n <= 4 * usual) t.runs.push_back({g, 0, n, 0, 0});
        else if (g + 1 == gaps.sizes.size()) {
            uint64_t end = usual;
            for (std::vector<uint8_t> b(size_t(std::min(usual, PIECE))); end + usual <= n; end += usual) {
                gaps.read(g, end, b);
                if (const auto r = rough(b, KINDS[best.kind].f, size_t(best.channels)); !r || *r > .8) break;
            }
            t.runs.push_back({g, 0, end, 0, 0});
        }
        else t.runs.push_back({g, n - usual, n, 0, 0});
    }
    return t;
}

std::vector<Layout> layouts(const std::vector<uint64_t> &bytes, int width, const std::vector<int> &channels, const std::vector<int> &rates, const std::vector<double> &fps, double unlikely)
{
    std::vector<size_t> ends;
    for (size_t i = 0; i < bytes.size(); ++i) if (bytes[i]) ends.push_back(i);
    if (bytes.size() < 12 || ends.size() < 3) return {};
    // whole periods only: from one stretch of sound to the last one within reach
    size_t last = 2;
    while (last + 1 < ends.size() && ends[last + 1] < ends[0] + 100) ++last;
    uint64_t sum = 0;
    for (size_t i = ends[0]; i < ends[last]; ++i) sum += bytes[i];
    const double per = double(sum) / double(ends[last] - ends[0]);
    std::vector<Layout> out;
    for (size_t c = 0; c < channels.size(); ++c)
        for (const Fit &f : durations(per / width / channels[c], 1, rates, fps)) if (f.error < .012) out.push_back({f.score + (c ? unlikely : 0), f.rate, f.fps, channels[c], f.error});
    std::stable_sort(out.begin(), out.end(), [](const Layout &a, const Layout &b) { return a.score < b.score; });
    return out;
}

double exact_fps(const std::vector<uint64_t> &bytes, int sample, int rate, double fps)
{
    std::vector<double> near;
    for (double f : FPS) if (std::fabs(f / fps - 1) < .002) near.push_back(f);
    if (near.size() < 2 || bytes.size() < 60) return fps;
    std::vector<Point> points;
    std::map<std::pair<size_t, uint64_t>, size_t> kinds;      // stretches of sound: pictures up to the next one, bytes
    uint64_t total = 0;
    size_t before = 0;
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (!bytes[i]) continue;
        if (!points.empty()) ++kinds[{i - before, bytes[before]}];
        points.push_back({double(i), double(total) / 1024 / sample});
        total += bytes[i]; before = i;
    }
    if (points.size() > 4) {                    // every stretch the same: then it holds exactly that many pictures
        const auto top = std::max_element(kinds.begin(), kinds.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
        const double per = double(top->first.second) / double(top->first.first) / sample;
        auto off = [&](double f) { return std::fabs(per * f / rate - 1); };
        const double f = *std::min_element(near.begin(), near.end(), [&](double a, double b) { return off(a) < off(b); });
        if (double(top->second) >= .8 * double(points.size() - 1) && off(f) < 1e-4) return f;
    }
    return points.size() < 20 ? fps : staircase(points, {rate}, near)[0].fps;
}

}
