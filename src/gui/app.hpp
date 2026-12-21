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
#include "lang.hpp"
#include "library.hpp"
#include "midiin.hpp"
#include "metronome.hpp"
#include "midiwrite.hpp"
#include "player.hpp"
#include "playlist.hpp"
#include "presets.hpp"
#include "skin.hpp"
#include "update.hpp"

constexpr int kScope = 1024;
constexpr int kBaseWidth = 900, kBaseHeight = 640;  // window size the layout is designed for

// What a file dialog was opened for.
enum class Pick { Open, AddFiles, AddFolder, SoundFont, Export, Video, ConvertFolder, StemFolder, SaveSong, SaveTake, SaveList, ExportXm, ExportVgm, ExportNsf, ImportPack, ExportPack, Background, LibraryFolder, Count };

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
    int convertFormat = 0;
    int startTab = -1, startSettingsTab = -1;  // for screenshots
    bool restyle = true;

    std::string dataDir;  // settings and presets live here; ends in a separator
    std::string songPath;

    // Note editing in the piano roll.
    bool editing = false, dirty = false;
    int editChannel = 0, snap = 2;  // snap: off, beat, half, quarter of a beat
    int rollLow = 36, rollSpan = 60;
    int dragNote = -1, dragMode = 0;  // 0 move, 1 resize
    bool dragNew = false;             // the dragged note was just added
    int strip = 0;                    // below the roll: velocity, then each cw::Curve
    std::vector<cw::CurvePoint> drawn;  // while drawing a curve
    bool erasing = false;
    std::string backedUp;  // the file whose first version has been kept
    float dragOffset = 0;
    struct Step {
        std::shared_ptr<const cw::Song> song;
        std::vector<cw::Note> notes;
    };
    std::vector<Step> undo, redo;
    std::vector<cw::Note> clipboard;  // times count from the first copied note
    bool boxing = false;              // dragging out a selection
    double boxTime = 0;
    int boxKey = 0;
    float tempoEntry = 0;
    std::function<void()> afterDiscard;  // set while asking about unsaved notes
    bool quit = false;

    // Recording from the MIDI keyboard; guarded by liveLock.
    std::atomic<bool> recording{false};  // the metronome reads it too
    Uint64 recordStart = 0;
    std::vector<cw::Event> take;

    cw::Metronome metronome;  // audio thread only
    double takeTime = 0;      // seconds of sound since recording began; audio thread only
    std::atomic<bool> takeStarts{false};

    // Loudness levelling, measured in the background.
    std::thread measurer;
    std::atomic<bool> measuring{false}, stopMeasuring{false};
    std::atomic<float> gain{1};
    float appliedGain = 1;  // audio thread only
    std::shared_ptr<const cw::Song> measured;
    int measuredSound = -1;

    bool mini = false;
    int fullWidth = 0, fullHeight = 0;
    bool fullMaximized = false;

    char presetText[64] = "";
    char packText[64] = "";
    int designProgram = 0, previewing = -1;

    cw::Crossfader fader;   // guarded by lock
    double pendingFade = -1;  // set while moving on to the next song by itself
    std::shared_ptr<const cw::Song> movedOn;

    cw::Library library;
    std::thread scanner;
    std::atomic<bool> scanning{false}, stopScan{false};
    bool rescan = false;
    std::vector<cw::FoundSong> found;  // guarded by statusLock, with scanDone
    bool scanDone = false;
    char searchText[96] = "";
    bool libraryChanged = false;  // plays counted since it was saved
    bool favouritesOnly = false;
    int librarySort = 0;

    // The visualizer, which is also the preview of the video.
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* picture = nullptr;
    int pictureWidth = 0, pictureHeight = 0;
    cw::Image background, fitted;  // as loaded; scaled to the picture
    uint32_t fittedColor = 0;
    cw::Image title;
    std::string titleKey;
    std::shared_ptr<const cw::Song> wordsOf;  // what `words` was made from
    std::vector<cw::LyricLine> words;
    cw::SungLine line, nextLine;
    std::string lineKey;
    std::vector<uint32_t> pixels;
    std::vector<float> bars;
    bool openVisuals = false, fullscreen = false;
    std::vector<cw::Skin> skins;  // built in and from the skins folder
    SDL_Texture* skinPicture = nullptr;
    std::string skinPictureKey;
    const cw::Skin* skin() const;  // the chosen one, or null
    bool hasStash = false;  // the sound from before a per-song preset
    cw::SoundPreset stash;
    bool onB = false, hasOther = false;  // comparing two sounds: which one plays
    cw::SoundPreset other;               // and the one that does not
    SDL_Window* window = nullptr;

    // Actions that take the lock themselves, run after drawing.
    std::vector<std::function<void()>> deferred;

    std::mutex dialogLock;  // file dialogs may answer on another thread
    std::vector<std::pair<Pick, std::vector<std::string>>> picked;
    Ticket tickets[int(Pick::Count)];

    std::thread worker;  // one export at a time
    std::atomic<bool> working{false}, cancel{false};
    std::atomic<float> progress{0};
    std::thread updater;
    std::atomic<bool> checking{false};
    cw::Release update;  // a newer release, once found; guarded by statusLock
    enum class Updating { None, Found, Working, Installed, Failed };
    std::atomic<Updating> updating{Updating::None};  // where the update window has got to
    std::atomic<bool> stopUpdate{false};
    std::atomic<float> updateProgress{0};
    std::string skipVersion;     // as it was when the check began
    std::string updateError;     // guarded by statusLock
    bool restart = false;        // start the new version when this one has closed
    std::thread preparer;        // makes the console sets' recordings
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
bool playIndex(App& app, int index);  // false if the song could not be opened
void skip(App& app, int direction);
void showDialog(App& app, Pick pick);
void saveNow(App& app);  // to the song's own MIDI file, else asks where
bool canSaveNow(const App& app);
void convertPlaylist(App& app, const std::string& folder);
void startVideo(App& app, const std::string& path);
void setMidiDevice(App& app, const std::string& name);
void setMini(App& app, bool mini);
void startRecording(App& app);
void selectTrack(App& app, int track);  // another song of the same module
double trackLength(const App& app, const std::string& path, int track);  // for rips that do not say
void setTrackLength(App& app, double seconds);  // of the track playing; lock held
void moveOn(App& app);  // gapless and crossfade
void stopRecording(App& app);
void commitNotes(App& app);  // after an edit: rebuild the playing song (lock held)
void undoNotes(App& app);    // lock held
void redoNotes(App& app);    // lock held
void pushUndo(App& app);     // before changing the song; lock held
void replaceSong(App& app, cw::Song song);  // an edit to more than notes; lock held
void startNewSong(App& app);
cw::SoundPreset currentSound(App& app);                       // lock held
void applySound(App& app, const cw::SoundPreset& sound);      // lock held
void switchSound(App& app);  // between sounds A and B; lock held
std::string presetFolder(const App& app);
void setLiveProgram(App& app, int program);
void checkForUpdates(App& app, bool announce);  // announce: also say when there is nothing new
void installUpdate(App& app);  // downloads app.update and replaces the program's files

// librarytab.cpp
void libraryTab(App& app);
void startScan(App& app);
void takeScan(App& app);

// visuals.cpp
void visualsTab(App& app);
void fullscreenView(App& app);
void setFullscreen(App& app, bool on);
void loadBackground(App& app, const std::string& path);
cw::VideoLook videoLook(App& app, int width, int height);
void videoSizeOf(int choice, int& width, int& height);

// designer.cpp
void waveTab(App& app);
void designerTab(App& app);
std::string packFile(const App& app, const std::string& name);
std::vector<std::string> listPacks(const App& app);

// editor.cpp
void rollTab(App& app);

// ui.cpp
void drawFrame(App& app);
void applyScale(App& app);
