// Asks GitHub whether a newer release exists (Windows only).
#pragma once
#include <string>

namespace cw {

struct Release {
    std::string version;  // "0.4.0"
    std::string page;     // where to download it
};

// True if `candidate` is a later dotted version than `current`. A leading "v" is ignored.
bool isNewer(const std::string& candidate, const std::string& current);

// Reads the answer of GitHub's "latest release" request. False if it is not one
// of this project's releases.
bool parseRelease(const std::string& json, Release& out);

// Blocks for a few seconds at most. Throws std::runtime_error if it cannot ask.
Release latestRelease();

}  // namespace cw
