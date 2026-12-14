// Everything drawn in the window.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "app.hpp"
#include "imgui.h"
#include "text.hpp"

namespace {

ImU32 ink(uint32_t rgb, int alpha = 255) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, alpha); }

ImVec4 shade(uint32_t rgb, float alpha = 1) {
    return ImVec4((rgb >> 16 & 255) / 255.0f, (rgb >> 8 & 255) / 255.0f, (rgb & 255) / 255.0f, alpha);
}

void themeColors(ImGuiStyle& style, const cw::Theme& t) {
    if (cw::isLight(t.background)) ImGui::StyleColorsLight(&style);
    else ImGui::StyleColorsDark(&style);
    auto tint = [&](float amount) { return shade(cw::mix(t.background, t.accent, amount)); };
    auto fade = [&](float amount) { return shade(cw::mix(t.background, t.text, amount)); };
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = shade(t.text);
    c[ImGuiCol_TextDisabled] = fade(0.55f);
    c[ImGuiCol_WindowBg] = shade(t.background);
    c[ImGuiCol_PopupBg] = shade(t.panel);
    c[ImGuiCol_Border] = fade(0.22f);
    c[ImGuiCol_Separator] = fade(0.22f);
    c[ImGuiCol_FrameBg] = tint(0.22f);
    c[ImGuiCol_FrameBgHovered] = tint(0.36f);
    c[ImGuiCol_FrameBgActive] = tint(0.5f);
    c[ImGuiCol_Button] = tint(0.4f);
    c[ImGuiCol_ButtonHovered] = tint(0.6f);
    c[ImGuiCol_ButtonActive] = tint(0.8f);
    c[ImGuiCol_Header] = tint(0.35f);
    c[ImGuiCol_HeaderHovered] = tint(0.55f);
    c[ImGuiCol_HeaderActive] = tint(0.7f);
    c[ImGuiCol_Tab] = tint(0.2f);
    c[ImGuiCol_TabHovered] = tint(0.65f);
    c[ImGuiCol_TabSelected] = tint(0.5f);
    c[ImGuiCol_TabSelectedOverline] = shade(t.accent);
    c[ImGuiCol_TitleBg] = shade(t.panel);
    c[ImGuiCol_TitleBgActive] = tint(0.45f);
    c[ImGuiCol_CheckMark] = shade(t.text);
    c[ImGuiCol_CheckboxSelectedBg] = tint(0.5f);
    c[ImGuiCol_SliderGrab] = shade(t.accent);
    c[ImGuiCol_SliderGrabActive] = shade(cw::mix(t.accent, t.text, 0.3f));
    c[ImGuiCol_ResizeGrip] = tint(0.4f);
    c[ImGuiCol_ScrollbarBg] = shade(t.background);
    c[ImGuiCol_ScrollbarGrab] = fade(0.25f);
    c[ImGuiCol_TableHeaderBg] = shade(t.panel);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = shade(t.text, 0.04f);
    c[ImGuiCol_PlotLines] = shade(t.wave);
    c[ImGuiCol_PlotHistogram] = shade(t.meter);
}

std::string clockText(double seconds) {
    char text[16];
    std::snprintf(text, sizeof text, "%d:%02d", int(seconds) / 60, int(seconds) % 60);
    return text;
}

// SameLine, unless the next item would run past the right edge.
void flow(float width) {
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}

void shortcuts(App& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    auto& p = app.player;
    auto pressed = [](ImGuiKey key, bool repeat = false) { return ImGui::IsKeyPressed(key, repeat); };
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_O)) showDialog(app, Pick::Open);
        if (pressed(ImGuiKey_E) && p.song() && !app.working) showDialog(app, Pick::Export);
        return;
    }
    if (io.KeyAlt) return;
    if (pressed(ImGuiKey_Space)) {
        if (p.playing()) p.pause();
        else if (p.song()) p.play();
        else app.deferred.push_back([&app] { skip(app, 1); });
    }
    if (pressed(ImGuiKey_LeftArrow, true)) p.seek(p.position() - 5);
    if (pressed(ImGuiKey_RightArrow, true)) p.seek(p.position() + 5);
    if (pressed(ImGuiKey_UpArrow, true)) app.config.volume = std::min(1.0f, app.config.volume + 0.05f);
    if (pressed(ImGuiKey_DownArrow, true)) app.config.volume = std::max(0.0f, app.config.volume - 0.05f);
    if (pressed(ImGuiKey_N) || pressed(ImGuiKey_PageDown)) app.deferred.push_back([&app] { skip(app, 1); });
    if (pressed(ImGuiKey_P) || pressed(ImGuiKey_PageUp)) app.deferred.push_back([&app] { skip(app, -1); });
    if (pressed(ImGuiKey_S)) p.stop();
    if (pressed(ImGuiKey_L)) p.loop = !p.loop;
    if (pressed(ImGuiKey_F1)) app.showHelp = !app.showHelp;
    if (pressed(ImGuiKey_Escape)) app.showHelp = app.showSettings = false;
}

