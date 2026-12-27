// Picture rate and sample rate, worked out together from how the sound lies between the pictures.
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace uncorrupt {

extern const std::vector<double> FPS;           // common picture rates, most usual first

struct Point { double pictures, frames; };      // sound frames stored up to a picture
struct Fit { double score; int rate; double fps; double error; };      // error: how badly it fits, without the preference for usual values

// Best first.
std::vector<Fit> staircase(const std::vector<Point> &points, const std::vector<int> &rates, const std::vector<double> &fps);
std::vector<Fit> durations(double samples, double pictures, const std::vector<int> &rates, const std::vector<double> &fps);
std::optional<Fit> by_pieces(const std::vector<Point> &points, const std::vector<int> &rates, const std::vector<double> &fps);
std::optional<Fit> roughly(const std::vector<Point> &points, const std::vector<int> &rates);

struct Pick {
    enum How { none, near, pieces, exact } how = none;
    int rate = 0;
    double fps = 25;
    std::vector<Fit> fits;                      // of the exact method, best first
};
// Sample rate and picture rate together. counted: there are enough pictures to follow how the sound was laid between them.
Pick pick(const std::vector<Point> &points, double samples, size_t pictures, bool counted, const std::vector<int> &rates, const std::vector<double> &fps);

struct Pcm { int width; bool little, real; };      // bytes per sample
std::optional<double> rough(std::span<const uint8_t> d, Pcm f, size_t channels);      // under about .5 for sound, nothing if it cannot be told

// Whether a few bytes read as smooth raw sound, which coded pictures never do.
bool sounds(std::span<const uint8_t> b);

}
