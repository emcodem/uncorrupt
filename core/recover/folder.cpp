// The usual place for the output: files in a folder.
#include "recover.h"
#include <fstream>

namespace uncorrupt {
namespace {

class FileSink : public media::Sink {
public:
    explicit FileSink(const std::filesystem::path &p) : f(p, std::ios::binary | std::ios::trunc) {}
    bool good() const { return f.is_open() && f.good(); }
    bool write(uint64_t to, media::Bytes b) override
    {
        if (to != at) f.seekp(std::streamoff(to));
        f.write(reinterpret_cast<const char *>(b.data()), std::streamsize(b.size()));
        at = to + b.size();
        return bool(f.flush());                 // the disk may be full: what is left in the buffer at the end fails unnoticed
    }
private:
    std::ofstream f;
    uint64_t at = 0;
};

std::string utf8(const std::filesystem::path &p) { const auto s = p.u8string(); return {s.begin(), s.end()}; }

}

Open folder(const std::filesystem::path &dir, const std::vector<std::filesystem::path> &keep)
{
    return [=](const std::string &name) {
        std::error_code e;
        std::filesystem::create_directories(dir, e);
        const std::filesystem::path p = dir / std::filesystem::path(std::u8string(name.begin(), name.end()));
        Output out{utf8(p), nullptr};
        for (const std::filesystem::path &x : keep) if (std::filesystem::equivalent(p, x, e)) { out.name += ", which is a file you gave me"; return out; }
        auto sink = std::make_unique<FileSink>(p);
        if (sink->good()) out.to = std::move(sink);
        return out;
    };
}

}
