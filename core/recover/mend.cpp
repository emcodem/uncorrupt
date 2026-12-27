#include "mend.h"
#include "work.h"
#include <algorithm>
#include <array>

namespace uncorrupt {
namespace {

constexpr size_t BLOCK = 1 << 16;

// Without the carriage returns in front of line feeds.
class Unix : public Source {
public:
    Unix(Source &src, std::vector<uint64_t> starts) : src(src), starts(std::move(starts)) {}
    uint64_t size() const override { return starts.back(); }
    size_t chunk() const override { return src.chunk(); }
    size_t read(uint64_t at, uint8_t *to, size_t n) override
    {
        size_t done = 0;
        while (done < n && at < size()) {
            const size_t i = size_t(std::upper_bound(starts.begin(), starts.end(), at) - starts.begin()) - 1;
            if (i != have) load(i);
            const size_t from = size_t(at - starts[i]), k = std::min(n - done, now.size() - from);
            std::copy_n(now.begin() + ptrdiff_t(from), k, to + done);
            done += k; at += k;
        }
        return done;
    }
private:
    Source &src;
    const std::vector<uint64_t> starts;         // of every block of the input in the output, then the end
    std::vector<uint8_t> now;
    size_t have = ~size_t(0);
    void load(size_t i)
    {
        std::vector<uint8_t> b(BLOCK + 1);
        const size_t n = src.read(i * uint64_t(BLOCK), b.data(), b.size());
        size_t kept = 0;
        for (size_t k = 0; k < std::min(n, BLOCK); ++k) if (b[k] != '\r' || k + 1 >= n || b[k + 1] != '\n') b[kept++] = b[k];
        if (kept != starts[i + 1] - starts[i]) throw std::runtime_error("the input file changed");
        b.resize(kept); now = std::move(b); have = i;
    }
};

class Zeros : public Source {                   // instead of spaces
public:
    explicit Zeros(Source &src) : src(src) {}
    uint64_t size() const override { return src.size(); }
    size_t chunk() const override { return src.chunk(); }
    size_t read(uint64_t at, uint8_t *to, size_t n) override
    {
        n = src.read(at, to, n);
        std::replace(to, to + n, uint8_t(' '), uint8_t(0));
        return n;
    }
private:
    Source &src;
};

class Front : public Source {                   // only the first bytes
public:
    Front(Source &src, uint64_t end) : src(src), end(end) {}
    uint64_t size() const override { return end; }
    size_t chunk() const override { return src.chunk(); }
    size_t read(uint64_t at, uint8_t *to, size_t n) override { return at < end ? src.read(at, to, size_t(std::min<uint64_t>(n, end - at))) : 0; }
private:
    Source &src;
    const uint64_t end;
};

std::string megabytes(uint64_t n) { return text(n < 10'000'000 ? "%.2f" : "%.0f", double(n) / 1e6); }

}

std::unique_ptr<Source> filled(Source &input, Source &scan, std::string &said, std::string &advice)
{
    const uint64_t size = scan.size();
    std::vector<uint8_t> b(std::max<size_t>(scan.chunk(), BLOCK));
    uint64_t end = size;                        // of the data
    while (end) {
        const uint64_t from = (end - 1) / b.size() * b.size();
        size_t n = scan.read(from, b.data(), size_t(end - from));
        while (n && !b[n - 1]) --n;
        end = from + n;
        if (n) break;
    }
    if (!end) {
        if (size) said = "the whole file is empty (only zeros)", advice = "The file has its size but no content, only zeros: there is nothing in it to recover. If the original still exists, copy it again.";
        return {};
    }
    end = std::min(size, (end + 4095) / 4096 * 4096);      // copies stop at whole blocks, and data may end with zeros of its own
    if (size - end < BLOCK) return {};
    said = text("the last %s of %s MB are empty (only zeros): left out", megabytes(size - end).c_str(), megabytes(size).c_str());
    advice = text("Only the first %s of %s MB have content, the rest is empty, as after a copy that broke off. If the original still exists, copy it again.", megabytes(end).c_str(), megabytes(size).c_str());
    return std::make_unique<Front>(input, end);
}

std::unique_ptr<Source> mend(Source &input, Source &scan, std::string &said)
{
    if (scan.size() < 1 << 14) return {};
    std::array<uint64_t, 256> n{};
    std::vector<uint64_t> starts = {0};
    std::vector<uint8_t> b(BLOCK);
    bool lone = false;                          // a line feed on its own
    uint8_t before = 0;
    uint64_t pairs = 0;
    for (uint64_t at = 0; at < scan.size() && !(lone && n[0]); at += BLOCK) {
        const size_t k = scan.read(at, b.data(), BLOCK);
        for (size_t i = 0; i < k; before = b[i++]) {
            ++n[b[i]];
            if (b[i] != '\n') continue;
            if (before != '\r') lone = true;
            else if (++pairs, i == 0) --starts.back();      // the pair lies across the border
        }
        starts.push_back(at + k - pairs);
    }
    if (!lone && pairs > 40) {
        said = "a carriage return had been put before every line feed (transfer in text mode): removed";
        return std::make_unique<Unix>(input, std::move(starts));
    }
    if (n[0] || scan.size() < 1 << 16) return {};
    std::array<uint64_t, 255> c;
    std::copy(n.begin() + 1, n.end(), c.begin());
    std::sort(c.begin(), c.end());
    if (n[' '] != c.back() || double(n[' ']) <= 1.4 * double(c[127])) return {};
    said = text("every zero byte had been turned into a space: turned back, but about %llu real spaces cannot be told apart and leave errors", static_cast<unsigned long long>(c[127]));
    return std::make_unique<Zeros>(input);
}

}