void transport(App& app) {
    auto& p = app.player;
    const bool loaded = p.song() != nullptr;
    if (ImGui::Button("Open")) showDialog(app, Pick::Open);
    ImGui::SameLine(0, px(2));
    if (ImGui::ArrowButton("recent", ImGuiDir_Down)) ImGui::OpenPopup("recentFiles");
    if (ImGui::BeginPopup("recentFiles")) {
        if (app.config.recent.empty()) ImGui::TextDisabled("No recent files");
        for (size_t i = 0; i < app.config.recent.size(); ++i) {
            const std::string path = app.config.recent[i];
            ImGui::PushID(int(i));
            if (ImGui::Selectable(baseName(path).c_str()))
                app.deferred.push_back([&app, path] { openFiles(app, {path}); });
            ImGui::SetItemTooltip("%s", path.c_str());
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(app.playlist.empty());
    if (ImGui::Button("|<")) app.deferred.push_back([&app] { skip(app, -1); });
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!loaded);
    ImGui::SameLine();
    if (ImGui::Button(p.playing() ? "Restart" : "Play", ImVec2(px(60), 0))) {
        if (p.playing()) p.seek(0);
        p.play();
    }
    ImGui::SameLine();
    if (ImGui::Button("Pause")) {
        if (p.playing()) p.pause(); else p.play();
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) p.stop();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(app.playlist.empty());
    if (ImGui::Button(">|")) app.deferred.push_back([&app] { skip(app, 1); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    char speed[24];
    std::snprintf(speed, sizeof speed, "Speed %gx", p.speed);
    if (ImGui::Button(speed, ImVec2(px(80), 0))) p.speed = p.speed == 1 ? 2 : p.speed == 2 ? 4 : 1;
    ImGui::SameLine();
    ImGui::Checkbox("Loop", &p.loop);
    ImGui::SameLine();
    ImGui::BeginDisabled(!loaded || app.working);
    if (ImGui::Button("Export...")) showDialog(app, Pick::Export);
    ImGui::SameLine();
    ImGui::BeginDisabled(!cw::videoSupported());
    if (ImGui::Button("Video...")) ImGui::OpenPopup("videoSize");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("videoSize")) {
        ImGui::TextDisabled("Falling notes, in the current theme");
        if (ImGui::Selectable("1280 x 720")) { app.videoSize = 0; showDialog(app, Pick::Video); }
        if (ImGui::Selectable("1920 x 1080")) { app.videoSize = 1; showDialog(app, Pick::Video); }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Settings")) app.showSettings = !app.showSettings;
    ImGui::SameLine();
    if (ImGui::Button("Help")) app.showHelp = !app.showHelp;

    float position = float(p.position());
    const float length = float(std::max(p.duration(), 0.001));
    ImGui::BeginDisabled(!loaded);
    ImGui::SetNextItemWidth(px(-140));
    if (ImGui::SliderFloat("##position", &position, 0, length, "", ImGuiSliderFlags_AlwaysClamp))
        p.seek(position);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Text("%s / %s", clockText(p.position()).c_str(), clockText(p.duration()).c_str());

    double bpm = 120;
    if (p.song())
        for (const auto& t : p.song()->tempos) {
            if (t.time > p.position()) break;
            bpm = t.bpm;
        }
    static const char* const kSystems[] = {"GM", "GM2", "GS", "SC-88", "XG"};
    ImGui::Text("Tempo %.1f BPM   TB %d   %s   %s", bpm, p.song() ? p.song()->timeBase : 0,
                kSystems[int(p.synth.system())],
                p.synth.sccMode() ? "SCC MODE 1" : cw::engineName(p.synth.settings().engine));
    if (p.song() && !p.song()->title.empty()) {
        ImGui::SameLine();
        ImGui::Text("   %s", cw::toUtf8(p.song()->title).c_str());
    }

    if (app.working) {
        ImGui::ProgressBar(app.progress, ImVec2(px(-80), 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.cancel = true;
    }
}

void drawScope(App& app) {
    float ordered[kScope];
    for (int i = 0; i < kScope; ++i) ordered[i] = app.scope[(app.scopePos + i) % kScope];
    ImGui::PlotLines("##scope", ordered, kScope, 0, nullptr, -0.8f, 0.8f, ImVec2(-1, px(50)));
}

// Keys sounding on one channel, drawn over a 128-key strip.
void keyStrip(const cw::Synth& synth, int channel, const cw::Theme& t) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(px(128), ImGui::GetContentRegionAvail().x);
    const float height = ImGui::GetTextLineHeight();
    const float key = width / 128;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int k = 0; k < 128; ++k) {
        const int n = k % 12;
        const bool black = n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
        draw->AddRectFilled(ImVec2(origin.x + k * key, origin.y), ImVec2(origin.x + (k + 1) * key, origin.y + height),
                            ink(cw::mix(t.background, t.text, black ? 0.07f : 0.17f)));
    }
    for (const auto& v : synth.voices()) {
        if (v.stage == cw::Voice::Stage::Off || v.channel != channel) continue;
        const int alpha = 80 + int(175 * std::clamp(v.level, 0.0f, 1.0f));
        draw->AddRectFilled(ImVec2(origin.x + v.key * key, origin.y),
                            ImVec2(origin.x + (v.key + 1) * key + 1, origin.y + height), ink(t.meter, alpha));
    }
    ImGui::Dummy(ImVec2(width, height));
}

// The 32-step waveform the channel is playing.
void waveCell(const cw::Synth& synth, int channel, const cw::Theme& t) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = px(56), height = ImGui::GetTextLineHeight();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height),
                        ink(cw::mix(t.background, t.text, 0.08f)));
    cw::Wave wave;
    if (synth.channelWave(channel, wave)) {
        ImVec2 points[64];
        for (int i = 0; i < 32; ++i) {
            const float y = origin.y + height / 2 - wave[i] / 128.0f * (height / 2 - 1);
            points[2 * i] = ImVec2(origin.x + i * width / 32, y);
            points[2 * i + 1] = ImVec2(origin.x + (i + 1) * width / 32, y);
        }
        draw->AddPolyline(points, 64, ink(t.wave), 0, px(1));
    }
    ImGui::Dummy(ImVec2(width, height));
}

