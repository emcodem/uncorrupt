#include "search.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

namespace uncorrupt {
namespace {

constexpr int WIDE = 256, ROWS = 10;

int tall(int w) { return std::min(256, 36864 / w) & ~1; }

struct Reach { int64_t blocks; bool ok; };

// How many macroblocks of one slice decode before anything goes wrong.
Reach progress(const Config &c, const media::Bytes &nal)
{
    const media::Picture one{nal};
    const media::Verdict v = judge(c, {&one, 1}, 0, true);
    static const std::string word = "error while decoding MB ";
    for (const std::string &m : v.log) {
        const size_t p = m.find(word);
        if (p == std::string::npos) continue;
        char *e;
        const long long x = strtoll(m.c_str() + p + word.size(), &e, 10);
        return {strtoll(e, nullptr, 10) * c.width_mbs + x, false};
    }
    return {v.decoded(), v.errors == 0};
}

struct Size { int w, h, seen; };

// Try every width; the right one decodes the keyframe to a whole number of rows and stops there.
std::vector<Size> find_size(Work &work, const Config &cfg, const std::vector<const media::Picture *> &keys, int64_t reach, int hint)
{
    const media::Picture &first = *keys[0];
    int64_t g = 0, stop = 0;
    for (size_t i = 1; i < first.size(); ++i) {
        const int64_t mb = Slice(first[i]).first_mb;
        g = std::gcd(g, mb);
        if (i == 1) stop = mb;
    }
    const bool sliced = first.size() > 1;
    if (!cfg.frame_mbs_only) g = 0;
    std::vector<int> order(WIDE - 3);
    std::iota(order.begin(), order.end(), 4);
    // slices nearly always start on a row, so try divisors of g first
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        auto rank = [&](int w) { return std::tuple(w != hint, g && g % w, std::abs(w - reach)); };
        return rank(a) < rank(b);
    });
    auto quick = [&](int w) {
        Config c = cfg;
        c.width_mbs = w;
        c.height_mbs = std::max(2, sliced ? int(std::min<int64_t>(tall(w), ((stop + w - 1) / w + 2) & ~int64_t(1))) : ROWS);
        const Reach r = progress(c, first[0]);
        if (sliced) return r.ok && r.blocks == stop;
        return r.ok && (r.blocks == int64_t(w) * c.height_mbs || (r.blocks % w == 0 && r.blocks >= 2 * w));
    };
    std::vector<Size> good;
    for (size_t i = 0; i < order.size() && good.empty();) {
        const size_t n = hint && !i ? 1 : std::min<size_t>(24, order.size() - i);      // a hint is tried alone: most often it is right
        std::vector<char> ok(n);
        work.each(n, [&](size_t k) { ok[k] = quick(order[i + k]); });
        for (size_t k = 0; k < n; ++k) {
            if (!ok[k]) continue;
            Config c = cfg;
            c.width_mbs = order[i + k]; c.height_mbs = tall(c.width_mbs);
            int64_t counts[3] = {};
            work.each(std::min<size_t>(3, keys.size()), [&](size_t j) {
                const media::Verdict v = judge(c, {keys[j], 1});
                if (!v.errors && v.decoded() % c.width_mbs == 0) counts[j] = v.decoded();
            });
            int hits = 0, same = 0;             // damaged keyframes count for nothing
            for (int64_t x : counts) hits += x != 0, same += x && x == counts[0];
            if (counts[0] && same * 2 > hits) good.push_back({c.width_mbs, int(counts[0] / c.width_mbs), same});
        }
        i += n;
        work.progress("size", i, order.size());
    }
    return good;
}

// Inter pictures settle the reference count.
Solution try_references(Work &work, Config c, std::span<const media::Picture> run, bool b)
{
    std::vector<int> n0s;
    for (int n : {c.nref0, 1, 2, 3, 4, 5, 6, 8, 16}) if (std::find(n0s.begin(), n0s.end(), n) == n0s.end()) n0s.push_back(n);
    const size_t per = b ? 2 : 1;
    std::vector<media::Verdict> v(n0s.size() * per);
    auto with = [&](size_t i) { Config t = c; t.nref0 = n0s[i / per]; t.nref1 = int(i % per) + 1; return t; };
    Solution s;
    std::pair<int64_t, int64_t> best;
    size_t pick = 0, ready = 0;
    std::vector<int> &clean = s.ev.nref0_clean;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i == ready) {                       // everything up to the next count at which the search may end
            const size_t from = ready;
            do ready += per; while (ready < v.size() && n0s[ready / per - 1] < 4);
            work.each(ready - from, [&](size_t k) { v[from + k] = judge(with(from + k), run); }, crowd(c));
        }
        const std::pair<int64_t, int64_t> key{v[i].errors + v[i].bad_frames, v[i].concealed};
        if (!i || key < best) best = key, pick = i;
        const int n0 = n0s[i / per];
        if (!key.first && !key.second && (clean.empty() || clean.back() != n0)) clean.push_back(n0);
        if (i % per == per - 1 && !clean.empty() && n0 >= 4) break;
    }
    s.cfg = with(pick);
    s.ev.test_frames = v[pick].frames; s.ev.bad_frames = v[pick].bad_frames; s.ev.errors = v[pick].errors;
    return s;
}

}

