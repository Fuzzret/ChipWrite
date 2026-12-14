// MIDI text has no declared encoding; Japanese files usually use Shift-JIS.
#pragma once
#include <string>

namespace cw {

// Returns valid UTF-8: input kept if it already is, else read as Shift-JIS,
// else with each non-ASCII byte replaced by '?'.
std::string toUtf8(const std::string& bytes);

}  // namespace cw
