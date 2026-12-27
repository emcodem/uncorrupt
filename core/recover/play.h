// Reads the sound back that was found, for the new file and for people to listen to.
#pragma once
#include "work.h"

namespace uncorrupt {

std::vector<uint8_t> read(Source &src, uint64_t from, uint64_t to);      // throws if there is less

struct Run { uint64_t begin, end; int64_t frames, samples; };      // sound in the input; of PCM only the place

int64_t samples_in(const media::Places &sound, std::span<const Run> runs, int channels);      // per channel

// Hands out the sound as single frames, reading and cutting some of it ahead.
class Frames {
public:
    Frames(Work &w, const media::Places &sound, std::span<const Run> runs, int channels);
    int next(media::Bytes &out);                // samples per channel in it, 0 at the end. Valid until the next call
    int64_t skip(int64_t samples);              // leaves out what comes first: PCM exactly, others in whole runs. Returns what is left to skip
    int64_t dropped() const { return lost; }
private:
    struct Piece { media::Bytes b; int samples; };
    bool more();
    void cut_aac();
    Work &w;
    const media::Places &sound;
    std::vector<Run> runs;
    const int channels, sample;                 // sample: bytes for all channels, 0 if not PCM
    std::vector<std::vector<uint8_t>> data;
    std::vector<Piece> frames;
    size_t at = 0, done = 0, first = 0;
    int64_t lost = 0;
};

// Decoded, interleaved and in blocks of any size.
class Player {
public:
    Player(Work &w, const media::Places &sound, std::span<const Run> runs, int channels, int bits = 16);
    bool next(std::vector<int32_t> &out);       // false: the end
    Frames frames;
private:
    media::Decoder dec;
    const int bits;
};

// The sound as the writer takes it: copied where that kind of file has a place for it, else as FLAC, which loses nothing.
// Only of 32-bit samples MP4 gets the upper 24 bits. MOV takes raw sound as it is.
enum class Into { mkv, mp4, mov };
class Feed {
public:
    Feed(Work &w, const media::Places &sound, std::span<const Run> runs, int rate, int channels, int64_t skip, Into into);
    Feed(const Feed &) = delete;
    Feed &operator=(const Feed &) = delete;
    media::SoundSource source;
    int64_t dropped() const { return player.frames.dropped(); }
private:
    Player player;
    std::vector<int32_t> have;
    size_t at = 0;
    std::vector<uint8_t> turned;
};

std::string spoken(const media::Places &sound);      // "The sound is ..."

}
