// Decoding and writing through FFmpeg's libraries. Callers need none of FFmpeg's own headers.
// Everything here may be used from several threads at once, each object by one thread at a time.
// FFmpeg has a single log callback per process: this library takes it over at first use.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
struct AVFrame;
struct AVCodecContext;

namespace uncorrupt::media {
using Bytes = std::span<const uint8_t>;
using Picture = std::vector<Bytes>;          // NAL units of one picture, without start codes

// ---- H.264 judge ----

class Image {                                // a decoded picture, cropped; copies share the pixels
public:
    explicit Image(std::shared_ptr<AVFrame> f) : f(std::move(f)) {}
    int width() const, height() const;
    int bits() const;                        // per sample; above 8 each sample takes two bytes, low byte first
    int planes() const;                      // 3, or 1 without colour
    int plane_width(int p) const, plane_height(int p) const;      // in samples
    const uint8_t *data(int p) const;
    ptrdiff_t stride(int p) const;           // bytes from one row to the next
    int64_t number() const;                  // of the picture it was decoded from, only from play()
    char type() const;                       // I, P or B as stored
    int pixels() const;                      // FFmpeg's number for the layout of the pixels
private:
    std::shared_ptr<AVFrame> f;
};

struct Verdict {
    int frames = 0, bad_frames = 0;
    int64_t concealed = 0, errors = 0, total = 0;      // concealed and total in macroblocks
    std::vector<Image> images;               // the last ones, as many as asked for
    std::vector<std::string> log;            // only if asked for
    bool clean() const { return frames > 0 && !bad_frames && !concealed && !errors; }
    int64_t decoded() const { return frames && total > concealed ? total - concealed : 0; }
};

// Decodes the pictures with the given Annex-B parameter sets and reports how it went. keep: how many of the last images to return.
Verdict judge(Bytes headers, int width_mbs, int height_mbs, std::span<const Picture> pictures, size_t keep = 0, bool log = false);

// Decodes the pictures and shows what comes out, in the order it is meant to be seen. Returns how often the decoder failed.
// codec: a name FFmpeg has a decoder for, such as "hevc".
int64_t play(const char *codec, Bytes headers, std::span<const Picture> pictures, const std::function<void(const Image &)> &show);

// Any decoder, one packet at a time. What it says and what comes out tell whether the packet is what it was taken for.
class Trial {
public:
    // strict: do not make allowances for the mistakes of known encoders
    explicit Trial(const std::string &codec, Bytes config = {}, bool strict = false);
    ~Trial();
    Trial(const Trial &) = delete;
    Trial &operator=(const Trial &) = delete;
    struct Fed {
        std::vector<Image> images;
        int rate = 0, channels = 0;          // of sound that came out
        bool refused = false;
        std::vector<std::string> said;
    };
    Fed feed(Bytes b);
private:
    AVCodecContext *c;
};

// What complete parameter sets say beyond the pictures themselves; found by decoding some.
struct Stored { double fps = 0; bool full_range = false; };      // fps 0: not stored; full: brightness from 0 to 255, not from 16 to 235
Stored stored(const char *codec, Bytes headers, std::span<const Picture> pictures);

// ---- A working file ----

struct Recording {
    std::string video, audio;                // FFmpeg's names such as h264, aac, pcm_s16be; empty: no such stream
    std::vector<uint8_t> headers;            // of the video: avcC, hvcC or start codes
    int width = 0, height = 0, rate = 0, channels = 0;
    int tracks = 0;                          // of sound
    double fps = 0;
};
// The first video and the first sound of a file that is read through a function; read returns fewer bytes only at the end.
std::optional<Recording> describe(uint64_t size, const std::function<size_t(uint64_t at, std::span<uint8_t> to)> &read);

// ---- AAC without headers ----

extern const int AAC_RATES[12];
bool aac_config(int rate, int channels, uint8_t out[2]);      // AudioSpecificConfig, AAC-LC; false for a rate AAC does not have

struct Sound {                               // one row of samples per channel; float as decoded
    int rate = 0;
    std::vector<std::vector<float>> rows;
};
struct Range { size_t begin, end; };

class Aac {                                  // raw AAC decoder that can also tell where a frame ends
public:
    Aac(int rate, int channels);
    ~Aac();
    Aac(const Aac &) = delete;
    Aac &operator=(const Aac &) = delete;
    struct Fed {
        std::vector<Sound> frames;           // only if asked for; empty after an error
        int64_t count = 0;                   // frames that came out, also those before an error
        bool clean = false;                  // something came out, and the decoder had nothing to say
    };
    Fed feed(Bytes b, bool keep = true);
    // Exact size of the frame at p, or 0. Never less than least: small ones are too often chance.
    size_t length(Bytes d, size_t p, size_t least = 6);
    // Frames inside a gap that also holds other things. lead: first byte of a frame, lowest bit cleared.
    std::vector<Range> walk(Bytes d, uint8_t lead);
private:
    AVCodecContext *c;
};

struct AacTrack {
    int channels = 0;
    std::vector<int> rates;                  // candidates, the data fits all of them
    double clean = 0;                        // share of the gaps that is sound
    std::vector<Bytes> runs;                 // parts of the caller's gaps
    std::vector<int64_t> counts;             // frames per gap
};
std::optional<AacTrack> find_aac(std::span<const Bytes> gaps);

struct Gaps {                                // the same for gaps that are not in memory
    std::vector<uint64_t> sizes;
    std::function<void(size_t gap, uint64_t from, std::span<uint8_t> to)> read;      // always stays inside the gap
};
struct SoundRun { size_t gap; uint64_t begin, end; int64_t frames, samples; };      // samples per channel
struct Places {
    std::string codec;                       // FFmpeg's name of the decoder
    int channels = 0;
    std::vector<int> rates;
    double clean = 0;
    std::vector<SoundRun> runs;
    std::vector<double> counts;              // sound per gap in units of 1024 samples; empty for PCM
    int bits = 16;                           // per sample, only for Apple Lossless
    bool channels_open = false;              // only for PCM: mono and stereo both look possible
};
std::optional<Places> find_aac(const Gaps &gaps);

Sound aac(std::span<const Bytes> runs, int rate, int channels);
std::vector<Bytes> aac_frames(std::span<const Bytes> runs, int rate, int channels);      // the runs cut into single frames, as the writer needs them
std::vector<int16_t> pcm16(const Sound &s);  // interleaved

// ---- Apple Lossless and the sound of old phones ----

struct AlacKind { int channels, bits; };
std::optional<AlacKind> alac_kind(const Gaps &gaps);      // a quick look at some gaps
std::optional<Places> find_alac(const Gaps &gaps);
bool alac_at(Bytes b, size_t p);             // whether a frame starts at p or up to 3 bytes before
std::vector<uint8_t> alac_config(int rate, int channels, int bits);

std::optional<Places> find_phone(const Gaps &gaps);      // "amrnb", "amrwb" or "qcelp"
size_t phone_frame(const std::string &codec, uint8_t first);      // size of the frame that starts with this byte, 0 if none does

class Decoder {                              // any kind of sound, fed with whole frames; also PCM
public:
    Decoder(const std::string &codec, int rate, int channels, Bytes config = {});
    ~Decoder();
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;
    std::vector<int32_t> feed(Bytes b, int bits = 16);      // interleaved whole numbers of that many bits; nothing if it cannot be read
private:
    AVCodecContext *c;
    const size_t channels;
};

// ---- Writer ----

struct Rate {
    int num = 25, den = 1;
    static Rate of(double fps);              // nearest fraction with a denominator up to 1001
};

struct VideoSource {                         // without pictures only the sound is written
    Bytes headers;                           // Annex-B parameter sets; their reorder depth should be reorder_delay(order)
    std::span<const int64_t> order;          // presentation index of every picture, in file order
    Rate fps;
    // Fills in picture i; called once for each, in order. The bytes must stay valid until the next call. False: no more pictures.
    std::function<bool(size_t i, Picture &out)> picture;
    std::string codec = "h264";              // or "hevc"
    // For other codecs, whose pictures are copied as they are. headers is then what the decoder needs to know, or empty.
    bool whole = false;                      // each picture is a single piece
    std::span<const uint8_t> keys{};         // which pictures are keyframes
    std::span<const double> times{};         // seconds from the first one shown on, if they are not evenly spaced
};

struct SoundSource {                         // set one of the two functions
    int rate = 48000, channels = 2;
    std::string codec = "aac";               // for frame(): the decoder's name
    std::vector<uint8_t> config;             // for frame(): what the decoder needs to know; made here for AAC
    std::function<int(Bytes &out)> frame;    // next frame, copied as it is, valid until the next call; returns its samples per channel, 0 at the end
    std::function<size_t(std::span<int32_t> out)> pcm;      // fills in interleaved samples, encoded as FLAC; returns how many, less than asked for only at the end
    int bits = 16;                           // of the samples from pcm(): 16 or 24
    int64_t skip = 0;                        // samples per channel that come before the first picture and are left out; below 0 for frame(): it starts that much later
};

struct Written {
    std::string error;                       // empty: all went well. Otherwise the file may still hold a usable part
    size_t pictures = 0;
    std::vector<int64_t> samples;            // per channel, of every sound
};

int64_t reorder_delay(std::span<const int64_t> order);      // how many pictures the output lags behind the file order
// The ending of the path (UTF-8) decides the container: .mkv, .mp4 or .mov.
// Each sound becomes a track. Players start with the first and offer the others.
Written write(const std::string &path, const VideoSource &video, std::span<const SoundSource> sounds = {});

class Sink {                                 // where a file goes if not to a path
public:
    virtual ~Sink() = default;
    virtual bool write(uint64_t at, Bytes b) = 0;      // mostly at the end, but sizes in front are corrected later. False: failed
};
Written write(Sink &to, const char *format, const VideoSource &video, std::span<const SoundSource> sounds = {});      // format: "matroska", "mp4" or "mov"

// ---- Streams that bring their own times ----

struct Stream {
    std::string codec;                       // FFmpeg's name
    std::vector<uint8_t> config;
    int width = 0, height = 0, format = -1;  // of pictures; format as from Image
    int rate = 0, channels = 0, samples = 0; // of sound; samples per channel in a packet
};
struct Packed { size_t stream = 0; Bytes data; int64_t ms = 0; bool key = false; };
struct Copied : Written { double fps = 0; size_t refused = 0; };      // fps: on average; refused: damaged packets that no container takes
bool fits(const char *format, const std::string &codec);      // whether that container has a place for it
// Packets from next(), which returns false at the end, in the order of their times. Their bytes must stay valid until the next call.
Copied copy(Sink &to, const char *format, std::span<const Stream> streams, const std::function<bool(Packed &)> &next);

struct Reading {                             // input for FFmpeg's own readers
    uint64_t size = 0;
    std::function<size_t(uint64_t at, std::span<uint8_t> to)> read;      // fewer bytes only at the end
};
// demuxer: FFmpeg's name for the format, such as "mpegts". Empty if it finds nothing it could copy.
std::vector<Stream> streams_in(const Reading &from, const char *demuxer);
Copied remux(const Reading &from, const char *demuxer, Sink &to, const char *format, bool pictures, bool sound, const std::function<void(uint64_t at)> &progress = {});
}
