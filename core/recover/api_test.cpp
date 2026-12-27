// Exercises what the command line does not use: questions, late answers, cancelling, output into memory, one thread.
//   api_test FILE      a file with H.264 pictures and AAC sound, such as corpus/broken/openh264.bin
#include "recover.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
using namespace uncorrupt;

struct Memory : media::Sink {
    std::vector<uint8_t> &b;
    explicit Memory(std::vector<uint8_t> &b) : b(b) {}
    bool write(uint64_t at, media::Bytes x) override
    {
        if (b.size() < at + x.size()) b.resize(size_t(at + x.size()));
        if (!x.empty()) std::memcpy(b.data() + at, x.data(), x.size());
        return true;
    }
};
struct Broken : media::Sink { bool write(uint64_t at, media::Bytes) override { return at < 1 << 18; } };

static int wrong = 0;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); wrong += !ok; }
static int64_t setting(const Report &r, const char *name)
{
    if (r.video) for (const auto &f : r.video->config) if (f.first == name) return f.second[0];
    return -99;
}

class MemorySource : public Source {
public:
    explicit MemorySource(const std::vector<uint8_t> &b) : b(b) {}
    uint64_t size() const override { return b.size(); }
    size_t read(uint64_t at, uint8_t *to, size_t n) override
    {
        n = at < b.size() ? std::min(n, b.size() - size_t(at)) : 0;
        if (n) std::memcpy(to, b.data() + at, n);
        return n;
    }
private:
    const std::vector<uint8_t> &b;
};

// A Matroska file without its header, in which every block of the second track comes again as the third.
static std::vector<uint8_t> doubled(const std::vector<uint8_t> &mkv)
{
    const uint8_t id[] = {0x1f, 0x43, 0xb6, 0x75};
    std::vector<uint8_t> out;
    for (size_t p = size_t(std::search(mkv.begin(), mkv.end(), id, id + 4) - mkv.begin()); p + 12 < mkv.size();) {
        const bool cluster = mkv[p] == id[0], block = mkv[p] == 0xa3;
        if (!cluster && !block && mkv[p] != 0xe7 && mkv[p] != 0xbf) break;
        const size_t at = p + (cluster ? 4 : 1);
        size_t k = 1;
        while (k < 8 && !(mkv[at] >> (8 - k))) ++k;
        uint64_t size = mkv[at] & (0xff >> k);
        for (size_t i = 1; i < k; ++i) size = size << 8 | mkv[at + i];
        const size_t end = std::min<size_t>(mkv.size(), at + k + (cluster ? 0 : size_t(size)));
        out.insert(out.end(), mkv.begin() + ptrdiff_t(p), mkv.begin() + ptrdiff_t(end));
        if (block && mkv[at + k] == 0x82) {
            out.insert(out.end(), mkv.begin() + ptrdiff_t(p), mkv.begin() + ptrdiff_t(end));
            out[out.size() - (end - at - k)] = 0x83;
        }
        p = end;
    }
    return out;
}

static media::SoundSource tone(int channels, int samples)
{
    media::SoundSource s;
    s.channels = channels;
    s.pcm = [channels, left = size_t(samples * channels)](std::span<int32_t> out) mutable {
        const size_t n = std::min(out.size(), left);
        for (size_t i = 0; i < n; ++i) out[i] = int32_t(i % 1000);
        left -= n;
        return n;
    };
    return s;
}