const char* const kChannelEngines[] = {"Auto", "SCC", "FM", "Analog", "Phase", "Pluck", "Organ"};

void channelTab(App& app) {
    auto& synth = app.player.synth;
    const cw::Theme t = app.theme();
    const bool fm = synth.settings().engine == cw::Engine::Fm && !synth.sccMode();
    if (fm) app.port = 0;
    ImGui::RadioButton("Port A", &app.port, 0);
    ImGui::SameLine();
    ImGui::BeginDisabled(fm);
    ImGui::RadioButton("Port B", &app.port, 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Mute all"))
        for (int i = 0; i < cw::kChannels; ++i) { synth.setMute(i, true); synth.setSolo(i, false); }
    ImGui::SameLine();
    if (ImGui::Button("Unmute all"))
        for (int i = 0; i < cw::kChannels; ++i) { synth.setMute(i, false); synth.setSolo(i, false); }
    ImGui::SameLine();
    if (ImGui::Button("All engines auto"))
        for (int i = 0; i < cw::kChannels; ++i) synth.setChannelEngine(i, -1);
    ImGui::SameLine();
    ImGui::Text("   Voices %d/%d", synth.activeVoices(), fm ? cw::kFmVoices + 5 : cw::kVoices);

    const bool waves = app.config.waveforms;
    if (!ImGui::BeginTable("channels", waves ? 9 : 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        return;
    ImGui::TableSetupColumn("Ch");
    ImGui::TableSetupColumn("Mute");
    ImGui::TableSetupColumn("Solo");
    ImGui::TableSetupColumn("Instrument", ImGuiTableColumnFlags_WidthFixed, px(125));
    ImGui::TableSetupColumn("Engine", ImGuiTableColumnFlags_WidthFixed, px(64));
    ImGui::TableSetupColumn("Vol");
    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, px(80));
    if (waves) ImGui::TableSetupColumn("Wave", ImGuiTableColumnFlags_WidthFixed, px(56));
    ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (int i = 0; i < 16; ++i) {
        const int ch = app.port * 16 + i;
        const cw::Channel& c = synth.channel(ch);
        ImGui::PushID(ch);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(shade(cw::channelColor(ch, t)), "%2d", i + 1);
        ImGui::TableNextColumn();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(2), 0));  // rows stay one line tall
        bool mute = synth.muted(ch);
        if (ImGui::Checkbox("##m", &mute)) synth.setMute(ch, mute);
        // Double-clicking mute solos the part, as in GXSCC.
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            synth.setMute(ch, false);
            synth.setSolo(ch, !synth.soloed(ch));
        }
        ImGui::TableNextColumn();
        bool solo = synth.soloed(ch);
        if (ImGui::Checkbox("##s", &solo)) synth.setSolo(ch, solo);
        ImGui::TableNextColumn();
        if (synth.sccMode())
            ImGui::Text("Wave %02X%s", c.program, synth.userWaveDefined(c.program) ? "" : " (unset)");
        else if (const cw::Preset* preset = synth.preset(ch))
            ImGui::TextUnformatted(cw::toUtf8(preset->name).c_str());
        else
            ImGui::TextUnformatted(c.drums ? "Drum kit" : cw::programName(c.program));
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(c.drums || synth.sccMode());
        ImGui::SetNextItemWidth(-1);
        const int chosen = synth.channelEngine(ch) + 1;
        if (ImGui::BeginCombo("##e", kChannelEngines[chosen], ImGuiComboFlags_NoArrowButton)) {
            for (int e = 0; e <= cw::kEngineCount; ++e)
                if (ImGui::Selectable(kChannelEngines[e], e == chosen)) synth.setChannelEngine(ch, e - 1);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        ImGui::TableNextColumn();
        ImGui::Text("%3d", c.volume);
        ImGui::TableNextColumn();
        ImGui::ProgressBar(std::min(1.0f, synth.meter(ch)), ImVec2(-1, ImGui::GetTextLineHeight()), "");
        if (waves) {
            ImGui::TableNextColumn();
            waveCell(synth, ch, t);
        }
        ImGui::TableNextColumn();
        keyStrip(synth, ch, t);
        ImGui::PopID();
    }
    ImGui::EndTable();
}

