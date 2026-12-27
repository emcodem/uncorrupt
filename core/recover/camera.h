// What cameras store besides pictures and sound, and decoder settings that are still somewhere in the file.
#pragma once
#include "work.h"
#include <array>

namespace uncorrupt {

struct Label { uint64_t begin, end; uint32_t ticks; uint16_t kind; bool sure; };      // of a GoPro sample. sure: the next label follows directly
struct Block { uint64_t begin, end; std::array<uint8_t, 20> head; };      // of Sony's camera data

struct Marks {                                  // found in one pass
    std::vector<Label> labels;                  // whatever could be one
    std::vector<Block> blocks;                  // end still open
    std::vector<uint64_t> avcc, hvcc;           // where parameter sets for a container start, wherever they are
    std::string camera;                         // the name GoPro telemetry gives
    bool xavc = false;                          // Sony's brand at the beginning
};
Marks marks(Work &w);

// GoPro cameras (seen from HERO5 to HERO12, Fusion, Max, Karma) put 16 bytes in front of every sample: "GP", what it is, its
// size, its duration. So a file without index still tells exactly what lies where.
class GoPro {
public:
    GoPro() = default;
    GoPro(Source &src, const std::vector<Label> &labels);
    explicit operator bool() const { return ok; }
    // Units of the labelled pictures; whatever no label accounts for (the first picture has none) is searched as usual.
    std::vector<Unit> units(Source &src, const Codec &codec) const;
    std::optional<double> fps(int rate = 48000) const;      // from the pictures and sound samples laid down side by side
    std::vector<Label> sound, video;            // the sure ones
    std::vector<std::pair<uint64_t, uint64_t>> telemetry;
    double share = 0;                           // of the file that is labelled
private:
    std::vector<Label> all;
    bool ok = false;
};

// Sony stores a block of camera data with every picture, in rows. It would hide the sound between the pictures.
struct Sony {
    Sony() = default;
    Sony(const Marks &m, uint64_t size);
    std::vector<Block> blocks;
    int tick = 0;                               // pictures per second as the camera counts them, 24 also meaning 23.976. 0: not known
    bool marked = false;                        // this is a file of that make
    std::pair<double, std::string> rate() const;      // pictures per second from the count alone, and what is doubtful about it
};

}