std::vector<Solution> solve(Work &work, const Index &ix, int hint)
{
    auto intra = [&](size_t p) { for (size_t i = 0; i < ix.pics[p].count; ++i) if (ix.slices[ix.pics[p].first + i].type != 'I') return false; return true; };
    std::vector<size_t> keys;
    for (size_t i = 0; i < ix.pics.size(); ++i) if (ix.key(i)) keys.push_back(i);
    if (keys.empty()) for (size_t i = 0; i < ix.pics.size(); ++i) if (ix.head(i).type == 'I') keys.push_back(i);
    std::erase_if(keys, [&](size_t i) { return !intra(i); });
    if (keys.size() > 12) keys.resize(12);
    if (keys.empty()) return {};
    std::vector<Picture> kp;
    for (size_t k : keys) kp.push_back(ix.pics[k]);
    const Loaded pics = work.load(ix, kp);
    const bool b = std::any_of(ix.slices.begin(), ix.slices.end(), [](const Slice &s) { return s.type == 'B'; });

    const std::vector<Guess> guesses = infer(ix.slices);
    std::vector<Solution> results;
    std::vector<std::pair<Config, size_t>> tried;
    auto solved = [&] { return std::any_of(results.begin(), results.end(), [](const Solution &s) { return !s.ev.bad_frames; }); };
    for (size_t rank = 0; rank < guesses.size() && !solved(); ++rank) {
        // the first row does not depend on the width, so find QP base and transform flag there
        Config probe = guesses[rank].cfg;
        probe.width_mbs = WIDE; probe.height_mbs = ROWS;
        std::vector<int> qps(probe.cabac ? 52 : 0);
        std::iota(qps.begin(), qps.end(), 0);
        std::stable_sort(qps.begin(), qps.end(), [](int x, int y) { return std::abs(x - 26) < std::abs(y - 26); });
        if (qps.empty()) qps = {26};
        std::vector<Config> tests;
        for (int q : qps) for (int t : {1, 0}) { probe.init_qp = q; probe.t8x8 = t; tests.push_back(probe); }
        // any keyframe may be the damaged one, so keep trying further ones until something locks
        for (size_t nth = 0; nth < std::min<size_t>(6, keys.size()); ++nth) {
            if (solved() || (nth && rank > 1)) break;
            std::vector<const media::Picture *> others{&pics.pics[nth]};
            for (size_t i = 0; i < keys.size() && others.size() < 4; ++i) if (i != nth) others.push_back(&pics.pics[i]);
            std::vector<std::pair<int64_t, size_t>> res(tests.size());
            work.each(tests.size(), [&](size_t i) { res[i] = {progress(tests[i], pics.pics[nth][0]).blocks, i}; });
            std::sort(res.rbegin(), res.rend());
            for (size_t r = 0; r < std::min<size_t>(3, res.size()); ++r) {
                const auto [reach, i] = res[r];
                const std::pair<Config, size_t> what{tests[i], nth};
                if (reach < 4 || std::find(tried.begin(), tried.end(), what) != tried.end()) continue;
                tried.push_back(what);
                for (const Size &z : find_size(work, tests[i], others, reach, hint)) {
                    Config c = tests[i];
                    c.width_mbs = z.w; c.height_mbs = z.h;
                    const Loaded run = work.load(ix, std::span(ix.pics).subspan(keys[nth], std::min<size_t>(40, ix.pics.size() - keys[nth])));
                    Solution s = try_references(work, c, run.pics, b);
                    s.ev.header_bits = std::llrint(guesses[rank].score); s.ev.reach = reach; s.ev.keyframes = z.seen;
                    results.push_back(s);
                }
            }
        }
    }
    std::stable_sort(results.begin(), results.end(), [](const Solution &x, const Solution &y) {
        return std::pair(x.ev.bad_frames + x.ev.errors, -x.ev.header_bits) < std::pair(y.ev.bad_frames + y.ev.errors, -y.ev.header_bits);
    });
    return results;
}

// A short test run can fit several reference counts. Over the whole stream too small ones do damage,
// while larger ones change nothing, so the smallest harmless one is right.
std::vector<int> references(Work &work, const Index &ix, const Config &cfg, const std::vector<int> &clean)
{
    if (clean.size() < 2) return clean;
    std::vector<int> values = clean;
    const int top = *std::max_element(clean.begin(), clean.end());
    for (int n : {5, 6, 8, 16}) if (n > top) values.push_back(n);
    std::sort(values.begin(), values.end());
    const Loaded run = work.load(ix, std::span(ix.pics).first(std::min<size_t>(120, ix.pics.size())));
    std::vector<int64_t> harm(values.size());
    work.each(values.size(), [&](size_t i) {
        Config c = cfg;
        c.nref0 = values[i];
        const media::Verdict v = judge(c, run.pics);
        harm[i] = v.concealed + v.errors;
    }, crowd(cfg));
    const int64_t least = *std::min_element(harm.begin(), harm.end());
    std::vector<int> ok, known;
    for (size_t i = 0; i < values.size(); ++i) if (double(harm[i]) <= double(least) * 1.02 + 2) ok.push_back(values[i]);
    for (int n : ok) if (n <= top) known.push_back(n);
    if (known.empty()) known.push_back(ok[0]);
    return known;
}

Config display_crop(Config c)
{
    static const int crops[][2] = {{1088, 1080}, {368, 360}, {544, 540}, {2176, 2160}, {272, 270}, {864, 854}, {1456, 1440}, {184, 180}, {608, 600}, {976, 960}};
    const int w = c.width_mbs * 16, h = c.height_mbs * 16;
    auto cut = [&](int n) { for (const auto &x : crops) if (x[0] == n) return n - x[1]; return 0; };
    const bool phone = w == 576 && h == 320;    // 568x320
    c.crop_right = phone ? 8 : cut(w); c.crop_bottom = phone ? 0 : cut(h);
    return c;
}

}
