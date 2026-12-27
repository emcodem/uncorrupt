// Parameter sets as they are found: in what is left of the broken file, or in a working file of the same kind.
#pragma once
#include "h264.h"
#include "hevc.h"
#include <map>
#include <span>

namespace uncorrupt {

using Nal = std::vector<uint8_t>;               // a unit without start code or length

// From an avcC or hvcC record, behind which other things may follow, or from a stream with start codes.
std::vector<Nal> parameter_sets(std::span<const uint8_t> b, bool hevc);

// Settings by PPS id. Their headers() are the given units, unchanged. Empty if they cannot be read or used.
std::map<uint32_t, Config> avc_configs(std::span<const Nal> units);
std::map<uint32_t, hevc::Config> hevc_configs(std::span<const Nal> units);

// The same units with one setting altered, to see whether the pictures agree with the one that was stored. Nothing if that is
// not possible. scaling: the standard's own matrices instead of none, or none instead of any. smoothing: of large blocks, HEVC
// only.
enum class Alter { luma_qp, chroma_qp, scaling, smoothing };
std::optional<std::vector<Nal>> alter(std::span<const Nal> units, bool hevc, Alter what, int by = 0);

// Some cameras tell only the container that less is to be shown, e.g. 854 of 864 columns: writes that into an H.264 SPS.
Nal shown(const Nal &sps, int width, int height);

}