// Notes scrolling right to left past a fixed play line.
void rollTab(App& app) {
    const cw::Theme t = app.theme();
    auto& p = app.player;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(px(100), ImGui::GetContentRegionAvail().x),
                      std::max(px(100), ImGui::GetContentRegionAvail().y));
    ImGui::InvisibleButton("roll", size);
    const float keys = px(34), lane = size.x - keys;
    const double seconds = app.rollSeconds, now = p.position(), left = now - seconds * 0.25;
    if (ImGui::IsItemHovered()) {
        if (const float wheel = ImGui::GetIO().MouseWheel; wheel != 0)
            app.rollSeconds = std::clamp(app.rollSeconds * std::pow(0.85f, wheel), 2.0f, 30.0f);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::GetIO().MousePos.x > origin.x + keys)
            p.seek(left + (ImGui::GetIO().MousePos.x - origin.x - keys) / lane * seconds);
    }
    int low = 127, high = 0;
    for (const auto& n : app.notes)
        if (n.channel % 16 != cw::kDrumChannel) { low = std::min<int>(low, n.key); high = std::max<int>(high, n.key); }
    if (low > high) { low = 48; high = 72; }
    const int span = std::clamp(high - low + 5, 36, 128);
    low = std::clamp((low + high) / 2 - span / 2, 0, 128 - span);
    const float row = size.y / span;
    auto y = [&](int key) { return origin.y + size.y - (key - low + 1) * row; };

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    std::array<uint32_t, 128> lit{};
    std::array<bool, 128> sounding{};
    for (int k = low; k < low + span; ++k) {
        const int n = k % 12;
        const bool black = n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
        draw->AddRectFilled(ImVec2(origin.x + keys, y(k)), ImVec2(origin.x + size.x, y(k) + row),
                            ink(cw::mix(t.background, t.text, black ? 0.03f : 0.08f)));
    }
    for (const auto& n : app.notes) {
        if (n.start > left + seconds) break;
        if (n.end < left || n.channel % 16 == cw::kDrumChannel) continue;
        const float x0 = origin.x + keys + float((n.start - left) / seconds) * lane;
        const float x1 = origin.x + keys + float((n.end - left) / seconds) * lane;
        const uint32_t color = cw::channelColor(n.channel, t);
        const bool on = n.start <= now && n.end > now;
        draw->AddRectFilled(ImVec2(std::max(x0, origin.x + keys), y(n.key) + 1),
                            ImVec2(std::max(x1 - 1, x0 + 1), y(n.key) + row),
                            ink(color, p.synth.muted(n.channel) ? 60 : on ? 255 : 190));
        if (on && !p.synth.muted(n.channel)) { sounding[n.key] = true; lit[n.key] = color; }
    }
    {
        std::lock_guard<std::mutex> g(app.liveLock);
        for (int k = 0; k < 128; ++k)
            if (app.liveHeld[k]) { sounding[k] = true; lit[k] = t.accent; }
    }
    const float line = origin.x + keys + lane * 0.25f;
    draw->AddLine(ImVec2(line, origin.y), ImVec2(line, origin.y + size.y), ink(t.text, 160), px(1));
    for (int k = low; k < low + span; ++k) {
        const int n = k % 12;
        const bool black = n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
        draw->AddRectFilled(ImVec2(origin.x, y(k) + 1), ImVec2(origin.x + keys - 2, y(k) + row),
                            ink(sounding[k] ? lit[k] : black ? 0x202020 : 0xF0F0F0));
        if (n == 0 && row >= px(7)) {
            char name[8];
            std::snprintf(name, sizeof name, "C%d", k / 12 - 1);
            draw->AddText(ImGui::GetFont(), std::min(ImGui::GetFontSize(), row * 1.4f), ImVec2(origin.x + 2, y(k) - 1),
                          ink(0x404040), name);
        }
    }
    draw->PopClipRect();
}

