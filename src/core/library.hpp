// The music library: songs found in chosen folders, favourites and play counts.
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace cw {

struct LibraryTrack {
    std::string path;
    float seconds = 0;
    int plays = 0;
    bool favourite = false;
    bool present = false;  // found in one of the folders at the last scan
};

struct FoundSong {
    std::string path;
    float seconds = 0;
};

class Library {
public:
    std::vector<std::string> folders;
    std::vector<LibraryTrack> tracks;  // sorted by path

    LibraryTrack* find(const std::string& path);
    void played(const std::string& path);  // counts a song the library knows
    // Takes the result of a scan. Songs that have gone are forgotten, unless
    // they carry a favourite or a play count, which wait for them to return.
    void update(const std::vector<FoundSong>& found);

    bool load(const std::string& utf8Path);
    bool save(const std::string& utf8Path) const;
};

// Every MIDI file under the folders, sorted by path. Lengths already in `known`
// are reused, so only new files are read. `keepGoing` can stop it early.
std::vector<FoundSong> scanFolders(const std::vector<std::string>& folders, const Library& known,
                                   const std::function<bool()>& keepGoing = {});

// Every word of `words` appears in the path, ignoring the case of A to Z.
bool matches(const std::string& path, const std::string& words);

}  // namespace cw
