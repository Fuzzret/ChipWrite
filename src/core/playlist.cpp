#include "playlist.hpp"

#include "files.hpp"
#include "midi.hpp"
#include "text.hpp"
#include "tune.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

}  // namespace

bool isMidiFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == "mid" || e == "midi" || e == "smf" || e == "rmi";
}

bool isSongFile(const std::string& path) { return isMidiFile(path) || isModuleFile(path); }

bool isPlaylistFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == "m3u" || e == "m3u8";
}

std::vector<std::string> readM3u(const std::string& utf8Path) {
    const std::vector<uint8_t> data = readFile(utf8Path);
    std::string text(data.begin(), data.end());
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    const auto folder = toPath(utf8Path).parent_path();
    std::vector<std::string> out;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line[0] == '#') continue;
        line = toUtf8(line);
#ifndef _WIN32
        std::replace(line.begin(), line.end(), '\\', '/');
#endif
        const std::string file = utf8Name((folder / toPath(line)).lexically_normal());  // absolute paths win
        if (!file.empty() && isSongFile(file)) out.push_back(file);
    }
    return out;
}

bool writeM3u(const std::vector<std::string>& files, const std::string& utf8Path) {
    std::string text = "#EXTM3U\n";
    for (const auto& f : files)
        if (f.find_first_of("\r\n") == std::string::npos) text += f + "\n";
    return replaceFile(utf8Path, text);
}

int Playlist::add(const std::string& path) {
    std::error_code error;
    if (isPlaylistFile(path)) {
        std::vector<std::string> found;
        try {
            found = readM3u(path);
        } catch (const std::exception&) {
            return 0;
        }
        files_.insert(files_.end(), found.begin(), found.end());
        return int(found.size());
    }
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
        const std::string file = utf8Name(it->path());
        if (isSongFile(file)) found.push_back(file);
    }
    std::sort(found.begin(), found.end());
    files_.insert(files_.end(), found.begin(), found.end());
    return int(found.size());
}

void Playlist::remove(int index) {
    if (index < 0 || index >= size()) return;
    files_.erase(files_.begin() + index);
    std::erase(played_, index);
    for (int& p : played_)
        if (p > index) --p;
    if (index < gap_) --gap_;
    if (index < current_) {
        --current_;
    } else if (index == current_) {
        current_ = -1;
        gap_ = index;  // where the next song now is
    }
}

void Playlist::move(int from, int to) {
    if (from < 0 || from >= size() || to < 0 || to >= size() || from == to) return;
    const std::string file = std::move(files_[from]);
    files_.erase(files_.begin() + from);
    files_.insert(files_.begin() + to, file);
    auto follow = [&](int& i) {
        if (i == from) i = to;
        else if (from < i && i <= to) --i;
        else if (to <= i && i < from) ++i;
    };
    follow(current_);
    for (int& p : played_) follow(p);
}

void Playlist::clear() {
    files_.clear();
    played_.clear();
    current_ = gap_ = -1;
}

void Playlist::select(int index) {
    if (index < 0 || index >= size()) return;
    if (current_ >= 0 && current_ != index) played_.push_back(current_);
    current_ = index;
    gap_ = -1;
}

int Playlist::next(bool finished) {
    if (empty()) return -1;
    if (finished && repeat == Repeat::One && current_ >= 0) return current_;
    int chosen = current_ < 0 && gap_ >= 0 ? gap_ : current_ + 1;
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
        const int here = current_ < 0 && gap_ >= 0 ? gap_ : current_;
        current_ = here > 0 ? here - 1 : size() - 1;
    }
    gap_ = -1;
    return current_;
}

}  // namespace cw
