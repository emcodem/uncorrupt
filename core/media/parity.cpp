// Runs the library on data prepared by tests/full/media_parity.py and prints what came out, for comparison with the prototype.
//   judge PICTURES SETTINGS       every setting alone, then all at once on 8 threads
//   aac GAPS                      find_aac, then frames and samples at the first rate that fits
//   write OUT PICTURES SETTINGS ORDER NUM DEN [aac|pcm FILE RATE CHANNELS SKIP]
//   rate FPS...                   Rate::of
// Lists are stored as u32 count, then u32 size and bytes of every entry; pictures are a list of such lists.
#include "media.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
using namespace uncorrupt::media;
using Buffer = std::vector<uint8_t>;

static Buffer load(const char *path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    return Buffer(std::istreambuf_iterator<char>(f), {});
}

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

static std::vector<Bytes> list(Bytes b) {
    std::vector<Bytes> out;
    size_t p = 4;
    for (uint32_t i = 0, n = u32(b.data()); i < n; i++) { size_t k = u32(&b[p]); out.push_back(b.subspan(p + 4, k)); p += 4 + k; }
    return out;
}

static uint32_t crc(const void *data, size_t n, uint32_t c = 0) {      // same as zlib.crc32
    static const std::vector<uint32_t> table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = x & 1 ? x >> 1 ^ 0xEDB88320u : x >> 1; t[i] = x; }
        return t;
    }();
    c = ~c;
    for (const uint8_t *p = static_cast<const uint8_t *>(data), *e = p + n; p < e; p++) c = table[(c ^ *p) & 255] ^ c >> 8;
    return ~c;
}

static std::string describe(const Verdict &v) {
    uint32_t pixels = 0, words = 0;
    for (const Image &m : v.images)
        for (int p = 0; p < m.planes(); p++)
            for (int y = 0; y < m.plane_height(p); y++) pixels = crc(m.data(p) + m.stride(p) * y, size_t(m.plane_width(p)) * (m.bits() > 8 ? 2 : 1), pixels);
    for (const std::string &s : v.log) words = crc("\n", 1, crc(s.data(), s.size(), words));
    char t[200];
    snprintf(t, sizeof t, "%d %d %lld %lld %lld %zu %08x %zu %08x", v.frames, v.bad_frames, (long long)v.concealed, (long long)v.errors, (long long)v.total, v.images.size(), pixels, v.log.size(), words);
    return t;
}

static int judges(char **a) {
    Buffer pb = load(a[0]), sb = load(a[1]);
    std::vector<Picture> pics;
    for (Bytes p : list(pb)) pics.push_back(list(p));
    std::vector<Bytes> set = list(sb);       // u32 width, u32 height, headers
    auto one = [&](Bytes s) { return describe(judge(s.subspan(8), int(u32(&s[0])), int(u32(&s[4])), pics, SIZE_MAX, true)); };
    std::vector<std::string> alone;
    for (Bytes s : set) { alone.push_back(one(s)); printf("alone %s\n", alone.back().c_str()); }
    std::vector<std::thread> pool;
    std::atomic<size_t> next = 0, wrong = 0;
    size_t jobs = std::max<size_t>(8, set.size() * 2);
    for (int t = 0; t < 8; t++) pool.emplace_back([&] { for (size_t i; (i = next++) < jobs; ) wrong += one(set[i % set.size()]) != alone[i % set.size()]; });
    for (std::thread &t : pool) t.join();
    printf("parallel %zu %zu\n", jobs, size_t(wrong));
    return 0;
}

static int sound(char **a) {
    Buffer gb = load(a[0]);
    std::vector<Bytes> gaps = list(gb);
    std::optional<AacTrack> t = find_aac(gaps);
    if (!t) { printf("none\n"); return 0; }
    printf("track %d %.17g\nrates", t->channels, t->clean);
    for (int r : t->rates) printf(" %d", r);
    printf("\ncounts");
    for (int64_t n : t->counts) printf(" %lld", (long long)n);
    auto spans = [&](const char *name, const std::vector<Bytes> &bs) {
        printf("\n%s", name);
        for (Bytes b : bs) printf(" %zu:%zu", size_t(b.data() - gb.data()), b.size());
    };
    spans("runs", t->runs);
    std::vector<Bytes> frames = aac_frames(t->runs, t->rates[0], t->channels);
    spans("frames", frames);
    Aac dec(t->rates[0], t->channels);
    std::vector<Bytes> walked;
    for (Bytes g : gaps) for (Range r : dec.walk(g, t->channels == 1 ? 0 : 0x20)) walked.push_back(g.subspan(r.begin, r.end - r.begin));
    spans("walk", walked);
    for (const std::vector<Bytes> *b : {&t->runs, &frames}) {
        std::vector<int16_t> pcm = pcm16(aac(*b, t->rates[0], t->channels));
        printf("\npcm %zu %08x", pcm.size() / size_t(t->channels), crc(pcm.data(), pcm.size() * 2));
    }
    printf("\n");
    return 0;
}

static int writes(int n, char **a) {
    Buffer pb = load(a[1]), headers = load(a[2]), ob = load(a[3]), sb;
    std::vector<Bytes> pics = list(pb), frames;
    std::vector<int64_t> order(ob.size() / 8);
    if (!ob.empty()) memcpy(order.data(), ob.data(), order.size() * 8);
    VideoSource v{headers, order, {atoi(a[4]), atoi(a[5])}, nullptr};
    Buffer hold;                             // only the current picture, to prove that nothing older is touched
    v.picture = [&](size_t i, Picture &out) { hold.assign(pics[i].begin(), pics[i].end()); out = list(hold); return true; };
    SoundSource s;
    size_t at = 0;
    if (n > 6) {
        sb = load(a[7]);
        s.rate = atoi(a[8]); s.channels = atoi(a[9]); s.skip = atoll(a[10]);
        if (!strcmp(a[6], "aac")) {
            frames = list(sb);
            s.frame = [&](Bytes &b) { if (at == frames.size()) return 0; b = frames[at++]; return 1024; };
        } else s.pcm = [&](std::span<int32_t> out) {
            size_t k = std::min(out.size(), (sb.size() - at) / 2);
            for (size_t i = 0; i < k; i++, at += 2) { int16_t x; memcpy(&x, sb.data() + at, 2); out[i] = x; }
            return k;
        };
    }
    Written w = write(a[0], v, {&s, n > 6 ? size_t(1) : 0});
    printf("written %zu %lld %s\n", w.pictures, w.samples.empty() ? 0LL : (long long)w.samples[0], w.error.c_str());
    return !w.error.empty();
}

int main(int n, char **a) {
    if (n == 4 && !strcmp(a[1], "judge")) return judges(a + 2);
    if (n == 3 && !strcmp(a[1], "aac")) return sound(a + 2);
    if ((n == 8 || n == 13) && !strcmp(a[1], "write")) return writes(n - 2, a + 2);
    if (n > 2 && !strcmp(a[1], "rate")) {
        for (int i = 2; i < n; i++) { Rate r = Rate::of(atof(a[i])); printf("%d/%d\n", r.num, r.den); }
        return 0;
    }
    fprintf(stderr, "see the top of parity.cpp\n");
    return 2;
}
