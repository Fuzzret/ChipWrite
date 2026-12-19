// A list of song files with shuffle and repeat.
#pragma once
#include <random>
#include <string>
#include <vector>

namespace cw {

enum class Repeat { Off, All, One };

class Playlist {
public:
    // Adds a song, every song in an .m3u list, or every song under a folder
    // (sorted). Returns how many.
    int add(const std::string& utf8Path);
    void remove(int index);
    void clear();
    void move(int from, int to);  // the song ends up at place `to`

    int size() const { return int(files_.size()); }
    bool empty() const { return files_.empty(); }
    const std::vector<std::string>& files() const { return files_; }
    int current() const { return current_; }  // -1 before anything is chosen
    void select(int index);

    // The index to play next, or -1 to stop. `finished`: the song ended by
    // itself, so Repeat::One applies and Repeat::Off stops after the last.
    int next(bool finished);
    int previous();
    // True if next() has a place to go on from, even when the playing song was removed.
    bool started() const { return current_ >= 0 || gap_ >= 0; }

    bool shuffle = false;
    Repeat repeat = Repeat::Off;

private:
    std::vector<std::string> files_;
    std::vector<int> played_;  // history, for previous() and shuffle
    int current_ = -1;
    int gap_ = -1;  // where the current song was, after it is removed
    std::mt19937 random_{std::random_device{}()};
};

bool isMidiFile(const std::string& utf8Path);
bool isSongFile(const std::string& utf8Path);  // MIDI or a module
bool isPlaylistFile(const std::string& utf8Path);  // M3U or M3U8
std::vector<std::string> readM3u(const std::string& utf8Path);  // throws if unreadable
bool writeM3u(const std::vector<std::string>& files, const std::string& utf8Path);

}  // namespace cw
