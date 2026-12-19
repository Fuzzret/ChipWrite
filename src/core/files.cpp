#include "files.hpp"

#include <fstream>

namespace cw {

bool replaceFile(const std::string& utf8Path, const std::string& data) {
    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    std::filesystem::path fresh = path;
    fresh += ".new";
    std::error_code error;
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out.write(data.data(), std::streamsize(data.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(fresh, error);
            return false;
        }
    }
    std::filesystem::rename(fresh, path, error);
    if (!error) return true;
    std::error_code ignored;
    std::filesystem::remove(fresh, ignored);
    return false;
}

std::string utf8Name(const std::filesystem::path& path) {
    try {
        const std::u8string s = path.u8string();
        return std::string(s.begin(), s.end());
    } catch (const std::exception&) {
        return {};
    }
}

}  // namespace cw
