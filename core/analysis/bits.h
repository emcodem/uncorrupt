// Bit level reading and writing of headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace uncorrupt {

// MSB-first reader. Reading past the end yields zeros and sets over.
class Bits {
public:
    Bits(const uint8_t *data, size_t bits, size_t pos = 0) : pos(pos), d_(data), n_(bits) {}
    explicit Bits(std::span<const uint8_t> b) : Bits(b.data(), b.size() * 8) {}
    uint32_t u(unsigned k)                      // k <= 32
    {
        pos += k;
        if (pos > n_) { over = true; return 0; }
        if (!k) return 0;
        uint64_t v = 0;
        for (size_t i = (pos - k) >> 3; i <= (pos - 1) >> 3; ++i) v = v << 8 | d_[i];
        return uint32_t(v >> (7 - ((pos - 1) & 7)) & ((uint64_t(1) << k) - 1));
    }
    uint32_t ue()
    {
        unsigned z = 0;
        while (!u(1)) if (++z, over || z > 31) { over = true; return 0; }
        return (uint32_t(1) << z) - 1 + u(z);
    }
    int64_t se() { const int64_t k = ue(); return k & 1 ? (k + 1) / 2 : -(k / 2); }
    size_t pos;
    bool over = false;
private:
    const uint8_t *d_;
    size_t n_;
};

class BitWriter {
public:
    void u(unsigned n, uint64_t v) { while (n--) { if (!(used_ & 7)) b_.push_back(0); b_.back() |= uint8_t((v >> n & 1) << (7 - (used_ & 7))); ++used_; } }
    void ue(uint64_t v);
    void se(int64_t v) { ue(v > 0 ? uint64_t(2 * v - 1) : uint64_t(-2 * v)); }
    void copy(std::span<const uint8_t> b, size_t from, size_t to);      // these bits of b
    std::vector<uint8_t> rbsp() const;          // with stop bit and emulation prevention
    const std::vector<uint8_t> &bytes() const { return b_; }      // as they are, the last one filled up with zeros
    size_t size() const { return used_; }       // in bits
private:
    std::vector<uint8_t> b_;
    size_t used_ = 0;
};
std::vector<uint8_t> escape(std::span<const uint8_t> b);      // adds emulation prevention

}
