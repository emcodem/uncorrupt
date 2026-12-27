// Speed of the H.264 judge: judge_bench STREAM.h264 WIDTH HEIGHT [PICTURES]. STREAM: Annex-B with its parameter sets, one
// slice or more per picture. Also built natively, for comparison.
#include "media.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
using namespace uncorrupt::media;

int main(int n, char **a)
{
    if (n < 4) return 2;
    std::ifstream f(a[1], std::ios::binary);
    const std::vector<uint8_t> d(std::istreambuf_iterator<char>(f), {});
    const size_t most = n > 4 ? size_t(atoi(a[4])) : size_t(-1);
    std::vector<uint8_t> headers;
    std::vector<Picture> pics;
    std::vector<size_t> at;
    for (size_t i = 0; i + 3 < d.size(); ++i) if (!d[i] && !d[i + 1] && d[i + 2] == 1) { at.push_back(i + 3); i += 2; }
    size_t bytes = 0;
    for (size_t i = 0; i < at.size(); ++i) {
        size_t end = i + 1 < at.size() ? at[i + 1] - 3 : d.size();
        while (end > at[i] && !d[end - 1]) --end;
        const Bytes u(d.data() + at[i], end - at[i]);
        const int type = u[0] & 31;
        if ((type == 7 || type == 8) && pics.empty()) { headers.insert(headers.end(), {0, 0, 0, 1}); headers.insert(headers.end(), u.begin(), u.end()); }
        if (type != 1 && type != 5) continue;
        if (u[1] & 0x80) { if (pics.size() == most) break; pics.emplace_back(); }
        if (!pics.empty()) { pics.back().push_back(u); bytes += u.size(); }
    }
    double best = 1e9;
    Verdict v;
    for (int k = 0; k < 5; ++k) {
        const auto t = std::chrono::steady_clock::now();
        v = judge(headers, atoi(a[2]) / 16, atoi(a[3]) / 16, pics);
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
    }
    printf("%zu pictures, %.0f kB each, %d frames, %lld errors, %lld concealed: %.1f ms per picture, best of 5\n", pics.size(), double(bytes) / 1e3 / double(pics.size()), v.frames, (long long)v.errors, (long long)v.concealed, best / double(pics.size()));
}
