// ChipWrite desktop player: SDL3 for window and audio, Dear ImGui for widgets.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "app.hpp"
#include "skinview.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include "shell.hpp"

float uiScale = 1;

namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string fromPath(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

bool endsWith(const std::string& path, const char* extension) {
    const size_t n = std::strlen(extension);
    return path.size() > n && SDL_strcasecmp(path.c_str() + path.size() - n, extension) == 0;
}

void SDLCALL feedAudio(void* userdata, SDL_AudioStream* stream, int additional, int) {
    App& app = *static_cast<App*>(userdata);
    float buffer[512 * 2], extra[512 * 2];
    int frames = additional / int(sizeof(float) * 2);
    while (frames > 0) {
        const int n = std::min(frames, 512);
        {
            std::lock_guard<std::mutex> g(app.lock);
            app.player.render(buffer, n);
            if (app.player.playing()) app.fader.mix(buffer, n);
            {
                std::lock_guard<std::mutex> l(app.liveLock);
                for (uint32_t e : app.liveEvents)
                    app.live.message(0, uint8_t(e), uint8_t(e >> 8), uint8_t(e >> 16));
                app.liveEvents.clear();
            }
            if (app.live.activeVoices() || app.live.tailing()) {
                app.live.render(extra, n);
                for (int i = 0; i < n * 2; ++i) buffer[i] = std::clamp(buffer[i] + extra[i], -1.0f, 1.0f);
            }
            const float level = app.gain;
            for (int i = 0; i < n; ++i) {
                app.appliedGain += (level - app.appliedGain) * 0.0005f;  // no jumps
                for (int side = 0; side < 2; ++side)
                    buffer[2 * i + side] = std::clamp(buffer[2 * i + side] * app.appliedGain, -1.0f, 1.0f);
                app.scope[app.scopePos] = (buffer[2 * i] + buffer[2 * i + 1]) / 2;
                app.scopePos = (app.scopePos + 1) % kScope;
                buffer[2 * i] *= app.config.volume;
                buffer[2 * i + 1] *= app.config.volume;
            }
        }
        SDL_PutAudioStreamData(stream, buffer, n * int(sizeof(float) * 2));
        frames -= n;
    }
}

bool loadSong(App& app, const std::string& path) {
    try {
        auto song = std::make_shared<const cw::Song>(cw::loadSongFile(path));
        auto notes = cw::songNotes(*song);
        {
            std::lock_guard<std::mutex> g(app.lock);
            // A song with its own preset gets it; the next one gets the old sound back.
            std::string preset;
            for (const auto& entry : app.config.songPresets) {
                const auto bar = entry.find('|');
                if (bar != std::string::npos && entry.substr(bar + 1) == path) preset = entry.substr(0, bar);
            }
            cw::SoundPreset sound;
            if (!preset.empty() && cw::loadPreset(presetFolder(app), preset, sound)) {
                if (!app.hasStash) app.stash = currentSound(app);
                app.hasStash = true;
                applySound(app, sound);
            } else if (app.hasStash) {
                applySound(app, app.stash);
                app.hasStash = false;
            }
            if (app.pendingFade >= 0) app.fader.begin(app.player, app.pendingFade);
            else app.fader.stop();
            app.pendingFade = -1;
            app.player.load(song);
            app.player.play();
            app.library.played(path);
            app.notes = std::move(notes);
            app.songPath = path;
            app.undo.clear();
            app.dirty = false;
            app.dragNote = -1;
        }
        auto& recent = app.config.recent;
        recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
        recent.insert(recent.begin(), path);
        if (recent.size() > 10) recent.resize(10);
        app.say(tr("Loaded ") + baseName(path));
        return true;
    } catch (const std::exception& e) {
        app.say(tr("Could not open ") + baseName(path) + ": " + e.what());
        return false;
    }
}

void openSoundFont(App& app, const std::string& path, bool select) {
    try {
        auto font = cw::loadSoundFont(path);  // outside the lock, so audio keeps going
        std::lock_guard<std::mutex> g(app.lock);
        app.player.synth.setSoundFont(font);
        app.live.setSoundFont(font);
        app.config.soundFont = path;
        if (select) {
            cw::Settings s = app.player.synth.settings();
            s.engine = cw::Engine::Wavetable;
            s.instruments = cw::InstrumentSet::SoundFont;
            app.player.synth.setSettings(s);
        }
        app.say(tr("SoundFont: ") + baseName(path));
    } catch (const std::exception& e) {
        app.say(e.what());
    }
}

void SDLCALL onPicked(void* userdata, const char* const* files, int filter) {
    const Ticket& ticket = *static_cast<Ticket*>(userdata);
    if (!files || !files[0]) return;
    std::vector<std::string> paths;
    for (int i = 0; files[i]; ++i) paths.emplace_back(files[i]);
    if (ticket.pick == Pick::Export && !cw::formatForPath(paths[0])) {  // no known extension typed
        const auto& formats = cw::exportFormats();
        const bool chosen = filter >= 0 && filter < int(formats.size());
        paths[0] += std::string(".") + formats[chosen ? filter : 0].extension;
    }
    if (ticket.pick == Pick::Video && !endsWith(paths[0], ".mp4")) paths[0] += ".mp4";
    if ((ticket.pick == Pick::SaveSong || ticket.pick == Pick::SaveTake) && !endsWith(paths[0], ".mid"))
        paths[0] += ".mid";
    if (ticket.pick == Pick::ExportPack && !endsWith(paths[0], ".cwpack")) paths[0] += ".cwpack";
    std::lock_guard<std::mutex> g(ticket.app->dialogLock);
    ticket.app->picked.emplace_back(ticket.pick, std::move(paths));
}

// Runs `job` on the worker thread. It returns the message to show at the end.
void startJob(App& app, std::function<std::string()> job) {
    if (app.working) return;
    if (app.worker.joinable()) app.worker.join();
    app.working = true;
    app.cancel = false;
    app.progress = 0;
    app.worker = std::thread([&app, job = std::move(job)] {
        try {
            app.say(job());
        } catch (const std::exception& e) {
            app.say(std::string(tr("Export failed: ")) + e.what());
        }
        app.working = false;
    });
}

// The song and a copy of the synth's setup, for rendering off the audio thread.
std::pair<std::shared_ptr<const cw::Song>, std::shared_ptr<cw::Synth>> snapshot(App& app) {
    std::lock_guard<std::mutex> g(app.lock);
    auto synth = std::make_shared<cw::Synth>(app.player.synth);
    cw::Settings s = synth->settings();
    s.tempo = app.player.speed;
    synth->setSettings(s);
    return {app.player.sharedSong(), synth};
}

void startStems(App& app, const std::string& folder) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    const auto& formats = cw::exportFormats();
    const std::string extension = formats[std::clamp(app.convertFormat, 0, int(formats.size()) - 1)].extension;
    const std::string stem = app.songPath.empty() ? "song" : fromPath(toPath(app.songPath).stem());
    startJob(app, [&app, song = song, synth = synth, folder, stem, extension] {
        const int count = cw::exportStems(song, *synth, folder, stem, extension, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        });
        return (app.cancel ? tr("Cancelled after ") : tr("Saved ")) + std::to_string(count) + tr(" channel files to ") + folder;
    });
}