int main(int n, char **a)
{
    if (n != 2) { fprintf(stderr, "usage: api_test FILE\n"); return 2; }
    FileSource src(a[1]);
    std::map<std::string, std::vector<uint8_t>> files;
    const Open memory = [&](const std::string &name) { files[name].clear(); return Output{name, std::make_unique<Memory>(files[name])}; };
    const auto self = std::this_thread::get_id();
    bool here = true, previews = true, wavs = true;
    int found = 0, stages = 0, asked = 0;
    std::map<std::string, std::pair<Sure, std::string>> said;
    std::optional<double> colour;
    Callbacks cb;
    cb.progress = [&](const char *, uint64_t, uint64_t) { here = here && std::this_thread::get_id() == self; ++stages; };
    cb.found = [&](const char *key, const std::string &, Sure sure, const std::string &text) { ++found; said[key] = {sure, text}; };
    cb.preview = [&](const std::string &, const std::string &, const Rgba &p) { previews = previews && p.width > 0 && p.data.size() == size_t(p.width) * size_t(p.height) * 4; };
    cb.ask = [&](const Question &q) -> std::optional<double> {
        ++asked;
        printf("     asked %s, suggested %g of %zu\n", q.topic.c_str(), q.suggested, q.options.size());
        for (const Choice &c : q.options) {
            if (!q.setting.empty()) previews = previews && c.preview && c.preview->width > 0;
            if (q.topic == "rate") wavs = wavs && c.wav.size() > 1000;
        }
        return q.topic == "colour" ? colour : std::nullopt;
    };
    Options one;
    one.threads = 1; one.wav = true;
    Recovery r(src, one, cb, memory);
    const Report first = r.run();
    check(first.ok() && first.video && first.audio, "recovered with one thread");
    check(here && found && stages, "callbacks on the calling thread");
    check(asked && previews && wavs, "questions with previews and sound samples");
    check(files["recovered.mkv"].size() > 1000 && files["audio.wav"].size() == 44 + size_t(first.audio ? first.audio->samples * first.audio->channels * 2 : 0), "files in memory");
    check(first.outputs.size() == 2, "one file with the video");
    check(said["container"].first == Sure::yes, "the kind of video is certain in the end");
    const std::vector<uint8_t> mkv = files["recovered.mkv"];

    Options many = one;
    many.threads = 7;
    Report other = Recovery(src, many, cb, memory).run();
    other.seconds = first.seconds;
    check(json(other) == json(first), "same report with seven threads");
    check(files["recovered.mkv"].size() == mkv.size(), "same size of the file with seven threads");

    asked = 0;
    Hints h;
    h.set["chroma_qp"] = 3; h.rate = 32000;
    const Report late = r.again(h);
    check(late.ok() && setting(late, "chroma_qp") == 3 && late.audio && late.audio->rate == 32000 && !asked, "late answers");
    check(std::none_of(late.uncertain.begin(), late.uncertain.end(), [](const std::string &s) { return s.rfind("chroma_qp=", 0) == 0; }), "an answered question is no close call");
    h = {};
    h.fps = 11; h.channels = 7; h.width = 5000; h.set["nonsense"] = 1;
    const Report bad = r.again(h);
    check(bad.ok() && first.video && bad.video && bad.video->fps == first.video->fps && bad.video->width == first.video->width && bad.uncertain.size() >= first.uncertain.size() + 4, "contradicted hints are dropped and reported");
    h = {};
    for (const char *kind : {"mp4", "mov"}) {
        h.container = kind;
        const Report as = r.again(h);
        const std::vector<uint8_t> &f = files[std::string("recovered.") + kind];
        check(as.ok() && as.outputs.size() == 2 && f.size() > 1000 && !std::memcmp(&f[4], "ftyp", 4), kind);
    }
    Options like = one;
    like.file = "Clip.1.M4V";
    check(Recovery(src, like, cb, memory).run().outputs.at(0) == "recovered.mp4", "the kind of the input's name");
    h = {};
    h.video_only = true;
    check(!r.again(h).audio, "pictures only");
    h = {};
    h.sound_only = true;
    const Report sound = r.again(h);
    check(sound.ok() && !sound.video && sound.audio && files["recovered.m4a"].size() > 1000, "sound only");

    for (const char *kind : {"matroska", "mp4"}) {
        std::vector<uint8_t> f;
        Memory to(f);
        const std::vector<media::SoundSource> two = {tone(2, 100000), tone(1, 70000)};
        const media::Written done = media::write(to, kind, {}, two);
        MemorySource in(f);
        const auto got = media::describe(f.size(), [&](uint64_t at, std::span<uint8_t> b) { return in.read(at, b.data(), b.size()); });
        check(done.error.empty() && done.samples == std::vector<int64_t>{100000, 70000} && got && got->tracks == 2 && got->channels == 2, "two sounds written");
    }
    if (first.audio && first.audio->codec == "aac") {      // the only sound that Matroska blocks tell apart
        const std::vector<uint8_t> f = doubled(mkv);
        MemorySource in(f);
        Recovery two(in, many, cb, memory);
        const Report rep = two.run();
        check(rep.ok() && rep.video && first.video && std::fabs(rep.video->fps - first.video->fps) < .01 && rep.audio && rep.more_audio.size() == 1 && rep.audio->samples == rep.more_audio[0].samples && rep.audio->samples > 48000, "Matroska with two sound tracks");
        check(said["sound"].second.rfind("There are 2 sound tracks, AAC", 0) == 0 && json(rep).find("\"more_audio\": [{\"codec\": \"aac\"") != std::string::npos, "both are reported");
        h = {};
        h.tracks = 3;
        const Report no = two.again(h);
        check(no.more_audio.size() == 1 && std::any_of(no.uncertain.begin(), no.uncertain.end(), [](const std::string &s) { return s.find("3 tracks: left out") != std::string::npos; }), "a wrong number of tracks is dropped and reported");
    }

    colour = 2;
    if (first.choices.count("chroma_qp")) check(setting(Recovery(src, many, cb, memory).run(), "chroma_qp") == 2, "answer used at once");
    int polls = 0;
    Callbacks stop;
    stop.cancelled = [&] { return ++polls > 20; };
    Recovery half(src, many, stop, memory);
    check(half.run().status == "cancelled", "cancelled");
    polls = -1000000;
    check(half.again({}).status == "failed", "nothing to go on with after half a search");
    check(Recovery(src, many, {}, [](const std::string &name) { return Output{name, nullptr}; }).run().status == "failed", "output cannot be opened");
    check(Recovery(src, many, {}, [](const std::string &name) { return Output{name, std::make_unique<Broken>()}; }).run().status == "failed", "disk full");
    printf("%d wrong\n", wrong);
    return wrong != 0;
}
