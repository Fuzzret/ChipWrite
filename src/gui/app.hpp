// State shared between the window's event loop (main.cpp) and its drawing (ui.cpp).
#pragma once
#include <SDL3/SDL.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"
#include "midiin.hpp"
#include "player.hpp"
#include "playlist.hpp"

constexpr int kScope = 1024;
constexpr int kBaseWidth = 900, kBaseHeight = 640;  // window size the layout is designed for

// What a file dialog was opened for.
enum class Pick { Open, AddFiles, AddFolder, SoundFont, Export, Video, ConvertFolder, Count };

struct App;
struct Ticket {
    App* app;
    Pick pick;
};

struct App {
    explicit App(const cw::Config& c);

    cw::Config config;
    cw::Player player;
    cw::Synth live;  // played by a MIDI keyboard, mixed over the song
    cw::Playlist playlist;
    cw::MidiInput midi;
    std::mutex lock;  // guards player, live and scope
    float scope[kScope] = {};
    int scopePos = 0;

    std::mutex liveLock;  // messages from the MIDI thread
    std::vector<uint32_t> liveEvents;
    bool liveHeld[128] = {};

    std::vector<cw::Note> notes;  // of the loaded song
    int port = 0;
    bool showHelp = false, showSettings = false;
    float helpScale = 0, settingsScale = 0;  // scale each dialog was last sized for
    float rollSeconds = 8;
    int convertFormat = 0, videoSize = 0;
    int startTab = -1;  // for screenshots
    bool restyle = true;
    SDL_Window* window = nullptr;

    // Actions that take the lock themselves, run after drawing.
    std::vector<std::function<void()>> deferred;

    std::mutex dialogLock;  // file dialogs may answer on another thread
    std::vector<std::pair<Pick, std::vector<std::string>>> picked;
    Ticket tickets[int(Pick::Count)];

    std::thread worker;  // one export at a time
    std::atomic<bool> working{false}, cancel{false};
    std::atomic<float> progress{0};
    std::mutex statusLock;
    std::string status = "Drop MIDI files or folders on the window, or press Open.";

    void say(const std::string& text);
    cw::Theme theme() const;
};

extern float uiScale;
inline float px(float value) { return value * uiScale; }  // a design-size length on screen

// main.cpp
std::string baseName(const std::string& path);
void openFiles(App& app, const std::vector<std::string>& paths);  // adds to the playlist, plays the first
void addFiles(App& app, const std::vector<std::string>& paths);   // adds only
void playIndex(App& app, int index);
void skip(App& app, int direction);
void showDialog(App& app, Pick pick);
void convertPlaylist(App& app, const std::string& folder);
void startVideo(App& app, const std::string& path);
void setMidiDevice(App& app, const std::string& name);
void setLiveProgram(App& app, int program);

// ui.cpp
void drawFrame(App& app);
void applyScale(App& app);