void playlistTab(App& app) {
    auto& list = app.playlist;
    if (ImGui::Button("Add files...")) showDialog(app, Pick::AddFiles);
    ImGui::SameLine();
    if (ImGui::Button("Add folder...")) showDialog(app, Pick::AddFolder);
    ImGui::SameLine();
    if (ImGui::Button("Clear")) list.clear();
    ImGui::SameLine();
    ImGui::Checkbox("Shuffle", &list.shuffle);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(100));
    int repeat = int(list.repeat);
    if (ImGui::Combo("##repeat", &repeat, "Play once\0Repeat all\0Repeat one\0")) list.repeat = cw::Repeat(repeat);

    const auto& formats = cw::exportFormats();
    app.convertFormat = std::clamp(app.convertFormat, 0, int(formats.size()) - 1);
    flow(px(220));
    ImGui::SetNextItemWidth(px(70));
    if (ImGui::BeginCombo("##format", formats[app.convertFormat].extension)) {
        for (int i = 0; i < int(formats.size()); ++i)
            if (ImGui::Selectable(formats[i].name, i == app.convertFormat)) app.convertFormat = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(list.empty() || app.working);
    if (ImGui::Button("Convert all...")) showDialog(app, Pick::ConvertFolder);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Converts every song with the current sound settings into a folder you choose");

    if (list.empty()) {
        ImGui::TextDisabled("Empty. Add files or a folder, or drop them on the window.");
        return;
    }
    ImGui::BeginChild("songs");
    ImGuiListClipper clipper;
    clipper.Begin(list.size());
    int remove = -1;
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd && i < list.size(); ++i) {
            ImGui::PushID(i);
            if (ImGui::SmallButton("x")) remove = i;
            ImGui::SameLine();
            if (ImGui::Selectable(baseName(list.files()[i]).c_str(), i == list.current()))
                app.deferred.push_back([&app, i] { playIndex(app, i); });
            ImGui::SetItemTooltip("%s", list.files()[i].c_str());
            ImGui::PopID();
        }
    if (remove >= 0) list.remove(remove);
    ImGui::EndChild();
}

void waveTab(App& app) {
    auto& synth = app.player.synth;
    cw::Settings s = synth.settings();
    bool changed = false;
    auto preset = [&](const char* name, auto shape) {
        if (ImGui::Button(name)) {
            for (int i = 0; i < 32; ++i)
                s.custom[i] = int8_t(std::lround(std::clamp(double(shape(i / 32.0)), -1.0, 1.0) * 127));
            changed = true;
        }
        ImGui::SameLine();
    };
    preset("Sine", [](double x) { return std::sin(x * 6.283185307); });
    preset("Square", [](double x) { return x < 0.5 ? 1.0 : -1.0; });
    preset("Pulse", [](double x) { return x < 0.25 ? 1.0 : -0.6; });
    preset("Triangle", [](double x) { return x < 0.5 ? 4 * x - 1 : 3 - 4 * x; });
    preset("Saw", [](double x) { return 1 - 2 * x; });
    preset("Random", [](double) { return std::rand() / double(RAND_MAX) * 2 - 1; });
    if (ImGui::Button("Smooth")) {
        const cw::Wave old = s.custom;
        for (int i = 0; i < 32; ++i)
            s.custom[i] = int8_t((old[(i + 31) % 32] + 2 * old[i] + old[(i + 1) % 32]) / 4);
        changed = true;
    }

    const bool active = s.engine == cw::Engine::Wavetable && s.instruments == cw::InstrumentSet::Custom;
    if (active) {
        ImGui::TextDisabled("Playing your wave. Choose another instrument set in Settings to stop.");
    } else if (ImGui::Button("Play songs with this wave")) {
        s.engine = cw::Engine::Wavetable;
        s.instruments = cw::InstrumentSet::Custom;
        changed = true;
    }

    const cw::Theme t = app.theme();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(px(160), ImGui::GetContentRegionAvail().x),
                      std::max(px(120), ImGui::GetContentRegionAvail().y));
    ImGui::InvisibleButton("draw", size);
    const float step = size.x / 32, middle = origin.y + size.y / 2;
    if (ImGui::IsItemActive()) {  // fill the columns passed since the last frame, too
        const ImVec2 mouse = ImGui::GetIO().MousePos, delta = ImGui::GetIO().MouseDelta;
        const float fromX = mouse.x - delta.x, fromY = mouse.y - delta.y;
        const int moves = 1 + int(std::abs(delta.x) / step * 2);
        for (int m = 0; m <= moves; ++m) {
            const float x = fromX + delta.x * m / moves, y = fromY + delta.y * m / moves;
            const int i = std::clamp(int((x - origin.x) / step), 0, 31);
            s.custom[i] = int8_t(std::lround(std::clamp((middle - y) / (size.y / 2), -1.0f, 1.0f) * 127));
        }
        changed = true;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                        ink(cw::mix(t.background, t.text, 0.06f)));
    for (int i = 0; i < 32; ++i) {
        const float top = middle - s.custom[i] / 127.0f * (size.y / 2);
        const float x = origin.x + i * step;
        draw->AddRectFilled(ImVec2(x + 1, std::min(top, middle)), ImVec2(x + step - 1, std::max(top, middle)),
                            ink(t.wave, 90));
        draw->AddLine(ImVec2(x, top), ImVec2(x + step, top), ink(t.wave), px(2));
    }
    draw->AddLine(ImVec2(origin.x, middle), ImVec2(origin.x + size.x, middle), ink(t.text, 60));
    if (changed) synth.setSettings(s);
}

