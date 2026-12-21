// Unpacks gzip data, for .vgz files, and zip archives, for updates.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cw {

// Throws std::runtime_error if the data is damaged or grows past `most` bytes.
std::vector<uint8_t> gunzip(const std::vector<uint8_t>& data, size_t most = size_t(64) << 20);

struct ZipEntry {
    std::string name;
    std::vector<uint8_t> data;
};
// Every file in a zip archive, its checksum compared. Throws std::runtime_error
// if it is damaged, or its files come to more than `most` bytes together.
std::vector<ZipEntry> unzip(const std::vector<uint8_t>& data, size_t most = size_t(256) << 20);

}  // namespace cw
