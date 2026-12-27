// Prints everything the analysis finds in a file as JSON, for tests/full/analysis_parity.py.
#include "analysis/infer.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

using namespace uncorrupt;
namespace {

bool first_item = true;
void key(const char *name) { std::printf("%s\n\"%s\": ", first_item ? "" : ",", name); first_item = false; }

template <class T, class F> void list(const T &v, F f)
{
    std::printf("[");
    bool first = true;
    for (const auto &x : v) { if (!first) std::printf(", "); first = false; f(x); }
    std::printf("]");
}
void number(unsigned long long v) { std::printf("%llu", v); }
void hex(const std::vector<uint8_t> &b) { std::printf("\""); for (uint8_t x : b) std::printf("%02x", x); std::printf("\""); }
void units(const char *name, std::span<const Unit> v) { key(name); list(v, [](const Unit &u) { std::printf("[%llu,%llu,%llu]", (unsigned long long)u.pos, (unsigned long long)u.end, (unsigned long long)u.size); }); }

void guesses(const std::vector<Guess> &v)
{
    list(v, [](const Guess &g) {
        const Config &c = g.cfg;
        std::printf("\n[%.17g, [%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%u,", g.score, c.log2_frame_num, c.frame_mbs_only, c.poc_type, c.log2_poc, c.cabac,
                    c.deblock_ctl, c.weighted_pred, c.weighted_bipred, c.nref0, c.nref1, c.pps_id);
        list(c.more_pps, [](uint32_t x) { number(x); });
        std::printf("], "); hex(c.headers()); std::printf("]");
    });
}

// Parameter sets for many settings, whether or not they make sense together.
void sets()
{
    std::vector<Config> v;
    uint32_t seed = 1;
    auto pick = [&](int n) { seed = seed * 1103515245u + 12345u; return int((seed >> 16) % uint32_t(n)); };
    for (int i = 0; i < 400; ++i) {
        Config c;
        c.width_mbs = 1 + pick(256); c.height_mbs = 2 + 2 * pick(100); c.log2_frame_num = 4 + pick(13); c.poc_type = pick(3); c.log2_poc = 4 + pick(13);
        c.frame_mbs_only = pick(2); c.cabac = pick(2); c.init_qp = pick(52); c.t8x8 = pick(2); c.deblock_ctl = pick(2); c.weighted_pred = pick(2);
        c.weighted_bipred = pick(3); c.nref0 = 1 + pick(32); c.nref1 = 1 + pick(32); c.chroma_qp = pick(25) - 12; c.constrained_intra = pick(2);
        c.pps_id = uint32_t(pick(256)); c.max_refs = pick(17); c.crop_bottom = pick(16); c.crop_right = pick(16); c.reorder = pick(17);
        c.fps = pick(4) ? 0 : pick(24000) / 100.0; c.scaling = pick(2); c.full_range = pick(2);
        if (!pick(3)) c.more_pps = {uint32_t(pick(256)), uint32_t(pick(256))};
        v.push_back(c);
    }
    key("sets"); list(v, [](const Config &c) { hex(c.headers()); });
}

void file(const char *path, size_t chunk)
{
    FileSource src(path, chunk);
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<double> times;
    auto lap = [&] { times.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()); };

    const std::vector<Unit> prefixed = length_prefixed(src);
    lap();
    const std::vector<Unit> marked = annexb(src);
    lap();
    units("units", prefixed);
    units("annexb", marked);
    // any rule will do to test the filter
    units("dropped", length_prefixed(src, AVC, 1 << 20, [](std::span<const uint8_t> b) { unsigned s = 0; for (uint8_t x : b) s += x; return s % 5 == 0; }));

    std::vector<Slice> slices;
    auto load = [&](const std::vector<Unit> &v) { slices.clear(); for (const Unit &u : v) { const Slice s = read_slice(src, u); if (AVC.vcl(s.header) && u.size > 1) slices.push_back(s); } };
    load(prefixed);
    const std::vector<Unit> *used = &prefixed;
    if (pictures(slices).size() < 3) { used = &marked; load(marked); }
    lap();
    const std::vector<Guess> g = infer(slices);
    lap();
    key("infer"); guesses(g);
    std::vector<Slice> pics;
    for (const Picture &p : pictures(slices)) pics.push_back(slices[p.first]);
    key("pictures"); number(pics.size());
    key("order"); list(g, [&](const Guess &x) { list(order(pics, x.cfg), number); });
    key("consistent"); list(g, [&](const Guess &x) { list(consistent(pics, x.cfg), number); });
    if (!g.empty()) {
        const Config &c = g[0].cfg;
        const auto accept = [&](const Unit &u) { return readable(src, u, c); };
        key("readable"); list(*used, [&](const Unit &u) { number(accept(u)); });
        const std::vector<Unit> more = fill(src, prefixed, AVC, accept);
        units("filled", more);
        units("missing", missing(src, prefixed, more, c));
        std::vector<Unit> some;                 // with holes, so that there is something to find
        for (size_t i = 0; i < prefixed.size(); ++i) if (i % 7 != 3 && i % 11 != 4) some.push_back(prefixed[i]);
        const std::vector<Unit> again = fill(src, some, AVC, accept);
        units("filled_holes", again);
        units("missing_holes", missing(src, some, again, c));
        lap();
    }
    key("seconds"); list(times, [](double t) { std::printf("%.3f", t); });
}

}

int main(int argc, char **argv)
{
    size_t chunk = size_t(1) << 20;
    const char *path = nullptr;
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--chunk") && i + 1 < argc) chunk = size_t(std::strtoull(argv[++i], nullptr, 10));
        else path = argv[i];
    if (!path) { std::fprintf(stderr, "analysis_dump FILE [--chunk BYTES], or --sets instead of FILE\n"); return 2; }
    try {
        std::printf("{");
        if (!std::strcmp(path, "--sets")) sets(); else file(path, chunk);
        std::printf("\n}\n");
    } catch (const std::exception &e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    return 0;
}
