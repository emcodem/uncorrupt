// Recovers video with its sound from files whose container is broken or missing.
// One interface for the command line, the web page and a window program. Nothing here throws, prints or exits.
//
//   FileSource in(path);
//   Recovery r(in, options, callbacks, folder("out"));
//   Report rep = r.run();                          // everything
//   rep = r.again(hints);                          // after an answer that came late: only what depends on it
//
// Callbacks are optional and only ever called on the thread that called run() or again().
// With one worker (Options::threads = 1) no thread is started at all.
#pragma once
#include "../analysis/source.h"
#include "../media/media.h"
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace uncorrupt {

// What the user knows. Everything is optional. Where the data contradicts a hint, the report says so and the hint is dropped.
struct Hints {
    bool video_only = false, sound_only = false;
    std::string codec;                          // h264, hevc, prores, mjpeg, mpeg4, h263, vp8, vp9 or av1: looked for first, or even if there is little sign of it
    int width = 0, height = 0, channels = 0, rate = 0;
    int tracks = 0;                             // number of sound tracks
    double fps = 0;
    std::string container;                      // mp4, mov or mkv for the new file; empty: like the input's name says, or else mkv
    std::map<std::string, int> set;             // decoder settings by the names in the report, used without asking the data
};

struct Rgba { int width = 0, height = 0; std::vector<uint8_t> data; };      // 4 bytes per pixel, no padding

enum class Sure { yes, likely, unsure };
const char *name(Sure s);

struct Choice {
    double value = 0;
    std::string label, detail;
    std::optional<Rgba> preview;
    std::vector<uint8_t> wav;                   // to listen to, if not empty
};
struct Question {
    enum Kind { choice, number } kind = choice;
    std::string topic;                          // tracks, channels, rate, fps, colour or contrast
    std::string setting;                        // for colour and contrast the name to use in Hints::set
    std::string text, why;
    std::vector<Choice> options;
    double suggested = 0;
};

struct Callbacks {
    std::function<void(const char *stage, uint64_t done, uint64_t total)> progress;      // scan headers size picture sound write; total 0: unknown
    std::function<void(const char *key, const std::string &value, Sure sure, const std::string &text)> found;
    std::function<void(const std::string &key, const std::string &label, const Rgba &picture)> preview;
    std::function<std::optional<double>(const Question &)> ask;      // nothing: don't know. Without this callback no previews are made
    std::function<void(const std::string &)> note;      // details of the search for whoever wants to follow it, so far only HEVC
    std::function<bool()> cancelled;            // polled between decoder runs and while reading
};

// Where files go. The name in the answer is the one shown in the report; without a sink the output counts as failed.
struct Output { std::string name; std::unique_ptr<media::Sink> to; };
using Open = std::function<Output(const std::string &name)>;
// Files in a folder, made if missing. Refuses to replace those to keep: the input and the reference.
Open folder(const std::filesystem::path &dir, const std::vector<std::filesystem::path> &keep = {});

struct Options {
    Hints hints;
    bool wav = false;                           // also write the sound as audio.wav
    bool ignore_headers = false;                // do not use decoder settings that are still in the file
    Source *reference = nullptr;                // a working file made the same way; used if its settings fit. Must outlive the run
    unsigned threads = 0;                       // 0: UNCORRUPT_THREADS, or else half the cores. Never changes results
    std::string file;                           // the input's name for the report and the kind of the new file, UTF-8
};

struct Report {
    std::string status;                         // "recovered", "identified only", "nothing found", "cancelled" or "failed"
    std::string error;                          // why, if failed
    std::string looks;                          // if identified only: a sentence about what it is
    std::string missing;                        // "sound" or "pictures": that part is there, but could not be solved
    std::string file;
    uint64_t bytes = 0;
    std::vector<std::string> uncertain, outputs;
    struct Evidence { int64_t header_bits = 0, reach = 0; std::vector<int> nref0_clean; int keyframes = 0, test_frames = 0, bad_frames = 0; int64_t errors = 0;
                      std::string inter, keys, exact; };      // HEVC: slices that end on their last bit, such as "24/24"
    struct Video {
        std::string codec = "h264";             // FFmpeg's name
        int bit_depth = 8;
        size_t damaged = 0;                     // pictures of which a part does not read correctly, only known for HEVC
        int width = 0, height = 0;
        size_t pictures = 0;
        double fps = 0;
        Evidence evidence;
        std::vector<std::pair<std::string, std::vector<int64_t>>> config;      // in the prototype's order; a list only for more_pps
        size_t alternatives = 0;
        std::string stored;                     // settings that were not worked out: from the "file" or the "reference" file
        std::string tables;                     // the camera whose scaling tables are used
    };
    struct Audio { std::string codec; int channels = 0, rate = 0; int64_t samples = 0; double clean = 0; };
    struct TableFit { std::string tables; double jump, step; };      // step: of a keyframe against the usual one
    std::string camera, labels;                 // name of the camera; "gopro" if labels in front of every sample were used
    std::vector<TableFit> tables;               // scaling tables compared, best first
    struct RateFit { int rate; double fps, score; };
    struct Alternatives { double used = 0; std::vector<double> values; };
    std::optional<Video> video;
    std::optional<Audio> audio;
    std::vector<Audio> more_audio;              // the other sound tracks
    std::vector<RateFit> rate_candidates;
    std::map<std::string, Alternatives> choices;      // questions the data left open, by setting
    double seconds = 0;
    bool ok() const { return status == "recovered"; }
};
std::string json(const Report &r);              // the prototype's report.json, plain ASCII

class Recovery {
public:
    Recovery(Source &src, Options options, Callbacks callbacks, Open open);      // src must outlive this
    ~Recovery();
    Recovery(const Recovery &) = delete;
    Recovery &operator=(const Recovery &) = delete;
    Report run();
    Report again(const Hints &hints);           // new hints for a finished run: settings, rates, channels, crop. Does not search the size again
private:
    struct State;
    std::unique_ptr<State> state;
};

}
