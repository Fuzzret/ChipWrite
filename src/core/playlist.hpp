// A list of song files with shuffle and repeat.
#pragma once
#include <random>
#include <string>
#include <vector>

namespace cw {

enum class Repeat { Off, All, One };

class Playlist {
public:
    // Adds a MIDI file, or every MIDI file under a folder (sorted). Returns how many.
    int add(const std::string& utf8Path);
    void remove(int index);
    void clear();

    int size() const { return int(files_.size()); }
    bool empty() const { return files_.empty(); }
    const std::vector<std::string>& files() const { return files_; }
    int current() const { return current_; }  // -1 before anything is chosen
    void select(int index);

    // The index to play next, or -1 to stop. `finished`: the song ended by
    // itself, so Repeat::One applies and Repeat::Off stops after the last.
    int next(bool finished);
    int previous();

    bool shuffle = false;
    Repeat repeat = Repeat::Off;

private:
    std::vector<std::string> files_;
    std::vector<int> played_;  // history, for previous() and shuffle
    int current_ = -1;
    std::mt19937 random_{std::random_device{}()};
};

bool isMidiFile(const std::string& utf8Path);
bool isSongFile(const std::string& utf8Path);  // MIDI or a module

}  // namespace cw
