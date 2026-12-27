// Settings of cameras that use tables of their own, which no amount of trying would find. Only used where the file bears the
// camera's marks. Wrong tables decode without a single error, the pictures just drift away until the next keyframe. So a clean
// decode proves nothing here: tables are chosen by how well every keyframe continues the pictures before it.
#pragma once
#include "work.h"

namespace uncorrupt {

struct Tables {
    int number = 0;                             // place in the list of those known, from 1; 0: none fits
    std::string model;
    bool full_range = false;                    // that recording used the full range, a hint for pictures that fit both
    Config cfg;                                 // with the tables
    std::vector<std::string> doubts;
    std::vector<Report::TableFit> ranking;
};
// For a Sony recording that has been read as cfg. want: the user's choice, 0 for none.
Tables sony_tables(Work &w, const Index &ix, const Config &cfg, std::optional<int> want);

}
