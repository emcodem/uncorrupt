// Read-only access to input that may be larger than memory.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace uncorrupt {

class Source {
public:
    virtual ~Source() = default;
    virtual uint64_t size() const = 0;
    // Copies up to n bytes from offset at. Returns fewer only at the end of the input; throws std::runtime_error if reading fails.
    virtual size_t read(uint64_t at, uint8_t *to, size_t n) = 0;
    // How much to ask for at a time when going through everything. Never influences results.
    virtual size_t chunk() const { return size_t(1) << 20; }
};

// Not for use by several threads at once: open the file once per thread.
class FileSource : public Source {
public:
    explicit FileSource(const std::filesystem::path &path, size_t chunk = size_t(1) << 20);
    uint64_t size() const override { return size_; }
    size_t read(uint64_t at, uint8_t *to, size_t n) override;
    size_t chunk() const override { return chunk_; }
private:
    size_t direct(uint64_t at, uint8_t *to, size_t n);
    std::ifstream file_;
    uint64_t size_ = 0, at_ = 0;
    size_t chunk_, have_ = 0;
    std::vector<uint8_t> block_;     // last block used by small reads, starts at at_
};

}
