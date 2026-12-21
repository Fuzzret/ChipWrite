// ChipWrite desktop player: SDL3 for window and audio, Dear ImGui for widgets.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "chipexport.hpp"
#include "app.hpp"
#include "skinview.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include "consoles.hpp"
#include "files.hpp"
#include "shell.hpp"
#include "xmwrite.hpp"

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
            const double from = app.player.position();
            const bool playing = app.player.playing();
            app.player.render(buffer, n);
            if (app.player.playing()) app.fader.mix(buffer, n);
            if (app.takeStarts.exchange(false)) app.takeTime = 0;
            if (app.config.metronome) {
                const cw::Song* song = app.player.song();
                if (playing && song && !song->module) {
                    app.metronome.mix(buffer, n, *song, from, app.player.speed, app.player.synth.sampleRate());
                } else if (app.recording) {  // nothing playing along: the click keeps the time
                    static const cw::Song kEmpty;
                    app.metronome.mix(buffer, n, kEmpty, app.takeTime, app.config.recordBpm / 120.0,
                                      app.player.synth.sampleRate());
                    app.takeTime += double(n) / app.player.synth.sampleRate() * app.config.recordBpm / 120.0;
                }
            }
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
        cw::Song loaded = cw::loadSongFile(path);
        if (loaded.module) loaded = cw::trackOf(loaded.module, loaded.track, trackLength(app, path, loaded.track));
        auto song = std::make_shared<const cw::Song>(std::move(loaded));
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
            app.libraryChanged = true;
            app.notes = std::move(notes);
            app.songPath = path;
            app.undo.clear();
            app.redo.clear();
            app.drawn.clear();
            app.dragNote = -1;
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
    if (ticket.pick == Pick::SaveList && !cw::isPlaylistFile(paths[0])) paths[0] += ".m3u8";
    if (ticket.pick == Pick::ExportXm && !endsWith(paths[0], ".xm")) paths[0] += ".xm";
    if (ticket.pick == Pick::ExportVgm && !endsWith(paths[0], ".vgm")) paths[0] += ".vgm";
    if (ticket.pick == Pick::ExportNsf && !endsWith(paths[0], ".nsf")) paths[0] += ".nsf";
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
        // Saving keeps what this program knows of a song, so the first version of
        // a file made elsewhere stays beside it.
        std::error_code error;
        std::filesystem::path first = toPath(path);
        first += ".bak";
        if (path != app.backedUp && std::filesystem::exists(toPath(path), error) && !std::filesystem::exists(first, error))
            std::filesystem::copy_file(toPath(path), first, error);
        cw::saveMidi(*song, path);
        app.backedUp = path;
        app.dirty = false;
        app.songPath = path;
        const auto& files = app.playlist.files();
        if (std::find(files.begin(), files.end(), path) == files.end()) app.playlist.add(path);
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
    song.tempos = {{0, double(app.config.recordBpm)}};
    static constexpr double kSteps[] = {0, 1, 0.5, 0.25, 0.125};
    if (const double step = kSteps[std::clamp(app.config.recordSnap, 0, 4)]; step > 0) {
        auto notes = cw::songNotes(song);
        cw::quantize(notes, song, step);
        song = cw::withNotes(song, notes);
    }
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
        const int sound = (int(s.engine) * 100 + int(s.instruments)) * 100 + int(s.drums);
        song = app.player.sharedSong();
        if (!song || app.measuring || (song == app.measured && sound == app.measuredSound)) return;
        app.measured = song;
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

void startXm(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    startJob(app, [&app, song = song, synth = synth, path] {
        const bool done = cw::saveXm(*song, *synth, path, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        });
        return done ? tr("Saved ") + path : std::string(tr("Export cancelled"));
    });
}

