// ChipWrite desktop player: SDL3 for window and audio, Dear ImGui for widgets.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "app.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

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
            for (int i = 0; i < n; ++i) {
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
        auto song = std::make_shared<const cw::Song>(cw::parseMidi(cw::readFile(path)));
        auto notes = cw::songNotes(*song);
        {
            std::lock_guard<std::mutex> g(app.lock);
            app.player.load(song);
            app.player.play();
            app.notes = std::move(notes);
        }
        auto& recent = app.config.recent;
        recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
        recent.insert(recent.begin(), path);
        if (recent.size() > 10) recent.resize(10);
        app.say("Loaded " + baseName(path));
        return true;
    } catch (const std::exception& e) {
        app.say("Could not open " + baseName(path) + ": " + e.what());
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
        app.say("SoundFont: " + baseName(path));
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
            app.say(std::string("Export failed: ") + e.what());
        }
        app.working = false;
    });
}

// The song and a copy of the synth's setup, for rendering off the audio thread.
std::pair<std::shared_ptr<const cw::Song>, std::shared_ptr<cw::Synth>> snapshot(App& app) {
    std::lock_guard<std::mutex> g(app.lock);
    return {app.player.sharedSong(), std::make_shared<cw::Synth>(app.player.synth)};
}

void startExport(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    startJob(app, [&app, song, synth, path] {
        const bool done = cw::exportAudio(song, *synth, path, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        });
        return done ? "Saved " + path : std::string("Export cancelled");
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

cw::Theme App::theme() const {
    if (config.theme < cw::kThemeCount) return cw::builtinTheme(config.theme);
    const auto& c = config.colors;
    return {"Custom", c[0], c[1], c[2], c[3], c[4], c[5]};
}

std::string baseName(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

void addFiles(App& app, const std::vector<std::string>& paths) {
    int added = 0;
    for (const auto& p : paths) added += app.playlist.add(p);
    app.say("Added " + std::to_string(added) + (added == 1 ? " song" : " songs") + " to the playlist");
}

void playIndex(App& app, int index) {
    if (index < 0 || index >= app.playlist.size()) return;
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
        const auto& files = app.playlist.files();
        const auto found = std::find(files.begin(), files.end(), path);
        int index = int(found - files.begin());
        if (found == files.end()) {
            index = app.playlist.size();
            if (!app.playlist.add(path)) {
                app.say("Not a MIDI file: " + baseName(path));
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
    static const SDL_DialogFileFilter midi[] = {{"MIDI files", "mid;midi;smf;rmi"}, {"All files", "*"}};
    static const SDL_DialogFileFilter font[] = {{"SoundFont", "sf2"}};
    static const SDL_DialogFileFilter video[] = {{"MP4 video", "mp4"}};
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
        case Pick::ConvertFolder: SDL_ShowOpenFolderDialog(onPicked, ticket, app.window, nullptr, false); break;
        case Pick::SoundFont: SDL_ShowOpenFileDialog(onPicked, ticket, app.window, font, 1, nullptr, false); break;
        case Pick::Export:
            SDL_ShowSaveFileDialog(onPicked, ticket, app.window, audio.data(), int(audio.size()), nullptr);
            break;
        case Pick::Video: SDL_ShowSaveFileDialog(onPicked, ticket, app.window, video, 1, nullptr); break;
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
                const auto song = std::make_shared<const cw::Song>(cw::parseMidi(cw::readFile(files[i])));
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
        std::string text = (app.cancel ? "Cancelled after " : "Converted ") + std::to_string(saved) + " of " +
                           std::to_string(files.size()) + " songs";
        if (failed) text += ", " + std::to_string(failed) + " failed";
        return text;
    });
}

void startVideo(App& app, const std::string& path) {
    auto [song, synth] = snapshot(app);
    if (!song) return;
    const cw::Theme theme = app.theme();
    const int width = app.videoSize == 1 ? 1920 : 1280, height = app.videoSize == 1 ? 1080 : 720;
    startJob(app, [&app, song = song, synth = synth, theme, path, width, height] {
        const bool done = cw::exportVideo(song, *synth, theme, path, width, height, [&app](double p) {
            app.progress = float(p);
            return !app.cancel;
        });
        return done ? "Saved " + path : std::string("Export cancelled");
    });
}

void setLiveProgram(App& app, int program) {
    std::lock_guard<std::mutex> g(app.liveLock);
    app.config.liveProgram = program;
    for (int channel = 0; channel < 16; ++channel)
        if (channel != cw::kDrumChannel) app.liveEvents.push_back(uint32_t(0xC0 | channel) | uint32_t(program) << 8);
}

void setMidiDevice(App& app, const std::string& name) {
    app.midi.close();
    app.config.midiDevice = name;
    if (name.empty()) return;
    const bool opened = app.midi.open(name, [&app](uint8_t status, uint8_t d1, uint8_t d2) {
        std::lock_guard<std::mutex> g(app.liveLock);
        const int kind = status & 0xF0;
        if (kind == 0x90 || kind == 0x80) app.liveHeld[d1 & 127] = kind == 0x90 && d2;
        if (app.liveEvents.size() < 1024)  // without a sound device nothing drains this
            app.liveEvents.push_back(uint32_t(status) | uint32_t(d1) << 8 | uint32_t(d2) << 16);
    });
    app.say(opened ? "MIDI keyboard: " + name : "Could not open MIDI device " + name);
}

// usage: chipwrite [song.mid ...] [--config file] [--screenshot out.bmp [--show-settings] [--tab n]]
int main(int argc, char** argv) {
    std::vector<std::string> startFiles;
    std::string shot, configPath;
    bool showSettings = false;
    int startTab = -1;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) shot = argv[++i];
        else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) configPath = argv[++i];
        else if (std::strcmp(argv[i], "--tab") == 0 && i + 1 < argc) startTab = SDL_atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--show-settings") == 0) showSettings = true;
        else startFiles.emplace_back(argv[i]);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ChipWrite", SDL_GetError(), nullptr);
        return 1;
    }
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
    auto appStorage = std::make_unique<App>(cw::loadConfig(configPath));
    App& app = *appStorage;
    app.showSettings = showSettings;
    app.startTab = startTab;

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
    else app.say(std::string("No audio device: ") + SDL_GetError());

    if (!app.config.soundFont.empty()) openSoundFont(app, app.config.soundFont, false);
    setLiveProgram(app, app.config.liveProgram);
    if (!app.config.midiDevice.empty()) {
        const std::string saved = app.config.midiDevice;
        setMidiDevice(app, saved);
    }
    if (!startFiles.empty()) openFiles(app, startFiles);

    std::vector<std::string> dropped;
    bool running = true, wasPlaying = false;
    for (int frame = 0; running; ++frame) {
        const Uint64 frameStart = SDL_GetTicksNS();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT) running = false;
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

        bool ended = false;
        {
            std::lock_guard<std::mutex> g(app.lock);
            const bool playing = app.player.playing();
            ended = wasPlaying && !playing && app.player.finished();
            wasPlaying = playing;
            // The keyboard sounds like the song's settings.
            app.live.setSettings(app.player.synth.settings());
        }
        if (ended && app.playlist.current() >= 0) playIndex(app, app.playlist.next(true));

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
        if (!shot.empty() && frame == 90) {  // for automated visual checks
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

    app.cancel = true;
    if (app.worker.joinable()) app.worker.join();
    app.midi.close();
    if (audio) SDL_DestroyAudioStream(audio);
    if (shot.empty()) {  // automated runs leave the user's settings alone
        app.config.synth = app.player.synth.settings();
        app.config.loop = app.player.loop;
        for (int i = 0; i < cw::kChannels; ++i) app.config.channelEngine[i] = app.player.synth.channelEngine(i);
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
