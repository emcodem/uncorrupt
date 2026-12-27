#include "browser_file.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

extern "C" {       // files.js. Offsets as double: exact up to 2^53
double browser_file_size(int id);
int browser_file_read(int id, double at, uint8_t *to, int n);
}

namespace uncorrupt {
namespace { constexpr size_t BLOCK = 2 << 20, BLOCKS = 8, MOST = size_t(64) << 20; }

BrowserFile::BrowserFile(int id, size_t chunk) : id_(id), chunk_(std::max<size_t>(chunk, 1)), blocks_(BLOCKS)
{
    const double n = browser_file_size(id);
    if (n < 0) throw std::runtime_error("cannot open the input file");
    size_ = uint64_t(n);
}

size_t BrowserFile::direct(uint64_t at, uint8_t *to, size_t n)
{
    size_t done = 0;
    while (done < n) {
        const int got = browser_file_read(id_, double(at + done), to + done, int(std::min(n - done, MOST)));
        if (got <= 0) throw std::runtime_error("cannot read the input file");      // the caller never asks beyond the end
        done += size_t(got);
    }
    return done;
}

size_t BrowserFile::read(uint64_t at, uint8_t *to, size_t n)
{
    if (at >= size_) return 0;
    n = size_t(std::min<uint64_t>(n, size_ - at));
    if (n >= BLOCK) return direct(at, to, n);
    for (size_t done = 0; done < n;) {
        const uint64_t start = (at + done) / BLOCK * BLOCK;
        auto b = std::find_if(blocks_.begin(), blocks_.end(), [&](const Block &x) { return x.have && x.at == start; });
        if (b == blocks_.end()) {
            b = std::min_element(blocks_.begin(), blocks_.end(), [](const Block &x, const Block &y) { return x.used < y.used; });
            b->have = 0;                        // stays empty if reading throws
            b->bytes.resize(BLOCK);
            const size_t got = direct(start, b->bytes.data(), size_t(std::min<uint64_t>(BLOCK, size_ - start)));
            b->at = start; b->have = got;
        }
        b->used = ++clock_;
        const size_t from = size_t(at + done - start), k = std::min(n - done, b->have - from);
        std::memcpy(to + done, b->bytes.data() + from, k);
        done += k;
    }
    return n;
}

}
