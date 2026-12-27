#include "source.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace uncorrupt {

FileSource::FileSource(const std::filesystem::path &path, size_t chunk) : chunk_(std::max<size_t>(chunk, 1))
{
    file_.rdbuf()->pubsetbuf(nullptr, 0);      // buffered here already
    file_.open(path, std::ios::binary);
    if (file_) file_.seekg(0, std::ios::end);
    const std::streamoff n = file_ ? std::streamoff(file_.tellg()) : -1;
    if (n < 0) throw std::runtime_error("cannot open the input file");
    size_ = uint64_t(n);
    block_.resize(std::min<size_t>(chunk_, 64 << 10));
}

size_t FileSource::direct(uint64_t at, uint8_t *to, size_t n)
{
    file_.clear();
    file_.seekg(std::streamoff(at));
    file_.read(reinterpret_cast<char *>(to), std::streamsize(n));
    if (file_.bad() || (file_.fail() && !file_.eof())) throw std::runtime_error("cannot read the input file");
    return size_t(file_.gcount());
}

size_t FileSource::read(uint64_t at, uint8_t *to, size_t n)
{
    if (at >= size_) return 0;
    n = size_t(std::min<uint64_t>(n, size_ - at));
    if (n >= block_.size()) return direct(at, to, n);
    size_t done = 0;
    while (done < n) {
        if (at < at_ || at >= at_ + have_) {
            have_ = 0;                          // stays empty if reading throws
            const uint64_t start = at - at % block_.size();      // aligned, so that going backwards is cheap too
            const size_t got = direct(start, block_.data(), size_t(std::min<uint64_t>(block_.size(), size_ - start)));
            at_ = start; have_ = got;
            if (at >= at_ + have_) break;
        }
        const size_t k = size_t(std::min<uint64_t>(n - done, at_ + have_ - at));
        std::memcpy(to + done, block_.data() + size_t(at - at_), k);
        done += k; at += k;
    }
    return done;
}

}
