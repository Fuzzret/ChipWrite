// Finds a newer release on GitHub, downloads it, and puts it in the place of
// the program that is running. On Linux and macOS the system's curl downloads.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cw {

struct Release {
    std::string version;  // "0.4.0"
    std::string page;     // where to download it
    std::string notes;    // what is new, as plain text
    // The zip for this kind of build. Empty if the release has none, or came
    // without a checksum: then only the page can be offered.
    std::string file;
    uint64_t size = 0;
    std::string sha256;  // 64 hex digits
};

// True if `candidate` is a later dotted version than `current`. A leading "v" is ignored.
bool isNewer(const std::string& candidate, const std::string& current);

// Reads the answer of GitHub's "latest release" request. False if it is not one
// of this project's releases. `build` is the end of the zip's name, such as "windows-x64".
bool parseRelease(const std::string& json, Release& out, const std::string& build = "windows-x64");

std::string sha256(const std::vector<uint8_t>& data);  // in hex

// Blocks for a few seconds at most. Throws std::runtime_error if it cannot ask.
Release latestRelease();

// Called with how much is done, 0 to 1. False stops the download.
using UpdateProgress = std::function<bool(double)>;

// The release's zip, checked against its size and checksum. Throws std::runtime_error,
// also when stopped.
std::vector<uint8_t> downloadRelease(const Release& release, const UpdateProgress& progress);

// Replaces the program's files in `folder` by those in the zip; other files stay.
// Running programs may be replaced: their old files are set aside, to be
// removed later by cleanUpUpdate(). `program` is what the zip's chipwrite (or
// chipwrite.exe) is called there.
// If anything fails, everything is put back and std::runtime_error thrown.
void installRelease(const std::vector<uint8_t>& zip, const std::string& folder,
                    const std::string& program = "chipwrite.exe");
void cleanUpUpdate(const std::string& folder);

}  // namespace cw
