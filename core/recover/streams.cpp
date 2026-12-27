// Streams that describe themselves, such as MPEG transport streams and MP3: FFmpeg only needs telling what it is.
#include "streams.h"
#include "play.h"
#include <array>

namespace uncorrupt {
namespace {

// Part of the input, with something put in front of it.
class Part : public Source {
public:
    Part(Source &src, std::vector<uint8_t> head, uint64_t from, uint64_t to) : src(src), head(std::move(head)), from(from), to(to) {}
    uint64_t size() const override { return head.size() + (to - from); }
    size_t chunk() const override { return src.chunk(); }
    size_t read(uint64_t at, uint8_t *b, size_t n) override
    {
        size_t k = 0;
        for (; k < n && at < head.size(); ++k) b[k] = head[size_t(at++)];
        const uint64_t p = from + (at - std::min<uint64_t>(at, head.size()));
        return p < to && k < n ? k + src.read(p, b + k, size_t(std::min<uint64_t>(n - k, to - p))) : k;
    }
private:
    Source &src;
    const std::vector<uint8_t> head;
    const uint64_t from, to;
};

// What a FLAC file starts with, made from the header of its first intact frame, which is at p.
std::vector<uint8_t> flac_head(Source &src, uint64_t p)
{
    const std::vector<uint8_t> h = read(src, p, p + 4);
    const uint64_t rate = std::array{44100, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000, 44100, 44100, 44100, 44100}[h[2] & 15];
    const uint64_t channels = h[3] >> 4 > 7 ? 2 : (h[3] >> 4) + 1, bits = std::array{16, 8, 12, 16, 16, 20, 24, 16}[h[3] >> 1 & 7];
    std::vector<uint8_t> b = {'f', 'L', 'a', 'C', 0x80, 0, 0, 34, 0, 16, 0xff, 0xff};
    b.resize(18);
    for (int k = 56; k >= 0; k -= 8) b.push_back(uint8_t((rate << 44 | (channels - 1) << 41 | (bits - 1) << 36) >> k));
    b.resize(8 + 34);
    return b;
}

}

std::string title(const std::string &codec)
{
    static const std::map<std::string, std::string> NAMES = {{"h264", "H.264"}, {"hevc", "HEVC"}, {"mpeg1video", "MPEG-1"}, {"mpeg2video", "MPEG-2"}, {"mpeg4", "MPEG-4 Part 2"}, {"vp8", "VP8"}, {"vp9", "VP9"}, {"av1", "AV1"}, {"theora", "Theora"},
        {"aac", "AAC"}, {"mp2", "MP2"}, {"mp3", "MP3"}, {"ac3", "AC-3"}, {"eac3", "E-AC-3"}, {"opus", "Opus"}, {"vorbis", "Vorbis"}, {"flac", "FLAC"}};
    const auto k = NAMES.find(codec);
    return k == NAMES.end() ? codec : k->second;
}

std::optional<Streams> find_stream(Work &w, const Sign &sign)
{
    w.stage("headers");
    uint64_t from = sign.from;
    const uint64_t to = sign.to ? sign.to : w.src.size();
    std::vector<uint8_t> head;
    if (sign.name == "FLAC") {
        const uint64_t look = std::min<uint64_t>(to, from + (4 << 20));
        const std::vector<uint64_t> f = flac_frames(read(w.src, from, look));
        if (f.empty()) return {};
        from += f[0]; head = flac_head(w.src, from);
    }
    auto part = std::make_shared<Part>(w.src, std::move(head), from, to);
    const media::Reading in{part->size(), [part](uint64_t at, std::span<uint8_t> b) { return part->read(at, b.data(), b.size()); }};
    Streams s;
    for (const media::Stream &x : media::streams_in(in, sign.demuxer)) {
        if (x.width && s.picture.empty()) s.picture = x.codec, s.width = x.width, s.height = x.height;
        if (x.rate && !s.sound.empty()) s.more.push_back({x.codec, x.channels, x.rate, 0, 1});
        if (x.rate && s.sound.empty()) s.sound = x.codec, s.rate = x.rate, s.channels = x.channels;
    }
    if (s.picture.empty() && s.sound.empty()) return {};
    s.container = sign.name; s.looks = "The file reads as " + sign.name + ", which needs no index.";
    s.write = [&w, in, demuxer = sign.demuxer](media::Sink &out, const char *format, bool pictures, bool sound) {
        return media::remux(in, demuxer, out, format, pictures, sound, [&w, size = in.size, last = uint64_t(0)](uint64_t at) mutable { if (at > last + (1 << 20)) last = at, w.check(), w.progress("write", at, size); });
    };
    return s;
}

}