void importPack(App& app, const std::string& path) {
    auto pack = cw::loadPack(path);
    if (!pack) {
        app.say(tr("Not an instrument pack: ") + baseName(path));
        return;
    }
    // Never write over a pack that is already there.
    std::string base = cw::presetName(pack->name);
    if (base.empty()) base = "Imported";
    pack->name = base;
    for (int i = 2; cw::loadPack(packFile(app, pack->name)); ++i) pack->name = base + " " + std::to_string(i);
    if (!cw::savePack(*pack, packFile(app, pack->name))) {
        app.say(tr("Could not save the pack"));
        return;
    }
    std::lock_guard<std::mutex> g(app.lock);
    cw::Settings settings = app.player.synth.settings();
    settings.pack = pack;
    app.player.synth.setSettings(settings);
    app.say(tr("Using instrument pack ") + pack->name);
}

void exportPack(App& app, const std::string& path) {
    std::shared_ptr<const cw::InstrumentPack> pack;
    {
        std::lock_guard<std::mutex> g(app.lock);
        pack = app.player.synth.settings().pack;
    }
    if (pack) app.say(cw::savePack(*pack, path) ? tr("Saved ") + path : tr("Could not save ") + path);
}

void saveSong(App& app, const std::string& path) {
    std::shared_ptr<const cw::Song> song;
    {
        std::lock_guard<std::mutex> g(app.lock);
        song = app.player.sharedSong();
    }
    if (!song) return;
    if (song->module) {
        app.say(tr("A module cannot be saved as MIDI"));
        return;
    }
    try {
        cw::saveMidi(*song, path);
        app.dirty = false;
        app.songPath = path;
        app.playlist.add(path);
        app.say(tr("Saved ") + path);
    } catch (const std::exception& e) {
        app.say(e.what());
    }
}

void saveTake(App& app, const std::string& path) {
    cw::Song song;
    {
        std::lock_guard<std::mutex> g(app.liveLock);
        song.events = app.take;
    }
    if (song.events.empty()) return;
    song.timeBase = 480;
    song.title = "Recording";
    song.duration = song.events.back().time;
    try {
        cw::saveMidi(song, path);
        {
            std::lock_guard<std::mutex> g(app.liveLock);
            app.take.clear();
        }
        openFiles(app, {path});
    } catch (const std::exception& e) {
        app.say(e.what());
    }
}

