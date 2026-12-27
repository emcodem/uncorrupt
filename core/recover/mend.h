// Damage done on the way here: a copy that broke off, or programs that took the file for text.
#pragma once
#include "../analysis/source.h"
#include <memory>
#include <string>

namespace uncorrupt {

// The input up to where a copy broke off (Windows gives the new file its full size first, the rest of it stays zeros), or
// nothing if it is whole. Zeros at the end would count as sound, and as a part of the file that nothing explains.
// said, advice: how much is missing, for the report and for people, also if there is nothing but zeros. Only reads back from the end to the last byte that is not zero.
std::unique_ptr<Source> filled(Source &input, Source &scan, std::string &said, std::string &advice);

// The input as it was before, or nothing if it is not damaged like that. scan is the same input, only used to look at it.
// said: what was wrong. Other files give themselves away within the first pages, so for them this costs nothing.
std::unique_ptr<Source> mend(Source &input, Source &scan, std::string &said);

}
