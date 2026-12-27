#include "known.h"
#include "search.h"
#include "visual.h"
#include "../analysis/bits.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <set>

namespace uncorrupt {
namespace {

struct Set { const char *model; bool full_range; std::vector<const char *> pps; std::vector<std::vector<uint8_t>> lists; };
// Sony XAVC S, H.264 with 8 bits. Each set is all one recording of that model holds; the camera goes through the ids 3 to 0 as
// the picture gets easier to store, so a recording may lack some, and other models or modes may well use other tables.
const std::vector<Set> SETS = {
    {"ILCE-7M3", false,                 // 4K 25p
     {"287b8f388248520ce4c64444124290672632211049321644d2a8824990b226952215349d221cc5311d1510cd1ca3849394418591a28a30de30c35a1861b1884885510ab5d7afa74e8409f8889f113f323e647991ccab",
      "2826e3ce20448520c11123319111022429060889198c88440893272649220449939324888248d274887314c47453231487638491d14408169a62840de3040f68718230821e39544124d75ebebf182fe290bf1485f1441b8c436310d18ab0"}, {}},
    {"ILCE-7SM2", true,                 // 4K 23.976p
     {"28ee3ce23fffc9fffd11fffe4fffe88ffffffffffffffff11ffffffffffffffff0",
      "285b8f38826520cc48c2c614232088cc202708161028204413c82721642e411198404e102c2050408854d27a47314c474532316728c12474510205a68a28c378c103ce61860fc382c361a171510ab5b4fafae5b142fe290bec545f1441ad0a4118e28b14788c",
      "287b8f388248520c2448c2c6142b20884308170816102871104932172164289904421840b840b0814388854d274887314c4745323151ca38491d14408169a28a30de3040f3986183f0d0b0e8686c4442ad75ebebbb182fe290bec545f1441ad0a415840a111c266c",
      "2826e3ce20448520c1112331908c83210c21c2184208110224c9c9922641908610e10c2104088248d274887314c47453231487638491d14408169a62840de3040f3987183b0e0b0d8685c544124d75ebebf182fe290bf1485f1441ad0c413848a13091e230"}, {}},
    {"ILCE-7S", false,                 // HD 50p: one set, the tables are in the SPS
     {"28ee040570c0"},
     {{12, 16, 16, 18, 16, 18, 22, 26, 26, 22, 30, 30, 30, 35, 35, 28},
      {},
      {},
      {11, 16, 16, 18, 18, 18, 20, 20, 20, 20, 21, 21, 21, 22, 22, 20},
      {},
      {},
      {12, 14, 14, 16, 15, 16, 17, 16, 16, 17, 18, 19, 16, 19, 18, 20, 22, 22, 22, 22, 20, 22, 24, 26, 26, 26, 24, 22, 29, 29, 29, 29, 29, 29, 29, 29, 33, 34, 34, 34, 34, 34, 33, 35, 35, 36, 36, 35, 35, 36, 36, 36, 36, 36, 37, 37, 37, 37, 38, 38, 38, 39, 39, 40},
      {11, 14, 14, 16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20, 20, 21, 21, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 23, 23, 23, 23, 23, 23, 24, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25}}}};
constexpr double SMOOTH = 1.3, WRONG = 1.7, CLEAR = .15;      // keyframe steps against usual ones: 0.9 to 1.4 with the right tables, from 1.74 with wrong ones (two whole recordings)

using Run = std::vector<Picture>;

std::vector<uint8_t> bytes(const char *hex)
{
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    std::vector<uint8_t> b;
    for (; *hex; hex += 2) b.push_back(uint8_t(digit(hex[0]) << 4 | digit(hex[1])));
    return b;
}

const Slice &head(const Index &ix, const Picture &p) { return ix.slices[p.first]; }

// Stretches from one keyframe to the next, all steps equally long: where pictures are stored out of order, without those nothing refers to.
std::vector<Run> spans(Work &w, const Index &ix, const Config &cfg)
{
    constexpr size_t COUNT = 4, LONGEST = 150;
    const bool skip = std::any_of(ix.pics.begin(), ix.pics.end(), [&](const Picture &p) { return head(ix, p).type == 'B'; });
    std::vector<size_t> keys;
    for (size_t i = 0; i < ix.pics.size(); ++i) if (ix.key(i)) keys.push_back(i);
    std::vector<Run> all, out;
    for (size_t k = 0; k < keys.size(); ++k) {
        Run s;
        size_t intra = 0, last = 0;
        for (size_t i = keys[k]; i < std::min(ix.pics.size(), k + 1 < keys.size() ? keys[k + 1] + 1 : ix.pics.size()); ++i) {
            if (skip && !ix.head(i).ref) continue;
            if (ix.head(i).type == 'I') ++intra, last = s.size();
            s.push_back(ix.pics[i]);
        }
        if (intra < 2 || last < 3) continue;
        s.resize(std::min(last + 1, LONGEST));
        all.push_back(std::move(s));
    }
    std::stable_sort(all.begin(), all.end(), [](const Run &a, const Run &b) { return a.size() < b.size(); });
    std::set<uint32_t> seen;
    std::vector<Run> rest;                      // those that show a further table go first
    for (Run &s : all) {
        const size_t before = seen.size();
        for (const Picture &p : s) seen.insert(head(ix, p).pps);
        (seen.size() > before ? out : rest).push_back(std::move(s));
    }
    all = std::move(out); out.clear();
    all.insert(all.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
    for (size_t i = 0; i < std::min(all.size(), 3 * COUNT) && out.size() < COUNT; ++i) {
        w.check();
        if (unbroken(ix, cfg, all[i]) && judge(cfg, w.load(ix, all[i]).pics).clean()) out.push_back(all[i]);
    }
    return out;
}

// Where a new keyframe follows in a run of pictures that refer to each other: the logarithm of the jump in brightness, the same
// step against the usual one, and the parameter sets used since the keyframe before.
struct Seam { double jump, step; std::set<uint32_t> ids; };

std::vector<Seam> seams(const Config &cfg, const Index &ix, const Run &run, const Loaded &l)
{
    std::vector<double> step, contrast;
    std::optional<media::Image> last;
    media::play("h264", cfg.headers(), l.pics, [&](const media::Image &im) {
        if (last && !alike(*last, im)) return;      // then there are too few in the end
        const int more = im.bits() - 8;
        uint64_t diff = 0, sum = 0, square = 0, n = 0;
        for (int y = 0; y < im.height(); ++y) {
            const uint8_t *a = im.data(0) + im.stride(0) * y, *b = last ? last->data(0) + last->stride(0) * y : a;
            uint32_t d = 0, s = 0;
            uint64_t q = 0;
            if (more) for (int x = 0; x < im.width(); ++x) { const int u = a[2 * x] | a[2 * x + 1] << 8, v = b[2 * x] | b[2 * x + 1] << 8; d += uint32_t(std::abs(u - v)); s += uint32_t(u); q += uint64_t(u) * uint64_t(u); }
            else { uint32_t q8 = 0; for (int x = 0; x < im.width(); ++x) { d += uint32_t(std::abs(a[x] - b[x])); s += a[x]; q8 += uint32_t(a[x]) * a[x]; } q = q8; }
            diff += d; sum += s; square += q; n += uint64_t(im.width());
        }
        const double scale = 1 << more, mean = double(sum) / double(n);
        if (last) step.push_back(double(diff) / double(n) / scale);
        contrast.push_back(std::sqrt(std::max(0.0, double(square) / double(n) - mean * mean)) / scale);
        last = im;
    });
    std::vector<Seam> out;
    if (contrast.size() != run.size()) return out;
    std::vector<double> plain;
    for (size_t i = 1; i < run.size(); ++i) if (head(ix, run[i]).type != 'I') plain.push_back(step[i - 1]);
    const double usual = plain.empty() ? 9 : median(plain);
    for (size_t i = 1, from = 0; i < run.size(); ++i) {
        if (head(ix, run[i]).type != 'I') continue;
        if (i - from > 2) {
            Seam s{std::log((step[i - 1] + .5 * step[i - 2]) / (contrast[i] + 1) + 1e-9), step[i - 1] / (usual + .01), {}};
            for (size_t k = from; k < i; ++k) s.ids.insert(head(ix, run[k]).pps);
            out.push_back(std::move(s));
        }
        from = i;
    }
    return out;
}

}

Tables sony_tables(Work &w, const Index &ix, const Config &cfg, std::optional<int> want)
{
    w.stage("picture");
    Tables t;
    std::map<uint32_t, size_t> ids;             // how many pictures use each
    for (const Picture &p : ix.pics) ++ids[head(ix, p).pps];
    std::set<uint32_t> common;
    for (const auto &e : ids) if (e.first == cfg.pps_id || std::count(cfg.more_pps.begin(), cfg.more_pps.end(), e.first)) common.insert(e.first);
    struct Fit { size_t set, distance; Config cfg; };
    std::vector<Fit> fits;
    const Config base = display_crop(cfg);
    const char *without = std::getenv("UNCORRUPT_WITHOUT_TABLES");      // for tests: a model to forget about
    for (size_t i = 0; i < SETS.size(); ++i) {
        if (without && !std::strcmp(without, SETS[i].model)) continue;
        std::vector<uint32_t> have;
        Config c = base;
        c.scaling = c.chroma_qp = 0; c.lists = SETS[i].lists; c.more_pps.clear();
        for (const char *hex : SETS[i].pps) {
            const std::vector<uint8_t> b = bytes(hex);
            have.push_back(Bits(b.data(), b.size() * 8, 8).ue());
            c.tables.insert(c.tables.end(), {0, 0, 0, 1}); c.tables.insert(c.tables.end(), b.begin(), b.end());
        }
        c.pps_id = have[0]; c.more_pps.assign(have.begin() + 1, have.end());
        auto has = [&](uint32_t id) { return std::count(have.begin(), have.end(), id) != 0; };
        // the set may lack an id that a few pictures use, but not one that many use
        size_t lacking = 0, shared = 0;
        for (uint32_t id : common) if (has(id)) ++shared; else lacking += ids[id];
        if (double(lacking) > .05 * double(ix.pics.size()) || (!has(cfg.pps_id) && !shared)) continue;
        Run some;
        for (const Picture &p : ix.pics) if (some.size() < 12 && has(head(ix, p).pps)) some.push_back(p);
        const media::Verdict v = judge(c, w.load(ix, some).pics);
        if (v.frames && v.bad_frames <= .2 * v.frames) fits.push_back({i, have.size() + common.size() - 2 * shared, c});
    }
    std::stable_sort(fits.begin(), fits.end(), [](const Fit &a, const Fit &b) { return a.distance < b.distance; });      // without any other evidence: the set with the same ids
    auto name = [&](size_t i) { return std::string(i < fits.size() ? SETS[fits[i].set].model : "no tables"); };
    auto tell = [&](size_t i) { return name(i) + text(": --set tables=%zu", i < fits.size() ? fits[i].set + 1 : 0); };
    auto use = [&](size_t i) {
        if (i >= fits.size()) return;
        const Set &s = SETS[fits[i].set];
        t.number = int(fits[i].set) + 1; t.model = s.model; t.full_range = s.full_range; t.cfg = fits[i].cfg;
    };
    if (want) {
        for (size_t i = 0; i < fits.size(); ++i) if (int(fits[i].set) + 1 == *want) use(i);
        if (*want && !t.number) t.doubts.push_back(*want > 0 && size_t(*want) <= SETS.size() ? std::string("the tables of ") + SETS[size_t(*want) - 1].model + " do not read this file" : text("there are no tables with the number %d", *want));
        return t;
    }
    if (fits.empty()) {
        t.doubts.push_back("a Sony recording, but it reads with none of the scaling tables known so far: brightness and colours are only roughly right");
        return t;
    }
    const std::vector<Run> runs = spans(w, ix, cfg);
    if (runs.empty()) {
        std::string others;
        for (size_t i = 1; i <= fits.size(); ++i) others += (i > 1 ? ", " : "") + tell(i);
        t.doubts.push_back("the scaling tables of the " + name(0) + " are a guess, there are no two keyframes to check them with (others: " + others + ")");
        use(0);
        return t;
    }
    std::vector<std::vector<Seam>> got((fits.size() + 1) * runs.size());
    for (size_t r = 0; r < runs.size(); ++r) {  // one after the other, because 4K takes much memory
        const Loaded l = w.load(ix, runs[r]);
        w.progress("picture", r, runs.size());
        w.each(fits.size() + 1, [&](size_t i) { got[i * runs.size() + r] = seams(i < fits.size() ? fits[i].cfg : base, ix, runs[r], l); }, crowd(cfg));
    }
    struct Score { size_t i; double jump = 9, step = 9; std::set<uint32_t> sure; };
    std::vector<Score> scores;
    for (size_t i = 0; i <= fits.size(); ++i) {
        Score s{i, 9, 9, {}};
        std::vector<double> jump, step;
        for (size_t r = 0; r < runs.size(); ++r) for (const Seam &x : got[i * runs.size() + r]) {
            jump.push_back(x.jump); step.push_back(x.step);
            if (x.step < SMOOTH) s.sure.insert(x.ids.begin(), x.ids.end());      // seen where that went well
        }
        if (!jump.empty()) s.jump = median(jump), s.step = median(step);
        scores.push_back(s);
        t.ranking.push_back({name(i), rounded(s.jump), std::round(s.step * 100) / 100});
    }
    std::vector<size_t> order(scores.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return scores[a].jump < scores[b].jump; });
    const std::vector<Report::TableFit> plain = t.ranking;
    for (size_t i = 0; i < order.size(); ++i) t.ranking[i] = plain[order[i]];
    const Score &best = scores[order[0]];
    std::string rest;
    size_t unseen = 0;
    for (uint32_t id : common) if (!best.sure.count(id)) rest += (rest.empty() ? "" : ", ") + text("%u", id), unseen += ids[id];
    if (best.step >= WRONG) t.doubts.push_back(text("a Sony recording, but none of the scaling tables known so far is right: every keyframe jumps (%.1f times the usual step with ", best.step) + name(best.i) + "), so brightness and colours are only roughly right");
    else if (best.step >= SMOOTH) t.doubts.push_back("the scaling tables (" + name(best.i) + text(") fit best of those known so far, but are not proven: keyframes jump %.1f times the usual step", best.step));
    else if (scores[order[1]].jump - best.jump < CLEAR) t.doubts.push_back("the scaling tables (" + name(best.i) + ") were a close call, runner-up " + tell(order[1]));
    else if (best.i < fits.size() && !rest.empty()) t.doubts.push_back("the scaling tables of the " + name(best.i) + " fit, but those with id " + rest + text(" could not be checked (%zu of %zu pictures)", unseen, ix.pics.size()));
    use(best.i);
    return t;
}

}
