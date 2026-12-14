#include "playlist.hpp"

#include "tune.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string fromPath(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

}  // namespace

bool isMidiFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == "mid" || e == "midi" || e == "smf" || e == "rmi";
}

bool isSongFile(const std::string& path) { return isMidiFile(path) || isModuleFile(path); }

int Playlist::add(const std::string& path) {
    std::error_code error;
    if (!std::filesystem::is_directory(toPath(path), error)) {
        if (!isSongFile(path)) return 0;
        files_.push_back(path);
        return 1;
    }
    std::vector<std::string> found;
    std::filesystem::recursive_directory_iterator it(toPath(path),
                                                     std::filesystem::directory_options::skip_permission_denied, error);
    for (; !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored)) continue;
        const std::string file = fromPath(it->path());
        if (isSongFile(file)) found.push_back(file);
    }
    std::sort(found.begin(), found.end());
    files_.insert(files_.end(), found.begin(), found.end());
    return int(found.size());
}

void Playlist::remove(int index) {
    if (index < 0 || index >= size()) return;
    files_.erase(files_.begin() + index);
    played_.clear();
    if (index < current_) --current_;
    else if (index == current_) current_ = -1;
}

void Playlist::clear() {
    files_.clear();
    played_.clear();
    current_ = -1;
}

void Playlist::select(int index) {
    if (index < 0 || index >= size()) return;
    if (current_ >= 0 && current_ != index) played_.push_back(current_);
    current_ = index;
}

int Playlist::next(bool finished) {
    if (empty()) return -1;
    if (finished && repeat == Repeat::One && current_ >= 0) return current_;
    int chosen = current_ + 1;
    if (shuffle && size() > 1) {
        // Anything not heard yet; once all have been, start over if repeating.
        std::vector<int> left;
        for (int i = 0; i < size(); ++i)
            if (i != current_ && std::find(played_.begin(), played_.end(), i) == played_.end()) left.push_back(i);
        if (left.empty()) {
            if (finished && repeat == Repeat::Off) return -1;
            played_.clear();
            for (int i = 0; i < size(); ++i)
                if (i != current_) left.push_back(i);
        }
        chosen = left[std::uniform_int_distribution<size_t>(0, left.size() - 1)(random_)];
    } else if (chosen >= size()) {
        if (finished && repeat == Repeat::Off) return -1;
        chosen = 0;
    }
    select(chosen);
    return current_;
}

int Playlist::previous() {
    if (empty()) return -1;
    if (!played_.empty()) {
        current_ = played_.back();
        played_.pop_back();
    } else {
        current_ = current_ > 0 ? current_ - 1 : size() - 1;
    }
    return current_;
}

}  // namespace cw