// Starts a loudness measurement when the song or the kind of sound has changed.
void updateGain(App& app) {
    std::shared_ptr<const cw::Song> song;
    std::shared_ptr<cw::Synth> synth;
    {
        std::lock_guard<std::mutex> g(app.lock);
        const cw::Settings& s = app.player.synth.settings();
        if (!s.normalize) {
            app.gain = 1;
            app.measured = nullptr;
            return;
        }
        const int sound = int(s.engine) * 100 + int(s.instruments);
        song = app.player.sharedSong();
        if (!song || app.measuring || (song.get() == app.measured && sound == app.measuredSound)) return;
        app.measured = song.get();
        app.measuredSound = sound;
        synth = std::make_shared<cw::Synth>(app.player.synth);
    }
    if (app.measurer.joinable()) app.measurer.join();
    app.measuring = true;
    app.measurer = std::thread([&app, song, synth] {
        const float gain = cw::loudnessGain(song, *synth, [&app](double) { return !app.stopMeasuring; });
        app.gain = gain;
        app.measuring = false;
    });
}

void startExport(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    startJob(app, [&app, song, synth, path] {
        const bool done = cw::exportAudio(song, *synth, path, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        });
        return done ? tr("Saved ") + path : std::string(tr("Export cancelled"));
    });
}

void handlePicks(App& app) {
    decltype(app.picked) picked;
    {
        std::lock_guard<std::mutex> g(app.dialogLock);
        picked.swap(app.picked);
    }
    for (auto& [pick, paths] : picked) {
        switch (pick) {
            case Pick::Open: openFiles(app, paths); break;
            case Pick::AddFiles:
            case Pick::AddFolder: addFiles(app, paths); break;
            case Pick::SoundFont: openSoundFont(app, paths[0], true); break;
            case Pick::Export: startExport(app, paths[0]); break;
            case Pick::Video: startVideo(app, paths[0]); break;
            case Pick::ConvertFolder: convertPlaylist(app, paths[0]); break;
            case Pick::StemFolder: startStems(app, paths[0]); break;
            case Pick::SaveSong: saveSong(app, paths[0]); break;
            case Pick::SaveTake: saveTake(app, paths[0]); break;
            case Pick::ImportPack: importPack(app, paths[0]); break;
            case Pick::Background: loadBackground(app, paths[0]); break;
            case Pick::LibraryFolder:
                if (std::find(app.library.folders.begin(), app.library.folders.end(), paths[0]) ==
                    app.library.folders.end())
                    app.library.folders.push_back(paths[0]);
                app.library.save(app.dataDir + "library.txt");
                startScan(app);
                break;
            case Pick::ExportPack: exportPack(app, paths[0]); break;
            default: break;
        }
    }
}

// A system font with Japanese glyphs, so titles and lyrics can be read.
void loadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontDefaultVector();  // stays sharp when scaled
    for (const char* path : {"C:\\Windows\\Fonts\\msgothic.ttc", "C:\\Windows\\Fonts\\meiryo.ttc",
                             "/System/Library/Fonts/\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAD\xE3\x82\x99"
                             "\xE8\xA7\x92\xE3\x82\xB3\xE3\x82\x99\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W3.ttc",
                             "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                             "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"}) {
        std::error_code error;
        if (!std::filesystem::exists(toPath(path), error)) continue;
        ImFontConfig merge;
        merge.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(path, 13.0f, &merge);
        break;
    }
}

}  // namespace

App::App(const cw::Config& c) : config(c), player(c.sampleRate), live(c.sampleRate) {
    player.synth.setSettings(c.synth);
    live.setSettings(c.synth);
    player.loop = c.loop;
    for (int i = 0; i < cw::kChannels; ++i) player.synth.setChannelEngine(i, c.channelEngine[i]);
    for (const auto& file : c.playlist) playlist.add(file);
    playlist.shuffle = c.shuffle;
    playlist.repeat = cw::Repeat(c.repeat);
    for (int i = 0; i < int(Pick::Count); ++i) tickets[i] = {this, Pick(i)};
}

void App::say(const std::string& text) {
    std::lock_guard<std::mutex> g(statusLock);
    status = text;
}

const cw::Skin* App::skin() const {
    for (const auto& s : skins)
        if (s.name == config.skin) return &s;
    return nullptr;
}

cw::Theme App::theme() const {
    if (const cw::Skin* s = skin()) {
        cw::Theme colors = s->colors;
        colors.name = s->name.c_str();
        return colors;
    }
    if (config.theme < cw::kThemeCount) return cw::builtinTheme(config.theme);
    const auto& c = config.colors;
    return {tr("Custom"), c[0], c[1], c[2], c[3], c[4], c[5]};
}

