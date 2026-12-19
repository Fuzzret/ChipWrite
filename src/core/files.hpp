// File helpers shared by everything that saves.
#pragma once
#include <filesystem>
#include <string>

namespace cw {

// Writes a new file beside the old one and then swaps them, so a crash or a
// full disk never leaves half a file. False if it could not be written.
bool replaceFile(const std::string& utf8Path, const std::string& data);

// The path as UTF-8, or empty if its name is not valid text.
std::string utf8Name(const std::filesystem::path& path);

}  // namespace cw
