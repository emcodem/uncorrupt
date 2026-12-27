#include "probe.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <functional>

namespace uncorrupt {
namespace {

using Bytes = std::span<const uint8_t>;
constexpr size_t LOOK = 16 << 20;

const int LAYER3[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}, LAYER2[16] = {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0};
size_t mpeg_audio(const uint8_t *b, const int (&rates)[16])
{
    const int rate = rates[b[2] >> 4], hz = std::array{44100, 48000, 32000, 0}[b[2] >> 2 & 3];
    return rate && hz ? size_t(144000 * rate / hz + (b[2] >> 1 & 1)) : 0;
}

// The size of a frame that starts with these 8 bytes, or 0
size_t mp3(const uint8_t *b) { return b[0] == 0xff && (b[1] & 0xfe) == 0xfa ? mpeg_audio(b, LAYER3) : 0; }
size_t mp2(const uint8_t *b) { return b[0] == 0xff && (b[1] & 0xfe) == 0xfc ? mpeg_audio(b, LAYER2) : 0; }
size_t adts(const uint8_t *b)
{
    const size_t n = size_t(b[3] & 3) << 11 | size_t(b[4]) << 3 | b[5] >> 5;
    return b[0] == 0xff && (b[1] & 0xf6) == 0xf0 && n > 7 ? n : 0;
}
size_t ac3(const uint8_t *b)
{
    const int c = b[4] >> 6, f = b[4] & 63;
    if (b[0] != 0x0b || b[1] != 0x77 || c > 2 || f > 37) return 0;
    const int rate = std::array{32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640}[size_t(f >> 1)];
    return size_t(2 * (c == 0 ? 2 * rate : c == 1 ? 320 * rate / 147 + (f & 1) : 3 * rate));
}
size_t block(const uint8_t *b)                  // Matroska's
{
    if ((b[0] != 0xa3 && b[0] != 0xa0) || b[1] < 0x10) return 0;
    const int k = std::countl_zero(b[1]) + 1;
    if (b[0] == 0xa0 && b[1 + k] != 0xa1) return 0;      // a group always starts with its block
    size_t n = b[1] & (0xffu >> k);
    for (int i = 1; i < k; ++i) n = n << 8 | b[1 + i];
    return n + 1 + size_t(k);
}
size_t avi(const uint8_t *b)
{
    if (b[0] != '0' || b[1] < '0' || b[1] > '9' || (std::memcmp(b + 2, "dc", 2) && std::memcmp(b + 2, "db", 2) && std::memcmp(b + 2, "wb", 2))) return 0;
    const size_t k = size_t(b[4]) | size_t(b[5]) << 8 | size_t(b[6]) << 16 | size_t(b[7]) << 24;
    return 8 + k + k % 2;
}

struct Chain { size_t bytes = 0, from = 0, to = 0; };
// Bytes covered by rows of frames that each end where the next one starts, and where they lie.
Chain chain(Bytes d, uint8_t first, size_t (*size)(const uint8_t *))
{
    Chain c;
    for (size_t p = 0; p + 8 <= d.size();) {
        const auto *k = static_cast<const uint8_t *>(std::memchr(&d[p], first, d.size() - 7 - p));
        if (!k) break;
        size_t q = p = size_t(k - d.data()), n = 0;
        for (size_t z; q + 8 <= d.size() && (z = size(&d[q])) != 0; q += std::min(z, d.size())) ++n;      // a size can be up to 4 GB, too much to add where size_t has 32 bits
        if (n < 8) { ++p; continue; }
        const size_t end = std::min(q, d.size());
        if (!c.bytes) c.from = p;
        c.bytes += end - p; c.to = end; p = q;
    }
    return c;
}

double transport(Bytes d, size_t stride)
{
    if (d.size() <= stride * 20) return 0;
    // lost bytes shift the raster, so look at it in pieces
    const size_t rows = std::min<size_t>(d.size() / stride, 100);
    double sum = 0;
    size_t parts = 0;
    for (size_t p = 0; p + rows * stride <= d.size(); p += rows * stride, ++parts) {
        std::vector<size_t> n(stride);
        for (size_t i = 0; i < rows * stride; ++i) n[i % stride] += d[p + i] == 0x47;
        sum += double(*std::max_element(n.begin(), n.end())) / double(rows);
    }
    return sum / double(parts);
}

// Share of the bytes between the first and the last place where test holds, if it does so often enough.
double spread(Bytes d, uint8_t first, size_t apart, const std::function<bool(const uint8_t *)> &test)
{
    size_t n = 0, from = 0, to = 0;
    for (size_t p = 0; p + 5 <= d.size(); ++p) {
        const auto *k = static_cast<const uint8_t *>(std::memchr(&d[p], first, d.size() - 4 - p));
        if (!k) break;
        p = size_t(k - d.data());
        if (!test(k)) continue;
        if (!n++) from = p;
        to = p;
    }
    const double s = double(to - from) / double(d.size());
    return n > 3 && s > .3 && d.size() / n < apart ? .95 * s : 0;
}

std::vector<Sign> look(Bytes d, uint64_t offset, bool more)
{
    std::vector<Sign> out;
    const double n = double(d.size());
    // a clear block of it between unrelated data counts too
    auto add = [&](const char *name, const char *demuxer, size_t from, size_t to, double all, double dense, bool enough) {
        if (all > .8 || !enough || dense < .8) out.push_back({all, name, demuxer, offset, 0});
        else out.push_back({.95 * dense, name, demuxer, offset + from, more && to + 65536 > d.size() ? 0 : offset + to});
    };
    for (size_t stride : {188, 192, 204}) if (const double s = transport(d, stride); s > .8) out.push_back({s, "MPEG transport stream", "mpegts"});
    struct Frames { const char *name, *demuxer; uint8_t first; size_t (*size)(const uint8_t *); };
    for (const Frames &f : {Frames{"MP3", "mp3", 0xff, mp3}, {"MP2", "mp3", 0xff, mp2}, {"AAC", "aac", 0xff, adts}, {"AC-3", "ac3", 0x0b, ac3}}) {
        const Chain c = chain(d, f.first, f.size);
        if (c.bytes) add(f.name, f.demuxer, c.from, c.to, double(c.bytes) / n, double(c.bytes) / double(c.to - c.from), c.bytes >= 30000);
    }
    out.push_back({double(chain(d, 0xa3, block).bytes) / n, "Matroska"});
    out.push_back({double(chain(d, '0', avi).bytes) / n, "AVI"});
    if (const auto f = flac_frames(d); f.size() > 8) {
        // the same settings again and a higher number, which sorts as its bytes do
        size_t next = 0;
        for (size_t i = 1; i < f.size(); ++i) next += d[f[i] + 1] == d[f[i - 1] + 1] && (d[f[i] + 2] ^ d[f[i - 1] + 2]) % 16 == 0 && std::memcmp(&d[f[i] + 4], &d[f[i - 1] + 4], 7) > 0;
        const size_t span = f.back() - f[0];
        if (next * 2 > f.size()) add("FLAC", "flac", size_t(f[0]), std::min<size_t>(d.size(), size_t(f.back()) + 2 * span / f.size()), double(span) / n, 1, span >= 30000 && span / f.size() <= 40000);
    }
    out.push_back({spread(d, 'O', 100000, [](const uint8_t *b) { return !std::memcmp(b, "OggS", 5); }), "Ogg", "ogg"});
    out.push_back({spread(d, 'i', 12 << 20, [](const uint8_t *b) { return !std::memcmp(b, "icpf", 4); }), "ProRes"});
    out.push_back({spread(d, 0xff, 2 << 20, [](const uint8_t *b) { return b[1] == 0xd8 && b[2] == 0xff && std::memchr("\xdb\xe0\xe1\xc0\xc4\xfe", b[3], 6); }), "Motion JPEG"});
    const double ps = spread(d, 0, 100000, [](const uint8_t *b) { return !b[1] && b[2] == 1 && b[3] == 0xba; });
    out.push_back({ps, "MPEG program stream", "mpeg"});
    uint8_t last = 0;
    size_t codes[256] = {}, total = 0, slices = 0, heads = 0, inrow = 0;      // heads: sequence headers with legal shape and rate, and a marker bit
    for (size_t p = 0; p + 12 < d.size(); ++p) {
        if (d[p + 2] > 1) { p += 2; continue; }
        if (d[p] || d[p + 1] || d[p + 2] != 1) continue;
        const uint8_t *b = &d[p + 3];
        // slices are numbered from the top of each picture, which chance does not do
        if (b[0] && b[0] < 0xb0) ++slices, inrow += b[0] == last || b[0] == last + 1;
        last = b[0] < 0xb0 ? b[0] : 0;
        ++codes[b[0]]; ++total; p += 2;
        heads += b[0] == 0xb3 && b[4] >> 4 >= 1 && b[4] >> 4 <= 14 && (b[4] & 15) >= 1 && (b[4] & 15) <= 8 && b[7] & 0x20 && (b[1] || b[2] >> 4) && (b[2] & 15 || b[3]);
    }
    if (total > 8 && ps <= .3 && heads && heads > codes[0xb3] / 2 && codes[0] >= heads && double(slices) > .7 * double(total) && inrow * 2 > slices) out.push_back({.9, "MPEG-2 video", "mpegvideo"});
    // Too little to go by, but enough for a closer look. Of the first kind chance makes one in 4 GB, of the second one in 4 MB.
    if (codes[0xb6] >= 5 && codes[0xb6] > d.size() >> 21) out.push_back({.15, "MPEG-4"});
    size_t h263 = 0;
    for (size_t p = 0; p + 4 < d.size(); ++p) if (d[p + 1]) ++p; else h263 += !d[p] && (d[p + 2] & 0xfc) == 0x80;
    if (h263 > std::max<size_t>(4, d.size() >> 18)) out.push_back({.12, "H.263"});
    std::erase_if(out, [](const Sign &s) { return s.share <= .1; });
    std::stable_sort(out.begin(), out.end(), [](const Sign &a, const Sign &b) { return a.share > b.share; });
    return out;
}

}

std::vector<uint64_t> flac_frames(Bytes d)
{
    std::vector<uint64_t> out;
    for (size_t p = 0; p + 16 <= d.size(); ++p) {
        const auto *b = static_cast<const uint8_t *>(std::memchr(&d[p], 0xff, d.size() - 15 - p));
        if (!b) break;
        p = size_t(b - d.data());
        if ((b[1] & 0xfe) != 0xf8 || b[2] < 0x10 || b[2] >= 0xf0 || (b[2] & 15) == 15 || b[3] >= 0xb0 || b[3] & 1) continue;
        const int size = b[2] >> 4, rate = b[2] & 15, k = b[4] < 128 ? 1 : std::countl_one(b[4]);
        if (k == 8) continue;
        const int q = 4 + k + (size == 6) + 2 * (size == 7) + (rate == 12) + 2 * (rate == 13 || rate == 14);
        uint8_t crc = 0;
        for (int i = 0; i < q; ++i) { crc ^= b[i]; for (int j = 0; j < 8; ++j) crc = uint8_t(crc << 1 ^ (crc & 128 ? 7 : 0)); }
        if (crc == b[q]) out.push_back(p);
    }
    return out;
}

std::vector<Sign> probe(Source &src)
{
    std::vector<uint8_t> d(size_t(std::min<uint64_t>(LOOK, src.size())));
    d.resize(src.read(0, d.data(), d.size()));
    std::vector<Sign> out = look(d, 0, src.size() > d.size());
    if (!out.empty() || src.size() < 2 * LOOK) return out;
    // the start of the file may be lost altogether
    const uint64_t half = src.size() / 2;
    d.resize(src.read(half, d.data(), d.size()));
    out = look(d, half, true);
    for (Sign &s : out) if (s.from == half) s.from = 0;
    return out;
}

}