std::string baseName(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

void addFiles(App& app, const std::vector<std::string>& paths) {
    int added = 0;
    for (const auto& p : paths) added += app.playlist.add(p);
    app.say(tr("Added ") + std::to_string(added) + (added == 1 ? tr(" song") : tr(" songs")) + tr(" to the playlist"));
}

void playIndex(App& app, int index) {
    if (index < 0 || index >= app.playlist.size()) return;
    if (app.dirty) {  // ask before the edited notes are lost
        app.afterDiscard = [&app, index] { playIndex(app, index); };
        return;
    }
    app.playlist.select(index);
    loadSong(app, app.playlist.files()[index]);
}

void openFiles(App& app, const std::vector<std::string>& paths) {
    int first = -1;
    for (const auto& path : paths) {
        if (endsWith(path, ".sf2")) {
            openSoundFont(app, path, true);
            continue;
        }
        if (endsWith(path, ".cwpack")) {
            importPack(app, path);
            continue;
        }
        const auto& files = app.playlist.files();
        const auto found = std::find(files.begin(), files.end(), path);
        int index = int(found - files.begin());
        if (found == files.end()) {
            index = app.playlist.size();
            if (!app.playlist.add(path)) {
                app.say(tr("Not a song file: ") + baseName(path));
                continue;
            }
        }
        if (first < 0) first = index;
    }
    playIndex(app, first);
}

void skip(App& app, int direction) {
    playIndex(app, direction > 0 ? app.playlist.next(false) : app.playlist.previous());
}

void showDialog(App& app, Pick pick) {
    static const SDL_DialogFileFilter saved[] = {{"MIDI files", "mid"}};
    static const SDL_DialogFileFilter midi[] = {{"Songs", "mid;midi;smf;rmi;mod;xm;nsf;gbs"}, {"All files", "*"}};
    static const SDL_DialogFileFilter font[] = {{"SoundFont", "sf2"}};
    static const SDL_DialogFileFilter video[] = {{"MP4 video", "mp4"}};
    static const SDL_DialogFileFilter packs[] = {{"Instrument pack", "cwpack"}};
    static const SDL_DialogFileFilter pictures[] = {{"Picture", "png;bmp"}};
    static const std::vector<SDL_DialogFileFilter> audio = [] {
        std::vector<SDL_DialogFileFilter> list;
        for (const auto& f : cw::exportFormats()) list.push_back({f.name, f.extension});
        return list;
    }();
    Ticket* ticket = &app.tickets[int(pick)];
    switch (pick) {
        case Pick::Open:
        case Pick::AddFiles: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, midi, 2, nullptr, true); break;
        case Pick::AddFolder:
        case Pick::ConvertFolder:
        case Pick::LibraryFolder:
        case Pick::StemFolder: SDL_ShowOpenFolderDialog(onPicked, ticket, app.window, nullptr, false); break;
        case Pick::SaveSong:
        case Pick::SaveTake: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, saved, 1, nullptr); break;
        case Pick::SoundFont: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, font, 1, nullptr, false); break;
        case Pick::Export:
            SDL_ShowSaveFileDialog(onPicked, ticket, app.window, audio.data(), int(audio.size()), nullptr);
            break;
        case Pick::Video: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, video, 1, nullptr); break;
        case Pick::Background: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, pictures, 1, nullptr, false); break;
        case Pick::ImportPack: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, packs, 1, nullptr, false); break;
        case Pick::ExportPack: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, packs, 1, nullptr); break;
        default: break;
    }
}

// Every playlist song, converted with the current sound. Existing files are kept.
void convertPlaylist(App& app, const std::string& folder) {
    const auto [current, synth] = snapshot(app);
    const std::vector<std::string> files = app.playlist.files();
    const auto& formats = cw::exportFormats();
    const std::string extension = formats[std::clamp(app.convertFormat, 0, int(formats.size()) - 1)].extension;
    if (files.empty()) return;
    startJob(app, [&app, synth = synth, files, folder, extension] {
        int saved = 0, failed = 0;
        for (size_t i = 0; i < files.size() && !app.cancel; ++i) {
            try {
                const auto song = std::make_shared<const cw::Song>(cw::loadSongFile(files[i]));
                const std::string stem = fromPath(toPath(files[i]).stem());
                std::filesystem::path out = toPath(folder) / toPath(stem + "." + extension);
                for (int n = 2; std::filesystem::exists(out); ++n)
                    out = toPath(folder) / toPath(stem + " (" + std::to_string(n) + ")." + extension);
                saved += cw::exportAudio(song, *synth, fromPath(out), [&](double p) {
                    app.progress = float((double(i) + p) / double(files.size()));
                    return !app.cancel;
                });
            } catch (const std::exception&) {
                ++failed;
            }
        }
        std::string text = (app.cancel ? tr("Cancelled after ") : tr("Converted ")) + std::to_string(saved) + tr(" of ") +
                           std::to_string(files.size()) + tr(" songs");
        if (failed) text += ", " + std::to_string(failed) + tr(" failed");
        return text;
    });
}

