// The visualizer: on screen, full screen, and the choices for video export.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "imgui.h"
#include "shell.hpp"

namespace {

// The title in pixels for a picture of this size; redrawn only when needed.
const cw::Image& titleFor(App& app, int width, int height) {
    const std::string key = app.config.videoTitle + "|" + std::to_string(width) + "x" + std::to_string(height);
    if (key != app.titleKey) {
        app.titleKey = key;
        app.title = {};
        cw::Image made;
        if (!app.config.videoTitle.empty() &&
            shell::renderText(app.config.videoTitle, width * 9 / 10, std::min(width, height) / 16, made.pixels,
                              made.width, made.height))
            app.title = std::move(made);
    }
    return app.title;
}

cw::TextDrawer lyricDrawer(int width, int height) {
    return [width, size = std::min(width, height) / 15](const std::string& text) {
        cw::Image made;
        if (!shell::renderText(text, width * 19 / 20, size, made.pixels, made.width, made.height)) return cw::Image{};
        return made;
    };
}

// The words being sung, laid out again only when the line changes.
void addLyrics(App& app, cw::Scene& scene, std::shared_ptr<const cw::Song> song, int width, int height) {
    if (!app.config.videoLyrics || !song) return;
    if (song != app.wordsOf) {
        app.words = cw::lyricLines(*song);
        app.wordsOf = song;
        app.lineKey.clear();
    }
    const int at = cw::lineAt(app.words, scene.time);
    if (at < 0) return;
    const std::string key = std::to_string(at) + " " + std::to_string(width) + " " + std::to_string(height);
    if (key != app.lineKey) {
        const cw::TextDrawer draw = lyricDrawer(width, height);
        app.line = cw::layOut(app.words[size_t(at)], draw);
        app.nextLine = at + 1 < int(app.words.size()) ? cw::layOut(app.words[size_t(at) + 1], draw) : cw::SungLine{};
        app.lineKey = key;
    }
    scene.lyric = &app.line;
    scene.nextLyric = &app.nextLine;
}

// Gathers what the picture needs while the lock is held, and draws it after.
void showPicture(App& app, ImVec2 size, int width, int height) {
    if (width < 16 || height < 16) return;
    if (!app.picture || width != app.pictureWidth || height != app.pictureHeight) {
        if (app.picture) SDL_DestroyTexture(app.picture);
        app.picture = SDL_CreateTexture(app.renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING,
                                        width, height);
        app.pictureWidth = width;
        app.pictureHeight = height;
        app.fitted = {};
    }
    if (!app.picture) return;

    auto& p = app.player;
    const cw::Theme theme = app.theme();
    cw::Scene scene;
    scene.style = cw::Visual(app.config.visual);
    const cw::Tune* tune = p.tune();
    if (tune && scene.style == cw::Visual::Notes) scene.style = cw::Visual::Scopes;
    scene.time = p.position();
    scene.duration = p.duration();
    scene.sampleRate = p.synth.sampleRate();
    p.setCapture(scene.style == cw::Visual::Scopes);
    std::vector<int> channels = cw::usedChannels(app.notes);
    if (tune)
        for (int c = 0; c < tune->channels(); ++c) channels.push_back(c);
    if (scene.style == cw::Visual::Scopes)
        for (int channel : channels) {
            cw::Trace trace;
            trace.channel = channel;
            if (!p.playing() || !p.trace(channel, cw::kTraceShown, trace.samples)) trace.samples.clear();
            scene.traces.push_back(std::move(trace));
        }
    if (scene.style == cw::Visual::Spectrum) {
        scene.sound.resize(kScope);
        for (int i = 0; i < kScope; ++i) scene.sound[i] = app.scope[(app.scopePos + i) % kScope];
    }
    app.deferred.push_back([&app, scene = std::move(scene), theme, width, height, song = p.sharedSong()]() mutable {
        if (app.background.width && (app.fitted.width != width || app.fitted.height != height ||
                                     app.fittedColor != theme.background)) {
            app.fitted = cw::fitBackground(app.background, width, height, theme);
            app.fittedColor = theme.background;
        }
        scene.notes = &app.notes;
        if (app.background.width) scene.background = &app.fitted;
        const cw::Image& title = titleFor(app, width, height);
        if (title.width) scene.title = &title;
        addLyrics(app, scene, song, width, height);
        cw::drawScene(app.pixels, width, height, scene, theme, app.bars);
        SDL_UpdateTexture(app.picture, nullptr, app.pixels.data(), width * 4);
    });
    ImGui::Image(ImTextureRef(app.picture), size);
}

}  // namespace

