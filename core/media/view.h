// A gap seen through a window, so that a large one is never in memory as a whole. Only for the inside of this library.
#pragma once
#include "media.h"
#include <algorithm>

namespace uncorrupt::media {
class View {
public:
    explicit View(Bytes all) : n(all.size()), have(all) {}
    View(const Gaps &g, size_t gap) : n(g.sizes[gap]), g(&g), gap(gap) {}
    // What there is from p on, at least `least` bytes unless the gap ends before. Valid until the next call.
    Bytes from(uint64_t p, size_t least) {
        least = size_t(std::min<uint64_t>(least, n - p));
        if (p < at || p + least > at + have.size()) {
            block.resize(size_t(std::min<uint64_t>(std::max<size_t>(least, 1 << 20), n - p)));
            g->read(gap, p, block);
            have = block; at = p;
        }
        return have.subspan(size_t(p - at));
    }
    const uint64_t n;
private:
    const Gaps *g = nullptr;
    size_t gap = 0;
    uint64_t at = 0;
    Bytes have;
    std::vector<uint8_t> block;
};
}