void startVideo(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    const cw::Theme theme = app.theme();
    int width, height;
    videoSizeOf(app.config.videoSize, width, height);
    const cw::VideoLook look = videoLook(app, width, height);
    startJob(app, [&app, song = song, synth = synth, theme, path, width, height, look] {
        const bool done = cw::exportVideo(song, *synth, theme, path, width, height, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        }, look);
        return done ? tr("Saved ") + path : std::string(tr("Export cancelled"));
    });
}

void setLiveProgram(App& app, int program) {
    std::lock_guard<std::mutex> g(app.liveLock);
    app.config.liveProgram = program;
    for (int channel = 0; channel < 16; ++channel)
        if (channel != cw::kDrumChannel) app.liveEvents.push_back(uint32_t(0xC0 | channel) | uint32_t(program) << 8);
}

void checkForUpdates(App& app, bool announce) {
    if (app.checking) return;
    if (app.updater.joinable()) app.updater.join();
    app.checking = true;
    app.updater = std::thread([&app, announce] {
        try {
            const cw::Release latest = cw::latestRelease();
            if (cw::isNewer(latest.version, CHIPWRITE_VERSION)) {
                std::lock_guard<std::mutex> g(app.statusLock);
                app.update = latest;
            } else if (announce) {
                app.say(std::string(tr("You have the latest version, ")) + CHIPWRITE_VERSION);
            }
        } catch (const std::exception& e) {
            if (announce) app.say(std::string(tr("Update check failed: ")) + e.what());
        }
        app.checking = false;
    });
}

void setMidiDevice(App& app, const std::string& name) {
    app.midi.close();
    app.config.midiDevice = name;
    if (name.empty()) return;
    const bool opened = app.midi.open(name, [&app](uint8_t status, uint8_t d1, uint8_t d2) {
        std::lock_guard<std::mutex> g(app.liveLock);
        const int kind = status & 0xF0;
        if (app.recording && app.take.size() < 200000) {
            cw::Event e;
            e.time = double(SDL_GetTicks() - app.recordStart) / 1000;
            e.status = status;
            e.d1 = d1;
            e.d2 = d2;
            app.take.push_back(e);
        }
        if (kind == 0x90 || kind == 0x80) app.liveHeld[d1 & 127] = kind == 0x90 && d2;
        if (app.liveEvents.size() < 1024)  // without a sound device nothing drains this
            app.liveEvents.push_back(uint32_t(status) | uint32_t(d1) << 8 | uint32_t(d2) << 16);
    });
    app.say(opened ? tr("MIDI keyboard: ") + name : tr("Could not open MIDI device ") + name);
}

std::string presetFolder(const App& app) { return app.dataDir + "presets"; }

cw::SoundPreset currentSound(App& app) {
    cw::SoundPreset sound;
    sound.synth = app.player.synth.settings();
    sound.synth.tempo = app.player.speed;
    for (int i = 0; i < cw::kChannels; ++i) sound.channelEngine[i] = app.player.synth.channelEngine(i);
    return sound;
}

void applySound(App& app, const cw::SoundPreset& sound) {
    cw::Settings settings = sound.synth;
    if (!sound.pack.empty() && sound.pack == cw::presetName(sound.pack))
        settings.pack = cw::loadPack(packFile(app, sound.pack));
    app.player.synth.setSettings(settings);
    app.player.speed = sound.synth.tempo;
    for (int i = 0; i < cw::kChannels; ++i) app.player.synth.setChannelEngine(i, sound.channelEngine[i]);
}

void commitNotes(App& app) {
    std::stable_sort(app.notes.begin(), app.notes.end(),
                     [](const cw::Note& a, const cw::Note& b) { return a.start < b.start; });
    if (!app.player.song()) return;
    app.player.replace(std::make_shared<const cw::Song>(cw::withNotes(*app.player.song(), app.notes)));
    app.dirty = true;
}

void pushUndo(App& app) {
    app.undo.push_back({app.player.sharedSong(), app.notes});
    if (app.undo.size() > 100) app.undo.erase(app.undo.begin());
}

void replaceSong(App& app, cw::Song song) {
    app.player.replace(std::make_shared<const cw::Song>(std::move(song)));
    app.dirty = true;
}

void undoNotes(App& app) {
    if (app.undo.empty()) return;
    App::Step step = std::move(app.undo.back());
    app.undo.pop_back();
    app.dragNote = -1;
    app.notes = std::move(step.notes);
    app.player.replace(step.song);
    app.dirty = true;
}