void startChip(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    startJob(app, [song = song, synth = synth, path] {
        cw::exportChip(song, *synth, path);
        return tr("Saved ") + path;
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
            case Pick::SaveList:
                app.say(cw::writeM3u(app.playlist.files(), paths[0]) ? tr("Saved ") + paths[0]
                                                                     : tr("Could not save ") + paths[0]);
                break;
            case Pick::ExportXm: startXm(app, paths[0]); break;
            case Pick::ExportVgm:
            case Pick::ExportNsf: startChip(app, paths[0]); break;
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

bool playIndex(App& app, int index) {
    if (index < 0 || index >= app.playlist.size()) return false;
    if (app.dirty) {  // ask before the edited notes are lost
        app.afterDiscard = [&app, index] { playIndex(app, index); };
        return true;
    }
    app.playlist.select(index);
    return loadSong(app, app.playlist.files()[index]);
}

// Goes on to the next song, or back. Files that are missing or broken are passed
// over, but each at most once, so a list of nothing else comes to an end.
static void advance(App& app, int direction, bool finished) {
    const double fade = app.pendingFade;
    for (int tries = app.playlist.size(); tries > 0; --tries) {
        const int index = direction > 0 ? app.playlist.next(finished) : app.playlist.previous();
        if (index < 0) return;
        app.pendingFade = fade;
        if (playIndex(app, index)) return;
        // A broken song that is set to repeat would otherwise be tried for ever.
        if (app.playlist.repeat == cw::Repeat::One) finished = false;
    }
}

void openFiles(App& app, const std::vector<std::string>& paths) {
    int first = -1;
    for (const auto& path : paths) {
        if (endsWith(path, ".sf2") || endsWith(path, ".sf3")) {
            openSoundFont(app, path, true);
            continue;
        }
        if (endsWith(path, ".cwpack")) {
            importPack(app, path);
            continue;
        }
        const auto& files = app.playlist.files();
        if (cw::isPlaylistFile(path)) {
            const int before = app.playlist.size();
            if (app.playlist.add(path) && first < 0) first = before;
            else if (first < 0) app.say(tr("No songs in ") + baseName(path));
            continue;
        }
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
    advance(app, direction, false);
}

void showDialog(App& app, Pick pick) {
    static const SDL_DialogFileFilter saved[] = {{"MIDI files", "mid"}};
    static const std::string songs = [] {
        std::string list = "mid;midi;smf;rmi";
        for (const char* type : cw::kModuleTypes) list += std::string(";") + type;
        return list;
    }();
    static const SDL_DialogFileFilter midi[] = {
        {"Songs", songs.c_str()}, {"Playlists", "m3u;m3u8"}, {"All files", "*"}};
    static const SDL_DialogFileFilter lists[] = {{"Playlist", "m3u8"}};
    static const SDL_DialogFileFilter xm[] = {{"Tracker module", "xm"}};
    static const SDL_DialogFileFilter vgm[] = {{"VGM log", "vgm"}};
    static const SDL_DialogFileFilter nsf[] = {{"NSF music", "nsf"}};
    static const SDL_DialogFileFilter font[] = {{"SoundFont", "sf2;sf3"}};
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
        case Pick::AddFiles: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, midi, 3, nullptr, true); break;
        case Pick::SaveList: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, lists, 1, nullptr); break;
        case Pick::ExportXm: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, xm, 1, nullptr); break;
        case Pick::ExportVgm: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, vgm, 1, nullptr); break;
        case Pick::ExportNsf: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, nsf, 1, nullptr); break;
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

// A length set by hand for one track, else the general one.
static double lengthIn(const cw::Config& config, const std::string& path, int track) {
    const std::string suffix = "|" + std::to_string(track) + "|" + path;
    for (const auto& entry : config.trackLengths)
        if (entry.size() > suffix.size() && entry.compare(entry.size() - suffix.size(), suffix.size(), suffix) == 0)
            return std::clamp(SDL_atoi(entry.c_str()), 1, 3600);
    return config.ripSeconds;
}

double trackLength(const App& app, const std::string& path, int track) { return lengthIn(app.config, path, track); }

void setTrackLength(App& app, double seconds) {
    const cw::Song* song = app.player.song();
    if (!song || !song->module || !song->module->guessed) return;
    const std::string suffix = "|" + std::to_string(song->track) + "|" + app.songPath;
    auto& list = app.config.trackLengths;
    std::erase_if(list, [&](const std::string& e) {
        return e.size() > suffix.size() && e.compare(e.size() - suffix.size(), suffix.size(), suffix) == 0;
    });
    if (int(seconds) != app.config.ripSeconds) list.push_back(std::to_string(int(seconds)) + suffix);
    cw::Song changed = *song;
    changed.duration = seconds;
    app.player.replace(std::make_shared<const cw::Song>(std::move(changed)));
}

