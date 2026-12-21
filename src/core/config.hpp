// Settings kept between runs, as a small key=value text file.
#pragma once
#include <array>
#include <string>
#include <vector>

#include "synth.hpp"

namespace cw {

struct Config {
    Settings synth;
    float volume = 1.0f;
    bool loop = false;
    int frameRate = 60;      // redraws per second
    int sampleRate = 48000;  // takes effect at the next start
    int bufferFrames = 0;    // audio buffer, 0 lets the system choose; next start
    bool waveforms = true;   // waveform column
    std::string soundFont;   // path of the last .sf2 loaded
    int theme = 0;           // built-in index, or kThemeCount for the custom colours
    std::string skin;        // by name; empty for the plain look with the theme above
    std::array<uint32_t, 6> colors{0x121318, 0x23252F, 0x3D78C8, 0xEDEFF5, 0x5ADCAA, 0xE6C85A};
    int windowWidth = 0, windowHeight = 0;  // 0: the default for the display
    bool maximized = false;
    std::vector<std::string> recent;  // newest first, at most 10
    std::vector<std::string> playlist;
    bool shuffle = false;
    int repeat = 0;  // Repeat: off, all, one
    std::array<int, kChannels> channelEngine = [] {
        std::array<int, kChannels> a{};
        a.fill(-1);
        return a;
    }();
    std::string midiDevice;
    int liveProgram = 80;
    std::string pack;  // name of the instrument pack in use
    int visual = 0, videoSize = 0;
    std::string videoTitle, videoBackground;
    double between = -1;  // seconds of crossfade; 0 gapless, below 0 a normal stop
    int language = 0;  // 0 the system's, 1 English, 2 Japanese
    bool mediaKeys = true;                 // play/pause and skip keys work in the background
    std::vector<std::string> songPresets;  // "preset name|song path"
    int ripSeconds = 150;                   // console rips do not say how long a song is
    bool allTracks = true;                  // play every song in a rip, not just the first
    std::vector<std::string> trackLengths;  // "seconds|track|path", lengths set by hand
    bool metronome = false;
    int recordBpm = 120, recordSnap = 0;  // snap: off, then 1, 1/2, 1/4 and 1/8 of a beat
    int videoFps = 30;
    bool videoLyrics = true;
    bool checkUpdates = true;  // ask GitHub for a newer release at startup
    std::string skipVersion;   // the release the user does not want to be told about
};

// A missing or damaged file, or a value out of range, leaves the default.
Config loadConfig(const std::string& utf8Path);
std::string configText(const Config& config);
bool saveConfig(const Config& config, const std::string& utf8Path);

}  // namespace cw