void startNewSong(App& app) {
    if (app.dirty) {
        app.afterDiscard = [&app] { startNewSong(app); };
        return;
    }
    std::lock_guard<std::mutex> g(app.lock);
    if (app.hasStash) {  // the last song's preset does not carry over
        applySound(app, app.stash);
        app.hasStash = false;
    }
    app.player.load(std::make_shared<const cw::Song>(cw::newSong()));
    app.notes.clear();
    app.undo.clear();
    app.songPath.clear();
    app.dragNote = -1;
    app.editing = true;
    app.editChannel = 0;
    app.rollLow = 48;
    app.rollSpan = 36;
    app.say(tr("New song. Drag on the grid to add notes."));
}

void startRecording(App& app) {
    std::lock_guard<std::mutex> g(app.liveLock);
    app.take.clear();
    for (int channel = 0; channel < 16; ++channel) {
        if (channel == cw::kDrumChannel) continue;
        cw::Event e;
        e.status = uint8_t(0xC0 | channel);
        e.d1 = uint8_t(app.config.liveProgram);
        app.take.push_back(e);
    }
    app.recordStart = SDL_GetTicks();
    app.recording = true;
    app.say(tr("Recording from the MIDI keyboard..."));
}

void stopRecording(App& app) {
    bool played = false;
    {
        std::lock_guard<std::mutex> g(app.liveLock);
        app.recording = false;
        for (const auto& e : app.take) played |= (e.status & 0xF0) == 0x90 && e.d2;
        if (!played) app.take.clear();
    }
    if (played) showDialog(app, Pick::SaveTake);
    else app.say(tr("Nothing was played, so there is nothing to save"));
}

void setMini(App& app, bool mini) {
    if (mini == app.mini) return;
    app.mini = mini;
    if (mini) {
        app.fullMaximized = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_MAXIMIZED) != 0;
        if (app.fullMaximized) {
            SDL_RestoreWindow(app.window);
            SDL_SyncWindow(app.window);
        }
        SDL_GetWindowSize(app.window, &app.fullWidth, &app.fullHeight);
        SDL_SetWindowSize(app.window, int(px(520)), int(px(112)));
    } else {
        SDL_SetWindowSize(app.window, app.fullWidth, app.fullHeight);
        if (app.fullMaximized) SDL_MaximizeWindow(app.window);
    }
    SDL_SetWindowAlwaysOnTop(app.window, mini);
    SDL_SyncWindow(app.window);
}

// Gapless or crossfade: starts the next song before this one has stopped.
void moveOn(App& app) {
    const double between = app.config.between;
    if (between < 0 || app.dirty || app.editing || app.songPath.empty() || app.playlist.current() < 0) return;
    {
        std::lock_guard<std::mutex> g(app.lock);
        const auto& p = app.player;
        if (!p.playing() || p.loop || p.loopTo > p.loopFrom || p.song() == app.movedOn) return;
        const double early = std::max(0.03, between * p.speed);
        if (p.duration() <= early * 2 || p.position() < p.duration() - early) return;
        app.movedOn = p.song();
    }
    const int next = app.playlist.next(true);
    if (next < 0) return;
    app.pendingFade = between;
    playIndex(app, next);
    app.pendingFade = -1;
}

void selectTrack(App& app, int track) {
    std::lock_guard<std::mutex> g(app.lock);
    const cw::Song* song = app.player.song();
    if (!song || !song->module || track < 0 || track >= song->module->tracks) return;
    app.fader.stop();
    app.player.load(std::make_shared<const cw::Song>(cw::trackOf(song->module, track)));
    app.player.play();
}

