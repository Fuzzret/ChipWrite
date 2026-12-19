// Unpacks gzip data, for .vgz files.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cw {

// Throws std::runtime_error if the data is damaged or grows past `most` bytes.
std::vector<uint8_t> gunzip(const std::vector<uint8_t>& data, size_t most = size_t(64) << 20);

}  // namespace cw
