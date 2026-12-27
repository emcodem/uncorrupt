#include "play.h"
#include "pcm.h"
#include <algorithm>
#include <stdexcept>

namespace uncorrupt {

std::vector<uint8_t> read(Source &src, uint64_t from, uint64_t to)
{
    std::vector<uint8_t> b(size_t(to - from));
    if (src.read(from, b.data(), b.size()) != b.size()) throw std::runtime_error("the input file became shorter");
    return b;
}

namespace {

constexpr size_t JOB = 32;                      // runs per decoder: fixed, so that the number of threads changes nothing

int sample_size(const media::Places &sound, int channels)
{
    const auto f = pcm_format(sound.codec);
    return f ? f->width * channels : 0;
}

std::vector<uint8_t> config(const media::Places &sound, int rate, int channels)
{
    std::vector<uint8_t> b;
    if (sound.codec == "alac") b = media::alac_config(rate, channels, sound.bits);
    if (sound.codec == "aac") b.resize(2), media::aac_config(rate, channels, b.data());
    return b;
}

int flac_bits(const media::Places &sound) { const auto f = pcm_format(sound.codec); return f && f->width > 2 ? 24 : 16; }

}

int64_t samples_in(const media::Places &sound, std::span<const Run> runs, int channels)
{
    const int k = sample_size(sound, channels);
    int64_t n = 0;
    for (const Run &r : runs) n += k ? int64_t(r.end - r.begin) / k : r.samples;
    return n;
}

Frames::Frames(Work &w, const media::Places &sound, std::span<const Run> all, int channels) : w(w), sound(sound), channels(channels), sample(sample_size(sound, channels))
{
    if (!sample) { runs.assign(all.begin(), all.end()); return; }
    for (const Run &r : all) {
        // every stretch starts with a whole sample, but the first one lies behind the file header: there the end counts
        uint64_t p = r.begin + (r.begin ? 0 : (r.end - r.begin) % uint64_t(sample));
        for (uint64_t k = 4096 * uint64_t(sample); r.end - p >= uint64_t(sample); p = runs.back().end) {
            k = std::min(k, (r.end - p) / uint64_t(sample) * uint64_t(sample));
            runs.push_back({p, p + k, 1, int64_t(k) / sample});
        }
    }
}

int64_t Frames::skip(int64_t left)
{
    while (done < runs.size() && runs[done].samples <= left) left -= runs[done++].samples;
    if (!sample || left <= 0 || done == runs.size()) return std::max<int64_t>(0, left);
    runs[done].begin += uint64_t(left) * uint64_t(sample); runs[done].samples -= left;
    return 0;
}

int Frames::next(media::Bytes &out)
{
    while (at == frames.size()) if (!more()) return 0;
    out = frames[at].b;
    return frames[at++].samples;
}

bool Frames::more()
{
    if (done == runs.size()) return false;
    first = done;
    data.clear(); frames.clear(); at = 0;
    for (uint64_t sum = 0; done < runs.size() && done < first + w.threads * JOB && sum < 32 << 20; ++done) {
        data.push_back(read(w.src, runs[done].begin, runs[done].end));
        sum += data.back().size();
    }
    if (sound.codec == "aac") { cut_aac(); return true; }
    for (size_t i = 0; i < data.size(); ++i) {
        const Run &r = runs[first + i];
        media::Bytes b = data[i];
        const int samples = int(r.samples / r.frames);
        if (r.frames == 1) { frames.push_back({b, samples}); continue; }
        for (size_t n; !b.empty() && (n = media::phone_frame(sound.codec, b[0])) != 0 && n <= b.size(); b = b.subspan(n)) frames.push_back({b.first(n), samples});
    }
    return true;
}

void Frames::cut_aac()
{
    std::vector<std::vector<media::Bytes>> cut((data.size() + JOB - 1) / JOB);
    std::vector<int64_t> wrong(cut.size());
    w.each(cut.size(), [&](size_t j) {
        std::optional<media::Aac> dec, judge;
        // What looks like sound by chance can claim any number of channels, and a player would stay with that from there on.
        auto add = [&](media::Bytes b) {
            if (!judge) judge.emplace(sound.rates[0], channels);
            for (const media::Sound &s : judge->feed(b).frames) if (s.rows.size() != size_t(channels)) { ++wrong[j]; judge.reset(); return; }
            cut[j].push_back(b);
        };
        for (size_t i = j * JOB; i < std::min(data.size(), (j + 1) * JOB); ++i) {
            media::Bytes b = data[i];
            // how many frames there are is known, so the last one needs no search
            for (int64_t left = runs[first + i].frames; left > 1 && !b.empty(); --left) {
                if (!dec) dec.emplace(sound.rates[0], channels);
                const size_t n = dec->length(b, 0, 1);
                if (!n || n >= b.size()) break;
                add(b.first(n));
                b = b.subspan(n);
            }
            if (!b.empty()) add(b);
        }
    });
    for (const auto &c : cut) for (media::Bytes b : c) frames.push_back({b, 1024});
    for (int64_t n : wrong) lost += n;
}

Player::Player(Work &w, const media::Places &sound, std::span<const Run> runs, int channels, int bits)
    : frames(w, sound, runs, channels), dec(sound.codec, sound.rates[0], channels, config(sound, sound.rates[0], channels)), bits(bits) {}

bool Player::next(std::vector<int32_t> &out)
{
    media::Bytes b;
    if (!frames.next(b)) return false;
    out = dec.feed(b, bits);
    return true;
}

Feed::Feed(Work &w, const media::Places &sound, std::span<const Run> runs, int rate, int channels, int64_t skip, Into into) : player(w, sound, runs, channels, flac_bits(sound))
{
    const auto f = pcm_format(sound.codec);
    source.rate = rate; source.channels = channels;
    source.skip = f ? player.frames.skip(skip) : skip;
    const bool wide = f && f->width == 4;
    if (f ? into == Into::mov || (wide && into == Into::mkv) : sound.codec == "aac" || sound.codec == "alac" || into == Into::mov || (into == Into::mkv && sound.codec != "qcelp")) {
        source.codec = sound.codec; source.config = config(sound, rate, channels);
        const bool turn = wide && !f->little && into == Into::mkv;       // players know only one byte order
        if (turn) source.codec.replace(source.codec.size() - 2, 2, "le");
        source.frame = [this, turn](media::Bytes &b) {
            const int n = player.frames.next(b);
            if (!n || !turn) return n;
            turned.assign(b.begin(), b.end());
            for (size_t i = 0; i + 3 < turned.size(); i += 4) std::reverse(turned.begin() + ptrdiff_t(i), turned.begin() + ptrdiff_t(i) + 4);
            b = turned;
            return n;
        };
        return;
    }
    source.bits = flac_bits(sound);
    source.pcm = [this](std::span<int32_t> out) {
        size_t n = 0;
        while (n < out.size()) {
            if (at == have.size()) { at = 0; if (!player.next(have)) { have.clear(); break; } continue; }
            const size_t k = std::min(out.size() - n, have.size() - at);
            std::copy_n(have.begin() + ptrdiff_t(at), k, out.begin() + ptrdiff_t(n));
            n += k; at += k;
        }
        return n;
    };
}

std::string spoken(const media::Places &s)
{
    if (const auto f = pcm_format(s.codec)) return text("uncompressed, %d bit", f->width * 8) + (f->real ? " floating point" : "");
    return s.codec == "aac" ? "AAC" : s.codec == "alac" ? "Apple Lossless" : s.codec == "amrnb" ? "AMR phone sound" : s.codec == "amrwb" ? "AMR wideband phone sound" : "QCELP phone sound";
}

}