// usage: chipwrite [song.mid ...] [--config file] [--screenshot out.bmp [--show-settings] [--tab n]]
int main(int argc, char** argv) {
    std::vector<std::string> startFiles;
    std::string shot, configPath, videoOut;
    bool showSettings = false;
    int startTab = -1, settingsTab = -1;
    bool mini = false, editing = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) shot = argv[++i];
        else if (std::strcmp(argv[i], "--video") == 0 && i + 1 < argc) videoOut = argv[++i];
        else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) configPath = argv[++i];
        else if (std::strcmp(argv[i], "--tab") == 0 && i + 1 < argc) startTab = SDL_atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--show-settings") == 0) showSettings = true;
        else if (std::strcmp(argv[i], "--settings-tab") == 0 && i + 1 < argc) settingsTab = SDL_atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--mini") == 0) mini = true;
        else if (std::strcmp(argv[i], "--edit") == 0) editing = true;
        else startFiles.emplace_back(argv[i]);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ChipWrite", SDL_GetError(), nullptr);
        return 1;
    }
    const bool ownConfig = !configPath.empty();
    if (configPath.empty()) {
        if (char* dir = SDL_GetPrefPath("ChipWrite", "ChipWrite")) {
            configPath = std::string(dir) + "settings.ini";
            // Carry settings over from the project's earlier spelling, "Chipwright".
            const auto root = toPath(dir).parent_path().parent_path().parent_path();
            const auto earlier = root / "Chipwright" / "Chipwright" / "settings.ini";
            std::error_code error;
            if (!std::filesystem::exists(toPath(configPath), error))
                std::filesystem::copy_file(earlier, toPath(configPath), error);
            SDL_free(dir);
        }
    }
    const std::string dataDir = configPath.substr(0, configPath.find_last_of("/\\") + 1);
    // A second start (a double-clicked song, say) goes to the window already open.
    const bool ordinary = shot.empty() && !ownConfig;
    if (ordinary && shell::handToRunningCopy(dataDir, startFiles)) {
        SDL_Quit();
        return 0;
    }
    auto appStorage = std::make_unique<App>(cw::loadConfig(configPath));
    App& app = *appStorage;
    app.dataDir = dataDir;
    loadSkins(app);
    setLanguage(app.config.language);
    app.library.load(dataDir + "library.txt");
    if (!app.library.folders.empty() && ordinary) startScan(app);
    if (!app.config.videoBackground.empty()) loadBackground(app, app.config.videoBackground);
    app.player.speed = app.config.synth.tempo;
    if (!app.config.pack.empty() && app.config.pack == cw::presetName(app.config.pack)) {
        cw::Settings settings = app.player.synth.settings();
        settings.pack = cw::loadPack(packFile(app, app.config.pack));
        app.player.synth.setSettings(settings);
    }
    if (ordinary) shell::takeHandedFiles(dataDir);  // left over from an earlier run
    app.showSettings = showSettings;
    app.startTab = startTab;
    app.startSettingsTab = settingsTab;
    app.editing = editing;

    // The saved size, else the desktop's display scaling; never larger than the screen.
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();
    float dpi = SDL_GetDisplayContentScale(display);
    if (dpi <= 0) dpi = 1;
    int width = int(kBaseWidth * dpi), height = int(kBaseHeight * dpi);
    if (app.config.windowWidth > 0 && app.config.windowHeight > 0) {
        width = app.config.windowWidth;
        height = app.config.windowHeight;
    }
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(display, &usable)) {
        const float fit = std::min({1.0f, usable.w * 0.95f / width, usable.h * 0.95f / height});
        width = int(width * fit);
        height = int(height * fit);
    }
    SDL_Renderer* renderer = nullptr;
    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | (app.config.maximized ? SDL_WINDOW_MAXIMIZED : 0);
    if (!SDL_CreateWindowAndRenderer("ChipWrite", width, height, flags, &app.window, &renderer)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ChipWrite", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);
    app.renderer = renderer;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    loadFonts();
    ImGui_ImplSDL3_InitForSDLRenderer(app.window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    if (app.config.bufferFrames > 0)
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(app.config.bufferFrames).c_str());
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, app.config.sampleRate};
    SDL_AudioStream* audio = nullptr;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO))
        audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feedAudio, &app);
    if (audio) SDL_ResumeAudioStreamDevice(audio);
    else app.say(std::string(tr("No audio device: ")) + SDL_GetError());

    if (!app.config.soundFont.empty()) openSoundFont(app, app.config.soundFont, false);
    setLiveProgram(app, app.config.liveProgram);
    if (!app.config.midiDevice.empty()) {
        const std::string saved = app.config.midiDevice;
        setMidiDevice(app, saved);
    }
    if (!startFiles.empty()) openFiles(app, startFiles);
    if (app.config.checkUpdates && shot.empty()) checkForUpdates(app, false);

    std::vector<std::string> dropped;
    bool running = true, wasPlaying = false;
    Uint64 lastInbox = 0, lastHanded = 0;
    for (int frame = 0; running; ++frame) {
        shell::enableMediaKeys(app.config.mediaKeys && shot.empty());
        const Uint64 frameStart = SDL_GetTicksNS();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT) {
                if (app.dirty) {
                    setMini(app, false);
                    app.afterDiscard = [&app] { app.quit = true; };
                } else {
                    running = false;
                }
            }
            if (event.type == SDL_EVENT_DROP_FILE && event.drop.data) dropped.emplace_back(event.drop.data);
            if (event.type == SDL_EVENT_DROP_COMPLETE && !dropped.empty()) {
                std::vector<std::string> files;
                std::error_code error;
                for (const auto& d : dropped) {
                    if (std::filesystem::is_directory(toPath(d), error)) addFiles(app, {d});
                    else files.push_back(d);
                }
                // A folder dropped on an idle player starts it.
                if (!files.empty()) openFiles(app, files);
                else if (!app.player.song()) playIndex(app, app.playlist.next(false));
                dropped.clear();
            }
        }
        handlePicks(app);
        for (const shell::MediaKey key : shell::takeMediaKeys()) {
            if (key == shell::MediaKey::Next) skip(app, 1);
            else if (key == shell::MediaKey::Previous) skip(app, -1);
            else if (key == shell::MediaKey::PlayPause && !app.player.song()) skip(app, 1);
            else {
                std::lock_guard<std::mutex> g(app.lock);
                if (key == shell::MediaKey::Stop) app.player.stop();
                else if (app.player.playing()) app.player.pause();
                else app.player.play();
            }
        }
        if (ordinary && SDL_GetTicks() - lastInbox > 300) {
            lastInbox = SDL_GetTicks();
            const auto handed = shell::takeHandedFiles(app.dataDir);
            if (!handed.empty()) {
                // Files arriving together: the first plays, the rest queue up.
                if (lastInbox - lastHanded > 1500) openFiles(app, handed);
                else addFiles(app, handed);
                lastHanded = lastInbox;
            }
        }
        updateGain(app);
        if (mini && frame == 5) setMini(app, true);
        if (!videoOut.empty() && frame == 3) startVideo(app, videoOut);
        if (editing && frame == 3) {  // show a selection and a loop for the screenshot
            app.rollSpan = 48;
            for (size_t i = 0; i < app.notes.size() && i < 24; ++i) app.notes[i].selected = app.notes[i].channel == 0;
            app.player.loopFrom = 1;
            app.player.loopTo = 3;
        }

        bool ended = false;
        {
            std::lock_guard<std::mutex> g(app.lock);
            const bool playing = app.player.playing();
            ended = wasPlaying && !playing && app.player.finished();
            wasPlaying = playing;
            // The keyboard sounds like the song's settings.
            app.live.setSettings(app.player.synth.settings());
        }
        if (ended && app.playlist.current() >= 0 && !app.dirty && !app.songPath.empty()) playIndex(app, app.playlist.next(true));
        moveOn(app);
        takeScan(app);
        if (app.quit) running = false;

        applyScale(app);
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        drawFrame(app);
        ImGui::Render();
        auto deferred = std::move(app.deferred);
        app.deferred.clear();
        for (auto& action : deferred) action();

        const uint32_t back = app.theme().background;
        SDL_SetRenderDrawColor(renderer, Uint8(back >> 16), Uint8(back >> 8), Uint8(back), 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        if (!shot.empty() && frame >= 90 && !app.working) {  // for automated visual checks
            if (SDL_Surface* s = SDL_RenderReadPixels(renderer, nullptr)) {
                SDL_SaveBMP(s, shot.c_str());
                SDL_DestroySurface(s);
            }
            running = false;
        }
        SDL_RenderPresent(renderer);
        const Uint64 wanted = SDL_NS_PER_SECOND / Uint64(app.config.frameRate);
        const Uint64 used = SDL_GetTicksNS() - frameStart;
        if (used < wanted) SDL_DelayNS(wanted - used);
        if (SDL_GetWindowFlags(app.window) & SDL_WINDOW_MINIMIZED) SDL_Delay(30);
    }

    shell::enableMediaKeys(false);
    app.cancel = true;
    app.stopMeasuring = true;
    app.stopScan = true;
    if (app.scanner.joinable()) app.scanner.join();
    if (app.measurer.joinable()) app.measurer.join();
    if (app.worker.joinable()) app.worker.join();
    if (app.updater.joinable()) app.updater.join();
    app.midi.close();
    if (audio) SDL_DestroyAudioStream(audio);
    if (shot.empty()) {  // automated runs leave the user's settings alone
        app.library.save(app.dataDir + "library.txt");
        setMini(app, false);
        const cw::SoundPreset sound = app.hasStash ? app.stash : currentSound(app);
        app.config.synth = sound.synth;
        app.config.pack = sound.synth.pack ? sound.synth.pack->name : "";
        app.config.channelEngine = sound.channelEngine;
        app.config.loop = app.player.loop;
        app.config.playlist = app.playlist.files();
        app.config.shuffle = app.playlist.shuffle;
        app.config.repeat = int(app.playlist.repeat);
        const SDL_WindowFlags now = SDL_GetWindowFlags(app.window);
        app.config.maximized = (now & SDL_WINDOW_MAXIMIZED) != 0;
        if (!(now & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)))
            SDL_GetWindowSize(app.window, &app.config.windowWidth, &app.config.windowHeight);
        cw::saveConfig(app.config, configPath);
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(app.window);
    SDL_Quit();
    return 0;
}
