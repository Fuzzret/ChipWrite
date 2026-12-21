// Colour themes, the note list behind the piano roll, and video frames.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "midi.hpp"

namespace cw {

// Colours are 0xRRGGBB.
struct Theme {
    const char* name;
    uint32_t background, panel, accent, text, meter, wave;
};
constexpr int kThemeCount = 8;  // built in; one more, "Custom", follows
const Theme& builtinTheme(int index);

uint32_t mix(uint32_t a, uint32_t b, float t);           // a at 0, b at 1
uint32_t channelColor(int channel, const Theme& theme);  // one hue per part
bool isLight(uint32_t color);

struct Note {
    float start, end;  // seconds
    uint8_t channel;   // 0..31
    uint8_t key, velocity;
    bool selected = false;  // in the editor; not saved
    NoteFx fx{};
};

// Sorted by start time.
std::vector<Note> songNotes(const Song& song);

enum class Visual { Notes, Scopes, Spectrum };
constexpr int kTraceShown = 900;  // samples across one oscilloscope

struct Image {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;  // 0xAARRGGBB, top row first
};

struct Trace {
    int channel = 0;
    std::vector<float> samples;  // about -1..1; empty while silent
};

// One line of the words, in UTF-8, with the time each syllable is sung.
struct LyricLine {
    std::string text;
    double start = 0, end = 0;                     // on screen
    std::vector<std::pair<double, size_t>> sung;   // time, and the byte it begins at
};
std::vector<LyricLine> lyricLines(const Song& song);
int lineAt(const std::vector<LyricLine>& lines, double time);  // the one on screen, or -1

// A line as a picture. The text left of `x` at each time has been sung.
struct SungLine {
    Image image;  // alpha is the shape of the text
    std::vector<std::pair<double, int>> edges;
    int reached(double time) const;
};
using TextDrawer = std::function<Image(const std::string& utf8)>;
SungLine layOut(const LyricLine& line, const TextDrawer& draw);

// Everything one picture is drawn from.
struct Scene {
    Visual style = Visual::Notes;
    const std::vector<Note>* notes = nullptr;
    double time = 0, duration = 0;
    std::vector<Trace> traces;          // Scopes: one per channel used by the song
    std::vector<float> sound;           // Spectrum: the latest mono samples
    int sampleRate = 48000;
    const Image* background = nullptr;  // from fitBackground, same size as the picture
    const Image* title = nullptr;       // alpha is the shape of the text
    const SungLine* lyric = nullptr;    // the line being sung
    const SungLine* nextLyric = nullptr;
};

// The channels that have notes, lowest first.
std::vector<int> usedChannels(const std::vector<Note>& notes);
// Scales a picture to cover the frame, dimmed so the drawing stays readable.
Image fitBackground(const Image& source, int width, int height, const Theme& theme);
// Draws into 0x00RRGGBB pixels, top row first. `bars` carries the spectrum's
// fall-off from one frame to the next.
void drawScene(std::vector<uint32_t>& pixels, int width, int height, const Scene& scene, const Theme& theme,
               std::vector<float>& bars);

}  // namespace cw