void videoSizeOf(int choice, int& width, int& height) {
    static const int kWidths[] = {1280, 1920, 720, 1080}, kHeights[] = {720, 1080, 1280, 1920};
    width = kWidths[std::clamp(choice, 0, 3)];
    height = kHeights[std::clamp(choice, 0, 3)];
}

cw::VideoLook videoLook(App& app, int width, int height) {
    cw::VideoLook look;
    look.style = cw::Visual(app.config.visual);
    look.background = app.background;
    look.title = titleFor(app, width, height);
    look.fps = app.config.videoFps;
    if (app.config.videoLyrics) look.text = lyricDrawer(width, height);
    return look;
}

void loadBackground(App& app, const std::string& path) {
    const bool png = path.size() > 4 && SDL_strcasecmp(path.c_str() + path.size() - 4, ".png") == 0;
    SDL_Surface* loaded = png ? SDL_LoadPNG(path.c_str()) : SDL_LoadBMP(path.c_str());
    SDL_Surface* argb = loaded ? SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ARGB8888) : nullptr;
    SDL_DestroySurface(loaded);
    if (!argb || argb->w > 16384 || argb->h > 16384) {
        SDL_DestroySurface(argb);
        app.say(tr("Could not read that picture (PNG or BMP)"));
        return;
    }
    app.background = {argb->w, argb->h, {}};
    app.background.pixels.resize(size_t(argb->w) * argb->h);
    for (int y = 0; y < argb->h; ++y)
        std::memcpy(app.background.pixels.data() + size_t(y) * argb->w,
                    static_cast<const uint8_t*>(argb->pixels) + size_t(y) * argb->pitch, size_t(argb->w) * 4);
    SDL_DestroySurface(argb);
    app.config.videoBackground = path;
    app.fitted = {};
}

void setFullscreen(App& app, bool on) {
    if (app.mini || on == app.fullscreen) return;
    app.fullscreen = on;
    SDL_SetWindowFullscreen(app.window, on);
}

void fullscreenView(App& app) {
    const ImVec2 size = ImGui::GetContentRegionAvail();
    // Drawn at no more than 1280 wide, then stretched: it is all flat shapes.
    const float scale = std::min(1.0f, 1280 / std::max(1.0f, std::max(size.x, size.y)));
    showPicture(app, size, int(size.x * scale), int(size.y * scale));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        app.deferred.push_back([&app] { setFullscreen(app, false); });
}

void visualsTab(App& app) {
    ImGui::SetNextItemWidth(px(150));
    const char* styles[] = {tr("Falling notes"), tr("Channel scopes"), tr("Spectrum")};
    ImGui::Combo("##style", &app.config.visual, styles, 3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(180));
    const char* sizes[] = {"1280 x 720", "1920 x 1080", tr("720 x 1280 (phone)"), tr("1080 x 1920 (phone)")};
    ImGui::Combo("##size", &app.config.videoSize, sizes, 4);
    ImGui::SameLine();
    ImGui::BeginDisabled(!app.player.song() || !cw::videoSupported());
    if (ImGui::Button(tr("Save video..."))) showDialog(app, Pick::Video);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Full screen"))) app.deferred.push_back([&app] { setFullscreen(app, true); });

    char title[121];
    std::snprintf(title, sizeof title, "%s", app.config.videoTitle.c_str());
    ImGui::SetNextItemWidth(px(280));
    if (ImGui::InputTextWithHint("##title", tr("Title shown in the video"), title, sizeof title))
        app.config.videoTitle = title;
    ImGui::SameLine();
    bool smooth = app.config.videoFps == 60;
    if (ImGui::Checkbox(tr("60 fps"), &smooth)) app.config.videoFps = smooth ? 60 : 30;
    ImGui::SameLine();
    ImGui::Checkbox(tr("Show lyrics"), &app.config.videoLyrics);
    ImGui::SameLine();
    if (ImGui::Button(tr("Background..."))) showDialog(app, Pick::Background);
    if (app.background.width) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Remove"))) {
            app.background = {};
            app.fitted = {};
            app.config.videoBackground.clear();
        }
    }

    // As large as fits, in the shape the video will have.
    int width, height;
    videoSizeOf(app.config.videoSize, width, height);
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const float fit = std::min(room.x / width, room.y / height);
    const ImVec2 size(width * fit, height * fit);
    const float draw = std::min(fit, 1280.0f / std::max(width, height));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room.x - size.x) / 2);
    showPicture(app, size, int(width * draw), int(height * draw));
}
