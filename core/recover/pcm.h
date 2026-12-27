// Raw sound between the pictures: what kind it is, and which rates its amount allows.
#pragma once
#include "sound.h"
#include "../media/media.h"
#include <string>

namespace uncorrupt {

// "pcm_s16le" and the like; nothing for other kinds of sound.
std::optional<Pcm> pcm_format(const std::string &codec);

// Sample format and channels, by vote over pieces spread through the file. channels: what the user knows, 0 to try mono and stereo.
std::optional<media::Places> find_pcm(const media::Gaps &gaps, int channels = 0);

struct Layout { double score; int rate; double fps; int channels; double error; };

// Recorders store each stretch of sound next to its pictures, so sound bytes per picture over the first pictures are
// rate x channels x sample size / picture rate. Damage further on does not matter. bytes: in front of each picture.
// Best first, only those that fit. channels: which counts to try; unlikely: what speaks against all but the first.
std::vector<Layout> layouts(const std::vector<uint64_t> &bytes, int width, const std::vector<int> &channels, const std::vector<int> &rates, const std::vector<double> &fps, double unlikely);

// 30 or 29.97: a thousandth only shows over the whole length.
double exact_fps(const std::vector<uint64_t> &bytes, int sample, int rate, double fps);      // sample: bytes for all channels

}
