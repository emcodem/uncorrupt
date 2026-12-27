// The input seen through a window that is moved along, for going through all of it or jumping from place to place.
#pragma once
#include "source.h"
#include <algorithm>
#include <cstring>
#include <span>
#include <stdexcept>

namespace uncorrupt {

class Window {
public:
    explicit Window(Source &src) : size(src.size()), src_(src) {}
    // What there is from p on, at least `least` bytes unless the input ends before. Valid until the next call.
    std::span<const uint8_t> from(uint64_t p, size_t least)
    {
        if (p >= size) return {};
        least = size_t(std::min<uint64_t>(least, size - p));
        if (p < at_ || p + least > at_ + b_.size()) {
            b_.resize(size_t(std::min<uint64_t>(std::max(least, src_.chunk()), size - p)));
            at_ = p;
            if (src_.read(p, b_.data(), b_.size()) != b_.size()) throw std::runtime_error("the input file became shorter");
        }
        return std::span<const uint8_t>(b_).subspan(size_t(p - at_));
    }
    // The first place from p on that starts with this byte and for which match(b) holds, or `size`.
    // b points at `look` bytes; the last places of the input, which have fewer, are not tried.
    template <class F> uint64_t find(uint64_t p, uint8_t first, size_t look, F match)
    {
        while (p + look <= size) {
            const auto b = from(p, look);
            const size_t n = b.size() - look + 1;
            const auto *k = static_cast<const uint8_t *>(std::memchr(b.data(), first, n));
            if (!k) { p += n; continue; }
            p += uint64_t(k - b.data());
            if (match(k)) return p;
            ++p;
        }
        return size;
    }
    const uint64_t size;
private:
    Source &src_;
    uint64_t at_ = 0;
    std::vector<uint8_t> b_;
};

inline uint32_t big32(const uint8_t *b) { return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3]; }
inline uint32_t little32(const uint8_t *b) { return uint32_t(b[3]) << 24 | uint32_t(b[2]) << 16 | uint32_t(b[1]) << 8 | b[0]; }

}