// Every playlist song, converted with the current sound. Existing files are kept.
void convertPlaylist(App& app, const std::string& folder) {
    const auto [current, synth] = snapshot(app);
    const std::vector<std::string> files = app.playlist.files();
    const auto& formats = cw::exportFormats();
    const std::string extension = formats[std::clamp(app.convertFormat, 0, int(formats.size()) - 1)].extension;
    if (files.empty()) return;
    // Lengths are looked up now: the settings belong to this thread.
    const cw::Config config = app.config;
    startJob(app, [&app, synth = synth, files, folder, extension, config] {
        int saved = 0, failed = 0;
        for (size_t i = 0; i < files.size() && !app.cancel; ++i) {
            try {
                const cw::Song loaded = cw::loadSongFile(files[i]);
                const bool rip = loaded.module && loaded.module->tracks > 1 && config.allTracks;
                const int tracks = rip ? loaded.module->tracks : 1;
                for (int t = 0; t < tracks && !app.cancel; ++t) {
                    const int track = rip ? t : loaded.track;
                    const auto song = std::make_shared<const cw::Song>(
                        loaded.module ? cw::trackOf(loaded.module, track, lengthIn(config, files[i], track)) : loaded);
                    std::string stem = fromPath(toPath(files[i]).stem());
                    if (rip) stem += (t < 9 ? " - 0" : " - ") + std::to_string(t + 1);
                    std::filesystem::path out = toPath(folder) / toPath(stem + "." + extension);
                    for (int n = 2; std::filesystem::exists(out); ++n)
                        out = toPath(folder) / toPath(stem + " (" + std::to_string(n) + ")." + extension);
                    const bool done = cw::exportAudio(song, *synth, fromPath(out), [&](double p) {
                        app.progress = float((double(i) + (t + p) / tracks) / double(files.size()));
                        return !app.cancel;
                    });
                    if (done && t + 1 == tracks) ++saved;
                }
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
    app.skipVersion = app.config.skipVersion;
    app.updater = std::thread([&app, announce] {
        try {
            const cw::Release latest = cw::latestRelease();
            if (cw::isNewer(latest.version, CHIPWRITE_VERSION)) {
                if (announce || app.skipVersion != latest.version) {
                    std::lock_guard<std::mutex> g(app.statusLock);
                    app.update = latest;
                    app.updating = App::Updating::Found;
                }
            } else if (announce) {
                app.say(std::string(tr("You have the latest version, ")) + CHIPWRITE_VERSION);
            }
        } catch (const std::exception& e) {
            if (announce) app.say(std::string(tr("Update check failed: ")) + e.what());
        }
        app.checking = false;
    });
}

void installUpdate(App& app) {
    if (app.checking) return;
    if (app.updater.joinable()) app.updater.join();
    app.checking = true;
    app.stopUpdate = false;
    app.updateProgress = 0;
    app.updating = App::Updating::Working;
    app.updater = std::thread([&app] {
        try {
            cw::Release release;
            {
                std::lock_guard<std::mutex> g(app.statusLock);
                release = app.update;
            }
            const auto zip = cw::downloadRelease(release, [&app](double done) {
                app.updateProgress = float(done);
                return !app.stopUpdate;
            });
            const std::string program = shell::programPath();
            const size_t name = program.find_last_of("/\\") + 1;
            cw::installRelease(zip, program.substr(0, name), program.substr(name));
            shell::recordVersion(release.version);
            app.updating = App::Updating::Installed;
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> g(app.statusLock);
            app.updateError = e.what();
            app.updating = app.stopUpdate ? App::Updating::None : App::Updating::Failed;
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

void switchSound(App& app) {
    const cw::SoundPreset now = currentSound(app);
    if (app.hasOther) applySound(app, cw::withTone(now, app.other));  // else B starts as a copy of A
    app.other = now;
    app.hasOther = true;
    app.onB = !app.onB;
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
    app.redo.clear();
    app.dirty = true;
}

void pushUndo(App& app) {
    app.undo.push_back({app.player.sharedSong(), app.notes});
    if (app.undo.size() > 100) app.undo.erase(app.undo.begin());
}

void replaceSong(App& app, cw::Song song) {
    app.player.replace(std::make_shared<const cw::Song>(std::move(song)));
    app.redo.clear();
    app.dirty = true;
}

static void stepBack(App& app, std::vector<App::Step>& from, std::vector<App::Step>& to) {
    if (from.empty() || app.dragNote >= 0 || !app.drawn.empty()) return;  // not in the middle of a change
    to.push_back({app.player.sharedSong(), app.notes});
    App::Step step = std::move(from.back());
    from.pop_back();
    app.notes = std::move(step.notes);
    app.player.replace(step.song);
    app.dirty = true;
}

void undoNotes(App& app) { stepBack(app, app.undo, app.redo); }
void redoNotes(App& app) { stepBack(app, app.redo, app.undo); }

bool canSaveNow(const App& app) {
    return endsWith(app.songPath, ".mid") || endsWith(app.songPath, ".midi") || endsWith(app.songPath, ".smf");
}

void saveNow(App& app) {
    if (!canSaveNow(app)) showDialog(app, Pick::SaveSong);
    else app.deferred.push_back([&app] { saveSong(app, app.songPath); });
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
    app.redo.clear();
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
    app.takeStarts = true;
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

// The rest of a console rip's songs play before the next file. They go round from
// the one the file starts with. -1 after the last.
static int nextTrack(const App& app) {
    const cw::Song* song = app.player.song();
    if (!song || !song->module || song->module->tracks < 2 || !app.config.allTracks) return -1;
    const int next = (song->track + 1) % song->module->tracks;
    return next == song->module->firstTrack ? -1 : next;
}

// Gapless or crossfade: starts the next song before this one has stopped.
void moveOn(App& app) {
    const double between = app.config.between;
    if (between < 0 || app.dirty || app.editing || app.songPath.empty()) return;
    int track = -1;
    {
        std::lock_guard<std::mutex> g(app.lock);
        const auto& p = app.player;
        if (!p.playing() || p.loop || p.loopTo > p.loopFrom || p.sharedSong() == app.movedOn) return;
        const double early = std::max(0.03, between * p.speed);
        if (p.duration() <= early * 2 || p.position() < p.duration() - early) return;
        app.movedOn = p.sharedSong();
        track = nextTrack(app);
    }
    if (track < 0 && !app.playlist.started()) return;
    app.pendingFade = between;
    if (track >= 0) selectTrack(app, track);
    else advance(app, 1, true);
    app.pendingFade = -1;
}

void selectTrack(App& app, int track) {
    std::lock_guard<std::mutex> g(app.lock);
    const cw::Song* song = app.player.song();
    if (!song || !song->module || track < 0 || track >= song->module->tracks) return;
    if (app.pendingFade >= 0) app.fader.begin(app.player, app.pendingFade);
    else app.fader.stop();
    app.player.load(std::make_shared<const cw::Song>(
        cw::trackOf(song->module, track, trackLength(app, app.songPath, track))));
    app.player.play();
}

// The settings as they are now, ready to be written.
static void gatherConfig(App& app) {
    std::lock_guard<std::mutex> g(app.lock);
    const cw::SoundPreset sound = app.hasStash ? app.stash : currentSound(app);
    app.config.synth = sound.synth;
    app.config.pack = sound.synth.pack ? sound.synth.pack->name : "";
    app.config.channelEngine = sound.channelEngine;
    app.config.loop = app.player.loop;
    app.config.playlist = app.playlist.files();
    app.config.shuffle = app.playlist.shuffle;
    app.config.repeat = int(app.playlist.repeat);
    if (app.mini) return;
    const SDL_WindowFlags now = SDL_GetWindowFlags(app.window);
    app.config.maximized = (now & SDL_WINDOW_MAXIMIZED) != 0;
    if (!(now & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)))
        SDL_GetWindowSize(app.window, &app.config.windowWidth, &app.config.windowHeight);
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
    const std::string program = shell::programPath(), programFolder = program.substr(0, program.find_last_of("/\\") + 1);
    if (shot.empty() && !programFolder.empty()) cw::cleanUpUpdate(programFolder);
    if (app.config.checkUpdates && shot.empty()) checkForUpdates(app, false);
    app.preparer = std::thread([] { cw::sample(0, 440); });  // takes a moment, which would be heard later

    std::vector<std::string> dropped;
    bool running = true, wasPlaying = false;
    Uint64 lastInbox = 0, lastHanded = 0, lastSaved = SDL_GetTicks();
    std::string savedText;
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
        // Settings are kept as they change, not only at the end, in case it comes suddenly.
        if (shot.empty() && SDL_GetTicks() - lastSaved > 15000) {
            lastSaved = SDL_GetTicks();
            gatherConfig(app);
            const std::string text = cw::configText(app.config);
            if (text != savedText && cw::replaceFile(configPath, text)) savedText = text;
            if (app.libraryChanged && app.library.save(app.dataDir + "library.txt")) app.libraryChanged = false;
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
        int track = -1;
        {
            std::lock_guard<std::mutex> g(app.lock);
            const bool playing = app.player.playing();
            ended = wasPlaying && !playing && app.player.finished();
            wasPlaying = playing;
            if (ended) track = nextTrack(app);
            // The keyboard sounds like the song's settings.
            app.live.setSettings(app.player.synth.settings());
        }
        if (ended && track >= 0) selectTrack(app, track);
        else if (ended && app.playlist.started() && !app.dirty && !app.songPath.empty()) advance(app, 1, true);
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
    app.stopUpdate = true;
    if (app.preparer.joinable()) app.preparer.join();
    if (app.scanner.joinable()) app.scanner.join();
    if (app.measurer.joinable()) app.measurer.join();
    if (app.worker.joinable()) app.worker.join();
    if (app.updater.joinable()) app.updater.join();
    app.midi.close();
    if (audio) SDL_DestroyAudioStream(audio);
    if (shot.empty()) {  // automated runs leave the user's settings alone
        app.library.save(app.dataDir + "library.txt");
        setMini(app, false);
        gatherConfig(app);
        cw::saveConfig(app.config, configPath);
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(app.window);
    SDL_Quit();
    if (app.restart) shell::restart(ownConfig ? std::vector<std::string>{"--config", configPath} : std::vector<std::string>{});
    return 0;
}
