// Several sound tracks in one file. Only the lost index told them apart; without it their pieces lie one after another and pass
// for a single track that is too long.
#pragma once
#include "work.h"

namespace uncorrupt {

struct Tracks {
    // One entry per track, in the order in which they lie in the file. Codec and rates as in what was found; runs in file order,
    // each inside one gap, and counts made anew for each track. channels may differ from track to track.
    std::vector<media::Places> all;
    bool sure = true;                           // false: the number is a guess, others are the other numbers that are possible
    std::vector<int> others;
};

// Divides the sound that was found as if it were one track. pictures: how many come before each gap, as long as gaps.sizes, or empty.
// told: the number of tracks the user knows, 0 if unknown. When in doubt it stays one track: then all has the one entry `found`,
// unchanged to the last byte, which is also what every recording with one track must give.
Tracks divide(Work &w, const media::Gaps &gaps, const media::Places &found, std::span<const size_t> pictures, int told);

}