void lyricsTab(App& app) {
    std::string text;
    for (const auto& l : app.player.song()->lyrics) {
        if (l.time > app.player.position()) break;
        for (unsigned char c : cw::toUtf8(l.text)) {  // convert first: Shift-JIS may contain '\\'
            if (c == '\r' || c == '/' || c == '\\') text += '\n';
            else if (c >= 32) text += char(c);
        }
    }
    ImGui::BeginChild("lyrics");
    ImGui::TextWrapped("%s", text.c_str());
    if (app.player.playing()) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

void sizeDialog(float& sizedFor, float height) {
    const ImGuiCond when = sizedFor == uiScale ? ImGuiCond_FirstUseEver : ImGuiCond_Always;
    ImGui::SetNextWindowSize(ImVec2(px(460), px(height)), when);
    sizedFor = uiScale;
}

void helpWindow(App& app) {
    if (!app.showHelp) return;
    sizeDialog(app.helpScale, 420);
    if (ImGui::Begin("Help", &app.showHelp, ImGuiWindowFlags_NoCollapse)) {
        ImGui::TextWrapped(
            "Drop MIDI files, folders or an .sf2 SoundFont on the window.\n\n"
            "Keyboard\n"
            "  Space            play or pause\n"
            "  Left / Right     back or forward 5 seconds\n"
            "  Up / Down        volume\n"
            "  N / P            next or previous song\n"
            "  S                stop\n"
            "  L                loop\n"
            "  Ctrl+O           open\n"
            "  Ctrl+E           export\n"
            "  F1, Esc          help, close dialogs\n\n"
            "Double-click a Mute box to solo that channel. The Engine column gives a channel its own engine.\n\n"
            "Piano roll: click to seek, mouse wheel to zoom.\n\n"
            "If audio crackles, choose a larger audio buffer in Settings.");
        ImGui::Separator();
        ImGui::TextWrapped("ChipWrite 0.3 - an SCC-style MIDI player. Window and audio by SDL, "
                           "interface by Dear ImGui.");
    }
    ImGui::End();
}

void soundSettings(App& app, cw::Settings& s, bool& changed) {
    int engine = int(s.engine), set = int(s.instruments), drums = int(s.drums);
    if (ImGui::Combo("Sound engine", &engine,
                     "SCC wavetable\0FM (2 operator)\0Analog (subtractive)\0Phase distortion\0Plucked string\0"
                     "Additive organ\0")) {
        s.engine = cw::Engine(engine);
        changed = true;
    }
    ImGui::BeginDisabled(engine != 0);
    if (ImGui::Combo("Instrument set", &set,
                     "Full wavetable\0Pulse\0Bare chip\0Famicom / NES\0Commodore Amiga\0Super Nintendo\0"
                     "Sega Genesis\0Game Boy\0Game Boy Advance\0Commander X16\0SoundFont (.sf2)\0Triangle\0"
                     "Your drawn wave\0")) {
        s.instruments = cw::InstrumentSet(set);
        if (set >= 3 && set <= 9) s.drums = cw::DrumSet(set - 1);  // matching kit
        else if (drums >= 2) s.drums = cw::DrumSet::Standard;
        changed = true;
    }
    ImGui::EndDisabled();
    if (ImGui::Button("Load SoundFont...")) showDialog(app, Pick::SoundFont);
    ImGui::SameLine();
    const auto& font = app.player.synth.soundFont();
    ImGui::TextUnformatted(font ? cw::toUtf8(font->name.empty() ? "loaded" : font->name).c_str() : "none loaded");
    int kit = int(s.drums);
    if (ImGui::Combo("Drum set", &kit,
                     "Standard\0Noise only\0Famicom / NES\0Commodore Amiga\0Super Nintendo\0Sega Genesis\0"
                     "Game Boy\0Game Boy Advance\0Commander X16\0")) {
        s.drums = cw::DrumSet(kit);
        changed = true;
    }
    changed |= ImGui::SliderFloat("Detune (cents)", &s.detuneCents, 0, 20, "%.0f");
    changed |= ImGui::Checkbox("Envelopes", &s.envelopes);
    changed |= ImGui::Checkbox("Mono output", &s.mono);
    bool filter = s.lowpassHz > 0;
    if (ImGui::Checkbox("Low-pass filter", &filter)) { s.lowpassHz = filter ? 8000.0f : 0.0f; changed = true; }
    if (filter)
        changed |= ImGui::SliderFloat("Cut-off (Hz)", &s.lowpassHz, 100, app.player.synth.sampleRate() / 2.0f, "%.0f",
                                      ImGuiSliderFlags_Logarithmic);
    ImGui::SeparatorText("Effects");
    changed |= ImGui::SliderFloat("Reverb", &s.reverb, 0, 2, "%.2f");
    changed |= ImGui::SliderFloat("Chorus", &s.chorus, 0, 2, "%.2f");
    ImGui::TextDisabled("These scale the amounts set in the MIDI file.");
}

void engineSettings(cw::Settings& s, bool& changed) {
    cw::EngineParams& p = s.params;
    ImGui::SeparatorText("Analog");
    changed |= ImGui::SliderFloat("Filter cut-off", &p.cutoff, 0.25f, 4, "%.2fx", ImGuiSliderFlags_Logarithmic);
    changed |= ImGui::SliderFloat("Resonance", &p.resonance, 0, 1, "%.2f");
    ImGui::SeparatorText("Plucked string");
    changed |= ImGui::SliderFloat("Brightness", &p.brightness, 0, 1, "%.2f");
    changed |= ImGui::SliderFloat("Ring time", &p.ring, 0.25f, 4, "%.2fx", ImGuiSliderFlags_Logarithmic);
    ImGui::SeparatorText("Phase distortion");
    changed |= ImGui::SliderFloat("Depth", &p.depth, 0, 1.5f, "%.2f");
    ImGui::SeparatorText("Additive organ");
    changed |= ImGui::Checkbox("Use these drawbars for every instrument", &p.customDrawbars);
    static const char* const kBars[] = {"16'", "5'", "8'", "4'", "2'", "2", "1'", "1.3", "1"};
    ImGui::BeginDisabled(!p.customDrawbars);
    for (int i = 0; i < 9; ++i) {
        ImGui::PushID(i);
        if (i) ImGui::SameLine();
        ImGui::BeginGroup();
        changed |= ImGui::VSliderInt("##bar", ImVec2(px(30), px(80)), &p.drawbars[i], 0, 8);
        ImGui::TextUnformatted(kBars[i]);
        ImGui::EndGroup();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

void displaySettings(App& app) {
    const cw::Theme current = app.theme();
    if (ImGui::BeginCombo("Theme", current.name)) {
        for (int i = 0; i <= cw::kThemeCount; ++i) {
            const char* name = i < cw::kThemeCount ? cw::builtinTheme(i).name : "Custom";
            if (ImGui::Selectable(name, i == app.config.theme)) {
                app.config.theme = i;
                app.restyle = true;
            }
        }
        ImGui::EndCombo();
    }
    if (app.config.theme == cw::kThemeCount) {
        static const char* const kNames[] = {"Background", "Panels", "Accent", "Text", "Meters and keys", "Waveforms"};
        for (int i = 0; i < 6; ++i) {
            const ImVec4 c = shade(app.config.colors[i]);
            float rgb[3] = {c.x, c.y, c.z};
            if (ImGui::ColorEdit3(kNames[i], rgb, ImGuiColorEditFlags_NoInputs)) {
                app.config.colors[i] = uint32_t(rgb[0] * 255 + 0.5f) << 16 | uint32_t(rgb[1] * 255 + 0.5f) << 8 |
                                       uint32_t(rgb[2] * 255 + 0.5f);
                app.restyle = true;
            }
        }
    } else if (ImGui::Button("Copy into Custom")) {
        app.config.colors = {current.background, current.panel, current.accent,
                             current.text,       current.meter, current.wave};
        app.config.theme = cw::kThemeCount;
        app.restyle = true;
    }
    ImGui::Separator();
    ImGui::Checkbox("Show waveforms", &app.config.waveforms);
    ImGui::SliderInt("Redraws per second", &app.config.frameRate, 10, 60);
}

void inputSettings(App& app) {
    const std::string open = app.midi.name();
    if (ImGui::BeginCombo("MIDI keyboard", open.empty() ? "None" : open.c_str())) {
        if (ImGui::Selectable("None", open.empty())) app.deferred.push_back([&app] { setMidiDevice(app, ""); });
        for (const auto& name : cw::MidiInput::devices())
            if (ImGui::Selectable(name.c_str(), name == open))
                app.deferred.push_back([&app, name] { setMidiDevice(app, name); });
        ImGui::EndCombo();
    }
    if (ImGui::BeginCombo("Instrument", cw::programName(app.config.liveProgram))) {
        for (int i = 0; i < 128; ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable(cw::programName(i), i == app.config.liveProgram))
                app.deferred.push_back([&app, i] { setLiveProgram(app, i); });
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::TextWrapped("The keyboard plays over the song, using the sound engine and instrument set you chose.");
}

void audioSettings(App& app, cw::Settings& s, bool& changed) {
    ImGui::SliderFloat("Playback volume", &app.config.volume, 0, 1, "%.2f");
    static const int rates[] = {44100, 48000, 96000};
    static const int buffers[] = {0, 256, 512, 1024, 2048, 4096};
    if (ImGui::BeginCombo("Sample rate", std::to_string(app.config.sampleRate).c_str())) {
        for (int r : rates)
            if (ImGui::Selectable(std::to_string(r).c_str(), r == app.config.sampleRate)) app.config.sampleRate = r;
        ImGui::EndCombo();
    }
    auto bufferName = [](int n) { return n ? std::to_string(n) + " samples" : std::string("Automatic"); };
    if (ImGui::BeginCombo("Audio buffer", bufferName(app.config.bufferFrames).c_str())) {
        for (int n : buffers)
            if (ImGui::Selectable(bufferName(n).c_str(), n == app.config.bufferFrames)) app.config.bufferFrames = n;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("Sample rate and buffer apply at the next start.");
    ImGui::Separator();
    if (ImGui::Button("Restore all settings to defaults")) {
        cw::Config fresh;
        fresh.soundFont = app.config.soundFont;  // files you chose are not settings
        fresh.recent = app.config.recent;
        fresh.midiDevice = app.config.midiDevice;
        app.config = fresh;
        s = fresh.synth;
        changed = true;
        app.restyle = true;
        app.player.loop = false;
        for (int i = 0; i < cw::kChannels; ++i) app.player.synth.setChannelEngine(i, -1);
    }
}

void settingsWindow(App& app) {
    if (!app.showSettings) return;
    sizeDialog(app.settingsScale, 440);
    if (ImGui::Begin("Settings", &app.showSettings, ImGuiWindowFlags_NoCollapse)) {
        cw::Settings s = app.player.synth.settings();
        bool changed = false;
        if (ImGui::BeginTabBar("settings")) {
            if (ImGui::BeginTabItem("Sound")) { soundSettings(app, s, changed); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Engine controls")) { engineSettings(s, changed); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Look")) { displaySettings(app); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Keyboard")) { inputSettings(app); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Audio")) { audioSettings(app, s, changed); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        if (changed) app.player.synth.setSettings(s);
    }
    ImGui::End();
}

}  // namespace

// Fonts and spacing follow the window: 1x at the design size, larger as it grows.
void applyScale(App& app) {
    int width = 0, height = 0;
    SDL_GetWindowSize(app.window, &width, &height);
    if (width <= 0 || height <= 0) return;
    float scale = std::min(float(width) / kBaseWidth, float(height) / kBaseHeight);
    scale = std::clamp(std::round(scale * 20) / 20, 0.75f, 6.0f);  // steps avoid constant font rebuilds
    if (scale == uiScale && !app.restyle) return;
    uiScale = scale;
    app.restyle = false;
    ImGuiStyle style;  // start from unscaled sizes, so rounding never accumulates
    themeColors(style, app.theme());
    style.FontSizeBase = ImGui::GetStyle().FontSizeBase;
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    ImGui::GetStyle() = style;
}

void drawFrame(App& app) {
    std::lock_guard<std::mutex> g(app.lock);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->WorkPos);
    ImGui::SetNextWindowSize(view->WorkSize);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus);
    shortcuts(app);
    transport(app);
    drawScope(app);
    const float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginTabBar("views")) {
        int index = 0;
        auto tab = [&](const char* name, auto&& body) {
            const ImGuiTabItemFlags flags = app.startTab == index++ ? ImGuiTabItemFlags_SetSelected : 0;
            if (!ImGui::BeginTabItem(name, nullptr, flags)) return;
            ImGui::BeginChild("body", ImVec2(0, -footer));
            body(app);
            ImGui::EndChild();
            ImGui::EndTabItem();
        };
        tab("Channels", channelTab);
        tab("Piano roll", rollTab);
        tab("Playlist", playlistTab);
        tab("Wave editor", waveTab);
        if (app.player.song() && !app.player.song()->lyrics.empty()) tab("Lyrics", lyricsTab);
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    {
        std::lock_guard<std::mutex> s(app.statusLock);
        ImGui::TextUnformatted(app.status.c_str());
    }
    ImGui::End();
    settingsWindow(app);
    helpWindow(app);
}
