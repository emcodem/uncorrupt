// HEVC pictures among the bytes of a file: finds the settings, checks every slice with them, and settles by eye what no
// slice can tell. Used by recover.cpp, which does everything that is the same for all kinds of video.
#pragma once
#include "../analysis/hevc.h"
#include "visual.h"
#include "given.h"

namespace uncorrupt {

struct Film {                                   // what the writer needs
    std::string codec;
    std::vector<int64_t> order;
    std::vector<uint8_t> headers;
    std::function<bool(size_t, media::Picture &)> picture;
    // for what is neither H.264 nor HEVC, see media::VideoSource
    bool whole = false, mov = false;            // mov: goes into a MOV instead of an MKV
    std::vector<uint8_t> keys;
    std::vector<double> times;
};

struct Talk {                                   // lent by recover.cpp
    std::function<void(const char *key, const std::string &value, Sure sure, const std::string &text)> tell;
    // Shows what each value looks like and returns the one to use.
    using Show = std::function<std::vector<std::optional<Rgba>>(const std::vector<int> &values)>;
    std::function<int(const char *topic, const char *name, std::vector<int> values, int now, const Show &show)> ask;
    // Says how sure the settings are, given those the pictures did not decide.
    std::function<void(const std::vector<std::string> &open)> judged;
    // The same for given ones, which leave nothing to choose: size and settings the user knows are only compared.
    std::function<void(const Accepted &a, int width, int height)> stored;
    // Applies width and height as the user knows them. True if the size is still a guess.
    std::function<bool(int width, int height, int unit_x, int unit_y, int &right, int &bottom)> crop;
};

class HevcVideo {
public:
    explicit HevcVideo(Work &w) : w(w) {}
    // False if there is no such video; why then may say more. prefixed: units with a length in front, there may be more of them.
    // given: settings to try before searching for them.
    bool search(std::vector<Unit> units, bool prefixed, const std::vector<Given> &given, const Talk &talk, std::string &why);
    void report(Report &rep, const Hints &h, const Talk &talk);      // settles hints and questions, fills in rep.video
    Film film();                                // after report()
    std::vector<uint64_t> starts() const;       // where all pictures begin, also those left out
    std::optional<uint64_t> begin() const { return pics.empty() ? std::nullopt : std::optional(slices[pics[0].first].unit.pos); }      // the first picture that can be shown
    double usual_fps() const { return look.apple() ? 30 : 25; }
    double stored_fps = 0;                      // from given settings, 0: not in there
    std::optional<Accepted> accepted;           // the given settings in use; cfg is not filled in

    std::vector<Unit> units;
    size_t every = 0, first = 0;                // pictures found, and how many of them are left out in front
private:
    struct Slice {
        Unit unit;
        uint8_t kind, layer, pps;
        bool starts;
        hevc::Reading as;                       // with the final settings
    };
    struct Shot { size_t first, count; std::optional<hevc::Lists> lists; };      // slices of a picture, and the reference list to write into them
    struct Reel {                               // pictures in memory; pics points into store, so no copies
        Reel() = default;
        Reel(Reel &&) = default;
        Reel &operator=(Reel &&) = default;
        std::vector<std::vector<uint8_t>> store;
        std::vector<media::Picture> pics;
    };
    using Way = std::pair<std::vector<int>, std::vector<int>>;      // distances to earlier and to later pictures

    void index();
    std::vector<uint8_t> bytes(const Unit &u);
    std::vector<hevc::Slices> plain(std::span<const Shot> shots);
    std::vector<Shot> shots() const;
    void add(Reel &r, const Shot &s, const std::optional<hevc::Lists> &lists);
    Reel load(std::span<const Shot> shots);
    bool accept(const Given &g, bool prefixed);
    void more(bool prefixed);
    bool gather();
    void read_all();
    void explicit_lists();
    void settle();
    unsigned crowd() const;
    int kind(const Shot &s) const { return slices[s.first].kind; }
    int poc(const Shot &s) const { const auto &o = slices[s.first].as.head; return o ? o->poc : -1; }
    std::vector<std::span<const Shot>> runs() const;

    Work &w;
    std::vector<Slice> slices;
    std::vector<Shot> pics;                     // from the first keyframe on
    std::vector<uint64_t> begins;
    size_t hurt = 0, close = 0;                 // damaged pictures; reference lists that were a close call
    hevc::Config look, used;                    // as the pictures say; with hints and answers
    std::map<uint32_t, hevc::Config> by_pps;    // given settings; empty: look is all there is
    Report::Evidence ev;
    std::vector<Settled> info;                  // empty: nothing could be compared
    std::vector<std::string> notes;
};

}
