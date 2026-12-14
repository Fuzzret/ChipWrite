#include "library.hpp"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>

#include "midi.hpp"
#include "playlist.hpp"

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string fromPath(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

bool before(const LibraryTrack& a, const std::string& path) { return a.path < path; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

}  // namespace

LibraryTrack* Library::find(const std::string& path) {
    const auto it = std::lower_bound(tracks.begin(), tracks.end(), path, before);
    return it != tracks.end() && it->path == path ? &*it : nullptr;
}

void Library::played(const std::string& path) {
    if (LibraryTrack* track = find(path)) ++track->plays;
}

void Library::update(const std::vector<FoundSong>& found) {
    std::map<std::string, LibraryTrack> merged;
    for (const auto& t : tracks)
        if (t.favourite || t.plays) {
            merged[t.path] = t;
            merged[t.path].present = false;
        }
    for (const auto& f : found) {
        LibraryTrack& t = merged[f.path];
        t.path = f.path;
        t.seconds = f.seconds;
        t.present = true;
    }
    tracks.clear();
    for (auto& [path, track] : merged) tracks.push_back(std::move(track));
}

// One line per folder ("folder|path") and per song
// ("song|seconds|plays|favourite|present|path"); the path comes last as it may
// hold any character but a line break.
bool Library::load(const std::string& utf8Path) {
    std::ifstream in(toPath(utf8Path), std::ios::binary);
    if (!in) return false;
    folders.clear();
    tracks.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("folder|", 0) == 0) folders.push_back(line.substr(7));
        if (line.rfind("song|", 0) != 0) continue;
        int values[4] = {};
        const char* at = line.data() + 5;
        const char* const end = line.data() + line.size();
        bool ok = true;
        for (int& v : values) {
            const auto r = std::from_chars(at, end, v);
            ok = ok && r.ec == std::errc() && r.ptr < end && *r.ptr == '|';
            if (!ok) break;
            at = r.ptr + 1;
        }
        if (!ok || at >= end) continue;
        LibraryTrack t;
        t.seconds = float(std::max(values[0], 0));
        t.plays = std::max(values[1], 0);
        t.favourite = values[2] != 0;
        t.present = values[3] != 0;
        t.path.assign(at, end);
        tracks.push_back(std::move(t));
    }
    std::sort(tracks.begin(), tracks.end(),
              [](const LibraryTrack& a, const LibraryTrack& b) { return a.path < b.path; });
    return true;
}

bool Library::save(const std::string& utf8Path) const {
    std::ofstream out(toPath(utf8Path), std::ios::binary | std::ios::trunc);
    for (const auto& f : folders)
        if (f.find_first_of("\r\n") == std::string::npos) out << "folder|" << f << '\n';
    for (const auto& t : tracks)
        if (t.path.find_first_of("\r\n") == std::string::npos)
            out << "song|" << std::to_string(int(t.seconds + 0.5f)) << '|' << std::to_string(t.plays) << '|'
                << int(t.favourite) << '|' << int(t.present) << '|' << t.path << '\n';
    out.flush();
    return bool(out);
}

std::vector<FoundSong> scanFolders(const std::vector<std::string>& folders, const Library& known,
                                   const std::function<bool()>& keepGoing) {
    std::map<std::string, float> lengths;
    for (const auto& t : known.tracks) lengths[t.path] = t.seconds;
    std::map<std::string, float> found;
    for (const auto& folder : folders) {
        std::error_code error;
        std::filesystem::recursive_directory_iterator it(
            toPath(folder), std::filesystem::directory_options::skip_permission_denied, error), end;
        for (; !error && it != end; it.increment(error)) {
            if (keepGoing && !keepGoing()) return {};
            std::error_code ignored;
            if (!it->is_regular_file(ignored)) continue;
            std::string path;
            try {
                path = fromPath(it->path());
            } catch (const std::exception&) {
                continue;  // a name that is not valid text
            }
            if (!isMidiFile(path)) continue;
            const auto had = lengths.find(path);
            float seconds = had != lengths.end() ? had->second : 0;
            if (had == lengths.end() && it->file_size(ignored) < 4u << 20) {
                try {
                    seconds = float(parseMidi(readFile(path)).duration);
                } catch (const std::exception&) {
                    continue;  // not a MIDI file after all
                }
            }
            found[path] = seconds;
        }
    }
    std::vector<FoundSong> out;
    for (const auto& [path, seconds] : found) out.push_back({path, seconds});
    return out;
}

bool matches(const std::string& path, const std::string& words) {
    std::string text = path;
    std::transform(text.begin(), text.end(), text.begin(), lower);
    for (size_t at = 0; at < words.size();) {
        const size_t space = std::min(words.find(' ', at), words.size());
        std::string word = words.substr(at, space - at);
        std::transform(word.begin(), word.end(), word.begin(), lower);
        if (!word.empty() && text.find(word) == std::string::npos) return false;
        at = space + 1;
    }
    return true;
}

}  // namespace cw
