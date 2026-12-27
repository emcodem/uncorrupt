// Input chosen by the user in the browser, read in pieces inside a worker. See files.js.
#pragma once
#include "analysis/source.h"

namespace uncorrupt {

class BrowserFile : public Source {
public:
    // id: from Module.browserFiles.add(file). Throws std::runtime_error if there is none.
    explicit BrowserFile(int id, size_t chunk = size_t(4) << 20);
    uint64_t size() const override { return size_; }
    size_t read(uint64_t at, uint8_t *to, size_t n) override;
    size_t chunk() const override { return chunk_; }
private:
    struct Block { uint64_t at = 0; size_t have = 0; uint64_t used = 0; std::vector<uint8_t> bytes; };
    size_t direct(uint64_t at, uint8_t *to, size_t n);
    int id_;
    uint64_t size_ = 0, clock_ = 0;
    size_t chunk_;
    std::vector<Block> blocks_;      // for small reads: every call into the browser is slow, however little it reads
};

}
