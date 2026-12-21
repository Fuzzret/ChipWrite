// Everything drawn in the window.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "chipexport.hpp"
#include "app.hpp"
#include "skinview.hpp"
#include "imgui.h"
#include "shell.hpp"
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
    if (pressed(ImGuiKey_F11)) app.deferred.push_back([&app] { setFullscreen(app, !app.fullscreen); });
    if (app.fullscreen && pressed(ImGuiKey_Escape)) app.deferred.push_back([&app] { setFullscreen(app, false); });
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_Y, true) || (io.KeyShift && pressed(ImGuiKey_Z, true))) redoNotes(app);
        else if (pressed(ImGuiKey_Z, true)) undoNotes(app);
        if (pressed(ImGuiKey_S) && p.song() && !p.song()->module) {
            if (io.KeyShift) showDialog(app, Pick::SaveSong);
            else saveNow(app);
        }
        if (pressed(ImGuiKey_M)) app.deferred.push_back([&app] { setMini(app, !app.mini); });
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
    if (pressed(ImGuiKey_B) && !p.tune()) switchSound(app);
    if (pressed(ImGuiKey_L)) p.loop = !p.loop;
    if (pressed(ImGuiKey_F1)) app.showHelp = !app.showHelp;
    if (pressed(ImGuiKey_Escape)) app.showHelp = app.showSettings = false;
}

void transport(App& app) {
    auto& p = app.player;
    const bool loaded = p.song() != nullptr;
    if (ImGui::Button(tr("Open"))) showDialog(app, Pick::Open);
    ImGui::SameLine(0, px(2));
    if (ImGui::ArrowButton("recent", ImGuiDir_Down)) ImGui::OpenPopup("recentFiles");
    if (ImGui::BeginPopup("recentFiles")) {
        if (app.config.recent.empty()) ImGui::TextDisabled(tr("No recent files"));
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
    if (ImGui::Button(p.playing() ? tr("Restart") : tr("Play"), ImVec2(px(60), 0))) {
        if (p.playing()) p.seek(0);
        p.play();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Pause"))) {
        if (p.playing()) p.pause(); else p.play();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Stop"))) p.stop();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(app.playlist.empty());
    if (ImGui::Button(">|")) app.deferred.push_back([&app] { skip(app, 1); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    float tempo = float(p.speed);
    ImGui::SetNextItemWidth(px(80));
    if (ImGui::SliderFloat("##tempo", &tempo, 0.25f, 4, "%.2fx", ImGuiSliderFlags_Logarithmic)) p.speed = tempo;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) p.speed = 1;
    ImGui::SetItemTooltip(tr("Tempo. Right-click for normal speed."));
    ImGui::SameLine();
    ImGui::Checkbox(tr("Loop"), &p.loop);
    ImGui::SameLine();
    ImGui::BeginDisabled(!loaded || app.working);
    if (ImGui::Button(tr("Export..."))) ImGui::OpenPopup("exportMenu");
    ImGui::SameLine();
    ImGui::BeginDisabled(!cw::videoSupported());
    if (ImGui::Button(tr("Video..."))) app.openVisuals = true;
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("exportMenu")) {
        if (ImGui::Selectable(tr("The song as one file..."))) showDialog(app, Pick::Export);
        ImGui::BeginDisabled(p.tune() != nullptr);
        if (ImGui::Selectable(tr("A tracker module (.xm)..."))) showDialog(app, Pick::ExportXm);
        ImGui::EndDisabled();
        const cw::Settings& sound = p.synth.settings();
        ImGui::BeginDisabled(p.tune() != nullptr || !cw::canExportVgm(sound));
        if (ImGui::Selectable(tr("A sound chip log (.vgm)..."))) showDialog(app, Pick::ExportVgm);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", tr("For the Famicom, Game Boy, Master System and Genesis sets."));
        ImGui::BeginDisabled(p.tune() != nullptr || !cw::canExportNsf(sound));
        if (ImGui::Selectable(tr("A Famicom music file (.nsf)..."))) showDialog(app, Pick::ExportNsf);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", tr("For the Famicom set."));
        ImGui::SeparatorText(tr("Stems: one file per channel"));
        const auto& formats = cw::exportFormats();
        for (int i = 0; i < int(formats.size()); ++i)
            if (ImGui::Selectable(formats[i].name)) {
                app.convertFormat = i;
                showDialog(app, Pick::StemFolder);
            }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Settings"))) app.showSettings = !app.showSettings;
    ImGui::SameLine();
    if (ImGui::Button(tr("Help"))) app.showHelp = !app.showHelp;
    ImGui::SameLine();
    if (ImGui::Button(tr("Mini"))) app.deferred.push_back([&app] { setMini(app, true); });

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
    if (p.tune())
        ImGui::Text("%s", p.song()->module->format.c_str());
    else
        ImGui::Text("Tempo %.1f BPM   TB %d   %s   %s", bpm, p.song() ? p.song()->timeBase : 0,
                    kSystems[int(p.synth.system())],
                    p.synth.sccMode() ? "SCC MODE 1" : cw::engineName(p.synth.settings().engine));
    ImGui::SameLine();
    ImGui::Text(tr("   Key"));
    ImGui::SameLine();
    cw::Settings sound = p.synth.settings();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(2), 0));
    ImGui::SetNextItemWidth(px(80));
    bool moved = ImGui::SliderInt("##key", &sound.transpose, -12, 12, "%+d");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { sound.transpose = 0; moved = true; }
    ImGui::SetItemTooltip(tr("Transpose in semitones. Right-click to reset."));
    ImGui::PopStyleVar();
    if (moved) p.synth.setSettings(sound);
    if (p.song() && !p.song()->title.empty()) {
        ImGui::SameLine();
        ImGui::Text("   %s", cw::toUtf8(p.song()->title).c_str());
    }

    if (app.working) {
        ImGui::ProgressBar(app.progress, ImVec2(px(-80), 0));
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) app.cancel = true;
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

// The channels of a module, which has no MIDI instruments to show.
void moduleTab(App& app) {
    auto& synth = app.player.synth;
    const cw::Tune& tune = *app.player.tune();
    const cw::Song& song = *app.player.song();
    const cw::Module& module = *song.module;
    const cw::Theme t = app.theme();
    ImGui::Text("%s   %s%s%s", module.format.c_str(), module.title.c_str(), module.author.empty() ? "" : tr("  by "),
                module.author.c_str());
    if (module.tracks > 1) {
        ImGui::BeginDisabled(song.track <= 0);
        if (ImGui::ArrowButton("previous", ImGuiDir_Left))
            app.deferred.push_back([&app, n = song.track - 1] { selectTrack(app, n); });
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text(tr("Track %d of %d"), song.track + 1, module.tracks);
        ImGui::SameLine();
        ImGui::BeginDisabled(song.track + 1 >= module.tracks);
        if (ImGui::ArrowButton("next", ImGuiDir_Right))
            app.deferred.push_back([&app, n = song.track + 1] { selectTrack(app, n); });
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Checkbox(tr("Play every track"), &app.config.allTracks);
    }
    if (module.guessed) {
        if (module.tracks > 1) ImGui::SameLine();
        int seconds = int(song.duration + 0.5);
        ImGui::SetNextItemWidth(px(110));
        if (ImGui::InputInt(tr("Length in seconds"), &seconds, 5, 30, ImGuiInputTextFlags_EnterReturnsTrue))
            setTrackLength(app, std::clamp(seconds, 1, 3600));
        ImGui::SetItemTooltip(tr("This file does not say how long its songs are"));
    }
    if (!ImGui::BeginTable("module", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY))
        return;
    ImGui::TableSetupColumn(tr("Mute"));
    ImGui::TableSetupColumn(tr("Solo"));
    ImGui::TableSetupColumn(tr("Channel"), ImGuiTableColumnFlags_WidthFixed, px(125));
    ImGui::TableSetupColumn(tr("Level"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (int c = 0; c < tune.channels(); ++c) {
        ImGui::PushID(c);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        bool mute = synth.muted(c);
        if (ImGui::Checkbox("##m", &mute)) synth.setMute(c, mute);
        ImGui::TableNextColumn();
        bool solo = synth.soloed(c);
        if (ImGui::Checkbox("##s", &solo)) synth.setSolo(c, solo);
        ImGui::TableNextColumn();
        ImGui::TextColored(shade(cw::channelColor(c, t)), "%s", tune.channelName(c).c_str());
        ImGui::TableNextColumn();
        ImGui::ProgressBar(std::min(1.0f, tune.meter(c)), ImVec2(-1, ImGui::GetTextLineHeight()), "");
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void channelTab(App& app) {
    if (app.player.tune()) {
        moduleTab(app);
        return;
    }
    auto& synth = app.player.synth;
    const cw::Theme t = app.theme();
    const bool fm = synth.settings().engine == cw::Engine::Fm && !synth.sccMode();
    if (fm) app.port = 0;
    ImGui::RadioButton(tr("Port A"), &app.port, 0);
    ImGui::SameLine();
    ImGui::BeginDisabled(fm);
    ImGui::RadioButton(tr("Port B"), &app.port, 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Mute all")))
        for (int i = 0; i < cw::kChannels; ++i) { synth.setMute(i, true); synth.setSolo(i, false); }
    ImGui::SameLine();
    if (ImGui::Button(tr("Unmute all")))
        for (int i = 0; i < cw::kChannels; ++i) { synth.setMute(i, false); synth.setSolo(i, false); }
    ImGui::SameLine();
    if (ImGui::Button(tr("All engines auto")))
        for (int i = 0; i < cw::kChannels; ++i) synth.setChannelEngine(i, -1);
    ImGui::SameLine();
    ImGui::Text(tr("   Voices %d/%d"), synth.activeVoices(), fm ? cw::kFmVoices + 5 : cw::kVoices);

    const bool waves = app.config.waveforms;
    if (!ImGui::BeginTable("channels", waves ? 9 : 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        return;
    ImGui::TableSetupColumn("Ch");
    ImGui::TableSetupColumn(tr("Mute"));
    ImGui::TableSetupColumn(tr("Solo"));
    ImGui::TableSetupColumn(tr("Instrument"), ImGuiTableColumnFlags_WidthFixed, px(125));
    ImGui::TableSetupColumn(tr("Engine"), ImGuiTableColumnFlags_WidthFixed, px(64));
    ImGui::TableSetupColumn(tr("Vol"));
    ImGui::TableSetupColumn(tr("Level"), ImGuiTableColumnFlags_WidthFixed, px(80));
    if (waves) ImGui::TableSetupColumn(tr("Wave"), ImGuiTableColumnFlags_WidthFixed, px(56));
    ImGui::TableSetupColumn(tr("Keys"), ImGuiTableColumnFlags_WidthStretch);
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
            ImGui::Text("Wave %02X%s", c.program, synth.userWaveDefined(c.program) ? "" : tr(" (unset)"));
        else if (const cw::Preset* preset = synth.preset(ch))
            ImGui::TextUnformatted(cw::toUtf8(preset->name).c_str());
        else
            ImGui::TextUnformatted(c.drums ? tr("Drum kit") : cw::programName(c.program));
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

void playlistTab(App& app) {
    auto& list = app.playlist;
    if (ImGui::Button(tr("Add files..."))) showDialog(app, Pick::AddFiles);
    ImGui::SameLine();
    if (ImGui::Button(tr("Add folder..."))) showDialog(app, Pick::AddFolder);
    ImGui::SameLine();
    ImGui::BeginDisabled(list.empty());
    if (ImGui::Button(tr("Save list..."))) showDialog(app, Pick::SaveList);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Clear"))) list.clear();
    ImGui::SameLine();
    ImGui::Checkbox(tr("Shuffle"), &list.shuffle);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(100));
    int repeat = int(list.repeat);
    if (ImGui::Combo("##repeat", &repeat, tr("Play once\0Repeat all\0Repeat one\0"))) list.repeat = cw::Repeat(repeat);
    ImGui::SameLine();
    double& between = app.config.between;
    int mode = between < 0 ? 0 : between == 0 ? 1 : 2;
    ImGui::SetNextItemWidth(px(100));
    if (ImGui::Combo("##between", &mode, tr("Pause\0Gapless\0Crossfade\0"))) between = mode == 0 ? -1 : mode == 1 ? 0 : 4;
    ImGui::SetItemTooltip(tr("What happens between one song and the next"));
    if (mode == 2) {
        int seconds = int(between);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(60));
        if (ImGui::SliderInt("##fade", &seconds, 1, 12, "%d s")) between = seconds;
    }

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
    if (ImGui::Button(tr("Convert all..."))) showDialog(app, Pick::ConvertFolder);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip(tr("Converts every song with the current sound settings into a folder you choose"));

    if (list.empty()) {
        ImGui::TextDisabled(tr("Empty. Add files or a folder, or drop them on the window."));
        return;
    }
    ImGui::BeginChild("songs");
    ImGuiListClipper clipper;
    clipper.Begin(list.size());
    int remove = -1, from = -1, to = -1;
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd && i < list.size(); ++i) {
            ImGui::PushID(i);
            if (ImGui::SmallButton("x")) remove = i;
            ImGui::SameLine();
            if (ImGui::Selectable(baseName(list.files()[i]).c_str(), i == list.current()))
                app.deferred.push_back([&app, i] { playIndex(app, i); });
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload("song", &i, sizeof i);
                ImGui::TextUnformatted(baseName(list.files()[i]).c_str());
                ImGui::EndDragDropSource();
            } else {
                ImGui::SetItemTooltip("%s", list.files()[i].c_str());
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* dropped = ImGui::AcceptDragDropPayload("song")) {
                    from = *static_cast<const int*>(dropped->Data);
                    to = i;
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
        }
    if (remove >= 0) list.remove(remove);
    else if (from >= 0) list.move(from, to);
    ImGui::EndChild();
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
    ImGui::SetNextWindowSize(ImVec2(px(540), px(height)), when);
    sizedFor = uiScale;
}

void helpWindow(App& app) {
    if (!app.showHelp) return;
    sizeDialog(app.helpScale, 420);
    if (ImGui::Begin(tr("Help"), &app.showHelp, ImGuiWindowFlags_NoCollapse)) {
        ImGui::TextWrapped(
            tr("Drop songs, folders, playlists, an .sf2 SoundFont or a .cwpack instrument pack on the window.\n\n"
            "Keyboard\n"
            "  Space            play or pause\n"
            "  Left / Right     back or forward 5 seconds\n"
            "  Up / Down        volume\n"
            "  N / P            next or previous song\n"
            "  S                stop\n"
            "  L                loop\n"
            "  Ctrl+O           open\n"
            "  Ctrl+E           export\n"
            "  B                switch between sounds A and B\n"
            "  F1, Esc          help, close dialogs\n\n"
            "Double-click a Mute box to solo that channel. The Engine column gives a channel its own engine.\n\n"
            "  Ctrl+M           mini player\n"
            "  F11              full screen visualizer\n"
            "  Ctrl+Z, Ctrl+Y   undo and redo a change to the notes\n"
            "  Ctrl+S           save the song, with Shift under another name\n"
            "  Media keys       play, skip and stop, even from another program\n\n"
            "Piano roll: click to seek, mouse wheel to zoom. Tick Edit notes (or New song) to write:\n"
            "  drag on the grid to add, drag a note to move it, its right end to stretch it\n"
            "  right-click or Delete removes, Shift+drag selects, Ctrl+A selects all\n"
            "  Ctrl+C, Ctrl+X, Ctrl+V copy, cut and paste at the play line\n"
            "  drag in the strip below to set how hard notes are played, or draw volume, pan or pitch bend\n"
            "  right-drag in the strip clears a drawn curve\n"
            "  Shift+wheel scrolls up and down\n\n"
            "If audio crackles, choose a larger audio buffer in Settings."));
        ImGui::Separator();
        ImGui::TextWrapped((std::string("ChipWrite ") + CHIPWRITE_VERSION + tr(" - an SCC-style MIDI player. Window and audio by SDL, "
                           "interface by Dear ImGui.")).c_str());
        ImGui::BeginDisabled(app.checking);
        if (ImGui::Button(tr("Check for updates"))) app.deferred.push_back([&app] { checkForUpdates(app, true); });
        ImGui::EndDisabled();
        ImGui::Checkbox(tr("Check when the program starts"), &app.config.checkUpdates);
    }
    ImGui::End();
}

// Sound engine, instrument set and drum set, under the transport controls.
void soundBar(App& app) {
    cw::Settings s = app.player.synth.settings();
    bool changed = false;
    ImGui::BeginDisabled(app.player.tune() != nullptr);  // modules bring their own sounds
    int engine = int(s.engine), set = int(s.instruments), drums = int(s.drums);
    ImGui::SetNextItemWidth(px(165));
    if (ImGui::Combo(tr("Sound engine"), &engine,
                     tr("SCC wavetable\0FM (2 operator)\0Analog (subtractive)\0Phase distortion\0Plucked string\0"
                     "Additive organ\0"))) {
        s.engine = cw::Engine(engine);
        changed = true;
    }
    flow(px(265));
    ImGui::BeginDisabled(engine != 0);
    ImGui::SetNextItemWidth(px(175));
    // The lists have no GBA entry (it shares the SNES one), so later places are one lower.
    const int gbaSet = int(cw::InstrumentSet::Gba), gbaKit = int(cw::DrumSet::Gba);
    if (set > gbaSet) --set;
    if (ImGui::Combo(tr("Instrument set"), &set,
                     tr("Full wavetable\0Pulse\0Bare chip\0Famicom / NES\0Commodore Amiga\0Super Nintendo / GBA\0"
                     "Sega Genesis / Mega Drive\0Game Boy\0Commander X16\0SoundFont (.sf2)\0Triangle\0"
                     "Your drawn wave\0Commodore 64\0PC Engine / TurboGrafx-16\0Sega Master System\0"))) {
        if (set >= gbaSet) ++set;
        s.instruments = cw::InstrumentSet(set);
        const cw::DrumSet kitOf = cw::matchingDrums(s.instruments);
        if (kitOf != cw::DrumSet::Standard || drums >= 2) s.drums = kitOf;
        changed = true;
    }
    ImGui::EndDisabled();
    int kit = int(s.drums) > gbaKit ? int(s.drums) - 1 : int(s.drums);
    flow(px(255));
    ImGui::SetNextItemWidth(px(175));
    if (ImGui::Combo(tr("Drum set"), &kit,
                     tr("Standard\0Noise only\0Famicom / NES\0Commodore Amiga\0Super Nintendo / GBA\0Sega Genesis / Mega Drive\0"
                     "Game Boy\0Commander X16\0Commodore 64\0PC Engine / TurboGrafx-16\0Sega Master System\0"))) {
        s.drums = cw::DrumSet(kit >= gbaKit ? kit + 1 : kit);
        changed = true;
    }
    if (s.instruments == cw::InstrumentSet::SoundFont && s.engine == cw::Engine::Wavetable) {
        if (ImGui::Button(tr("Load SoundFont..."))) showDialog(app, Pick::SoundFont);
        ImGui::SameLine();
        const auto& font = app.player.synth.soundFont();
        ImGui::TextUnformatted(font ? cw::toUtf8(font->name.empty() ? tr("loaded") : font->name).c_str() : tr("none loaded"));
    }
    ImGui::EndDisabled();
    if (changed) app.player.synth.setSettings(s);
    // After the settings above, which would otherwise be put back over the other sound.
    flow(px(60));
    ImGui::BeginDisabled(app.player.tune() != nullptr);
    if (ImGui::Button(app.onB ? "A [B]###ab" : "[A] B###ab")) switchSound(app);
    ImGui::SetItemTooltip("%s", tr("Compare two sounds while a song plays (key: B).\nChoose a sound for A, switch to B and choose another."));
    ImGui::EndDisabled();
}

void soundSettings(App& app, cw::Settings& s, bool& changed) {
    changed |= ImGui::SliderFloat(tr("Detune (cents)"), &s.detuneCents, 0, 20, "%.0f");
    changed |= ImGui::Checkbox(tr("Envelopes"), &s.envelopes);
    changed |= ImGui::Checkbox(tr("Mono output"), &s.mono);
    ImGui::BeginDisabled(cw::hardware(s.instruments).main == 0 || s.engine != cw::Engine::Wavetable);
    changed |= ImGui::Checkbox(tr("Hardware note limits"), &s.hardwareLimits);
    ImGui::SetItemTooltip("%s", tr("Plays only as many notes at once as the real machine could.\nChords that do not fit become fast arpeggios."));
    ImGui::EndDisabled();
    bool filter = s.lowpassHz > 0;
    if (ImGui::Checkbox(tr("Low-pass filter"), &filter)) { s.lowpassHz = filter ? 8000.0f : 0.0f; changed = true; }
    if (filter)
        changed |= ImGui::SliderFloat(tr("Cut-off (Hz)"), &s.lowpassHz, 100, app.player.synth.sampleRate() / 2.0f, "%.0f",
                                      ImGuiSliderFlags_Logarithmic);
    ImGui::SeparatorText(tr("Effects"));
    changed |= ImGui::SliderFloat(tr("Reverb"), &s.reverb, 0, 2, "%.2f");
    changed |= ImGui::SliderFloat(tr("Chorus"), &s.chorus, 0, 2, "%.2f");
    ImGui::TextDisabled(tr("These scale the amounts set in the MIDI file."));
}

void engineSettings(cw::Settings& s, bool& changed) {
    cw::EngineParams& p = s.params;
    ImGui::SeparatorText("Analog");
    changed |= ImGui::SliderFloat(tr("Filter cut-off"), &p.cutoff, 0.25f, 4, "%.2fx", ImGuiSliderFlags_Logarithmic);
    changed |= ImGui::SliderFloat(tr("Resonance"), &p.resonance, 0, 1, "%.2f");
    ImGui::SeparatorText(tr("Plucked string"));
    changed |= ImGui::SliderFloat(tr("Brightness"), &p.brightness, 0, 1, "%.2f");
    changed |= ImGui::SliderFloat(tr("Ring time"), &p.ring, 0.25f, 4, "%.2fx", ImGuiSliderFlags_Logarithmic);
    ImGui::SeparatorText(tr("Phase distortion"));
    changed |= ImGui::SliderFloat(tr("Depth"), &p.depth, 0, 1.5f, "%.2f");
    ImGui::SeparatorText(tr("Additive organ"));
    changed |= ImGui::Checkbox(tr("Use these drawbars for every instrument"), &p.customDrawbars);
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
    const cw::Skin* skin = app.skin();
    if (ImGui::BeginCombo(tr("Skin"), skin ? skin->name.c_str() : tr("No skin"))) {
        if (ImGui::Selectable(tr("No skin"), !skin)) {
            app.config.skin.clear();
            app.restyle = true;
        }
        for (const auto& s : app.skins)
            if (ImGui::Selectable(s.name.c_str(), &s == skin)) {
                app.config.skin = s.name;
                app.restyle = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::Button(tr("Open skins folder"))) app.deferred.push_back([&app] { openSkinsFolder(app); });
    ImGui::SameLine();
    if (ImGui::Button(tr("Reload skins"))) app.deferred.push_back([&app] { loadSkins(app); });
    ImGui::Separator();
    ImGui::BeginDisabled(app.skin() != nullptr);  // a skin brings its own colours
    const cw::Theme current = app.theme();
    if (ImGui::BeginCombo(tr("Theme"), current.name)) {
        for (int i = 0; i <= cw::kThemeCount; ++i) {
            const char* name = i < cw::kThemeCount ? cw::builtinTheme(i).name : tr("Custom");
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
            if (ImGui::ColorEdit3(translate(kNames[i], kNames[i]), rgb, ImGuiColorEditFlags_NoInputs)) {
                app.config.colors[i] = uint32_t(rgb[0] * 255 + 0.5f) << 16 | uint32_t(rgb[1] * 255 + 0.5f) << 8 |
                                       uint32_t(rgb[2] * 255 + 0.5f);
                app.restyle = true;
            }
        }
    } else if (ImGui::Button(tr("Copy into Custom"))) {
        app.config.colors = {current.background, current.panel, current.accent,
                             current.text,       current.meter, current.wave};
        app.config.theme = cw::kThemeCount;
        app.restyle = true;
    }
    ImGui::EndDisabled();
    ImGui::Separator();
    ImGui::Checkbox(tr("Show waveforms"), &app.config.waveforms);
    ImGui::SliderInt(tr("Redraws per second"), &app.config.frameRate, 10, 60);
}

void inputSettings(App& app) {
    const std::string open = app.midi.name();
    if (ImGui::BeginCombo(tr("MIDI keyboard"), open.empty() ? tr("None") : open.c_str())) {
        if (ImGui::Selectable(tr("None"), open.empty())) app.deferred.push_back([&app] { setMidiDevice(app, ""); });
        for (const auto& name : cw::MidiInput::devices())
            if (ImGui::Selectable(name.c_str(), name == open))
                app.deferred.push_back([&app, name] { setMidiDevice(app, name); });
        ImGui::EndCombo();
    }
    if (ImGui::BeginCombo(tr("Instrument"), cw::programName(app.config.liveProgram))) {
        for (int i = 0; i < 128; ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable(cw::programName(i), i == app.config.liveProgram))
                app.deferred.push_back([&app, i] { setLiveProgram(app, i); });
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::TextWrapped(tr("The keyboard plays over the song, using the sound engine and instrument set you chose."));
    ImGui::SeparatorText(tr("Recording"));
    ImGui::Checkbox(tr("Metronome"), &app.config.metronome);
    ImGui::SetItemTooltip(tr("Clicks on every beat of a MIDI song, and while recording. It is never exported."));
    ImGui::SliderInt(tr("Tempo (BPM)"), &app.config.recordBpm, 40, 240);
    ImGui::Combo(tr("Snap to the beat"), &app.config.recordSnap,
                 tr("Keep the timing as played\0Beat\0Half beat\0Quarter beat\0Eighth of a beat\0"));
    bool recording, pending;
    {
        std::lock_guard<std::mutex> g(app.liveLock);
        recording = app.recording;
        pending = !app.recording && !app.take.empty();
    }
    if (recording) {
        if (ImGui::Button(tr("Stop recording"))) app.deferred.push_back([&app] { stopRecording(app); });
    } else {
        ImGui::BeginDisabled(open.empty());
        if (ImGui::Button(tr("Record"))) app.deferred.push_back([&app] { startRecording(app); });
        ImGui::EndDisabled();
    }
    if (pending) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Save last take..."))) showDialog(app, Pick::SaveTake);
    }
}

void audioSettings(App& app, cw::Settings& s, bool& changed) {
    ImGui::SliderFloat(tr("Playback volume"), &app.config.volume, 0, 1, "%.2f");
    static const int rates[] = {44100, 48000, 96000};
    static const int buffers[] = {0, 256, 512, 1024, 2048, 4096};
    if (ImGui::BeginCombo(tr("Sample rate"), std::to_string(app.config.sampleRate).c_str())) {
        for (int r : rates)
            if (ImGui::Selectable(std::to_string(r).c_str(), r == app.config.sampleRate)) app.config.sampleRate = r;
        ImGui::EndCombo();
    }
    auto bufferName = [](int n) { return n ? std::to_string(n) + tr(" samples") : std::string(tr("Automatic")); };
    if (ImGui::BeginCombo(tr("Audio buffer"), bufferName(app.config.bufferFrames).c_str())) {
        for (int n : buffers)
            if (ImGui::Selectable(bufferName(n).c_str(), n == app.config.bufferFrames)) app.config.bufferFrames = n;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled(tr("Sample rate and buffer apply at the next start."));
    ImGui::SliderInt(tr("Length of console rips"), &app.config.ripSeconds, 30, 600, tr("%d s"));
    ImGui::SetItemTooltip(tr("For NSF, GBS and SPC files that do not say how long a song is. Applies from the next song."));
    ImGui::Separator();
    if (ImGui::Button(tr("Restore all settings to defaults"))) {
        cw::Config fresh;
        fresh.soundFont = app.config.soundFont;  // files you chose are not settings
        fresh.recent = app.config.recent;
        fresh.midiDevice = app.config.midiDevice;
        fresh.songPresets = app.config.songPresets;
        fresh.trackLengths = app.config.trackLengths;
        app.config = fresh;
        s = fresh.synth;
        changed = true;
        app.restyle = true;
        app.player.loop = false;
        app.player.speed = 1;
        app.hasStash = false;  // what came before a song's own preset was reset too
        app.onB = app.hasOther = false;
        setLanguage(fresh.language);
        for (int i = 0; i < cw::kChannels; ++i) app.player.synth.setChannelEngine(i, -1);
    }
}

void mixSettings(cw::Settings& s, bool& changed) {
    changed |= ImGui::SliderInt(tr("Transpose"), &s.transpose, -12, 12, tr("%+d semitones"));
    changed |= ImGui::Checkbox(tr("Level out loudness between songs"), &s.normalize);
    ImGui::SeparatorText(tr("Equalizer (dB)"));
    static const char* const kNames[] = {"80", "250", "1k", "4k", "12k"};
    for (int i = 0; i < cw::kBands; ++i) {
        ImGui::PushID(i);
        if (i) ImGui::SameLine();
        ImGui::BeginGroup();
        changed |= ImGui::VSliderFloat("##band", ImVec2(px(44), px(120)), &s.eq[i], -12, 12, "%+.0f");
        ImGui::TextUnformatted(kNames[i]);
        ImGui::EndGroup();
        ImGui::PopID();
    }
    if (ImGui::Button(tr("Flat"))) { s.eq = {}; changed = true; }
}

void presetSettings(App& app) {
    const std::string folder = presetFolder(app);
    ImGui::TextWrapped(tr("A preset keeps the sound: engine, instruments, effects, equalizer, key, tempo and "
                       "the engine of each channel."));
    ImGui::SetNextItemWidth(px(220));
    ImGui::InputTextWithHint("##name", tr("Preset name"), app.presetText, sizeof app.presetText);
    ImGui::SameLine();
    const std::string name = cw::presetName(app.presetText);
    ImGui::BeginDisabled(name.empty());
    if (ImGui::Button(tr("Save current sound")))
        app.say(cw::savePreset(folder, name, currentSound(app)) ? tr("Saved preset ") + name : tr("Could not save the preset"));
    ImGui::EndDisabled();

    auto& links = app.config.songPresets;
    const std::string suffix = "|" + app.songPath;
    std::string linked;
    for (const auto& entry : links)
        if (entry.size() > suffix.size() && entry.compare(entry.size() - suffix.size(), suffix.size(), suffix) == 0)
            linked = entry.substr(0, entry.size() - suffix.size());
    auto unlink = [&] {
        links.erase(std::remove_if(links.begin(), links.end(), [&](const std::string& e) {
            return e.find('|') != std::string::npos && e.substr(e.find('|')) == suffix;
        }), links.end());
    };
    ImGui::Separator();
    const auto names = cw::listPresets(folder);
    if (names.empty()) ImGui::TextDisabled(tr("No presets yet."));
    for (const auto& preset : names) {
        ImGui::PushID(preset.c_str());
        if (ImGui::Button(tr("Load"))) {
            cw::SoundPreset sound;
            if (cw::loadPreset(folder, preset, sound)) applySound(app, sound);
        }
        ImGui::SameLine();
        bool forSong = linked == preset;
        ImGui::BeginDisabled(app.songPath.empty());
        if (ImGui::Checkbox(tr("This song"), &forSong)) {
            unlink();
            if (forSong) links.push_back(preset + suffix);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Delete"))) cw::deletePreset(folder, preset);
        ImGui::SameLine();
        ImGui::TextUnformatted(preset.c_str());
        ImGui::PopID();
    }
}

void systemSettings(App& app) {
    if (ImGui::Combo(tr("Language"), &app.config.language, "Auto\0English\0日本語\0")) setLanguage(app.config.language);
    ImGui::Checkbox(tr("Media keys work from other programs"), &app.config.mediaKeys);
    ImGui::Checkbox(tr("Check for updates at startup"), &app.config.checkUpdates);
#ifdef _WIN32
    ImGui::SeparatorText(tr("MIDI files"));
    if (!shell::fileTypesRegistered()) {
        if (ImGui::Button(tr("Add ChipWrite to \"Open with\"")))
            app.say(shell::registerFileTypes() ? tr("Added to \"Open with\" for MIDI files") : tr("Could not add it"));
    } else {
        if (ImGui::Button(tr("Remove from \"Open with\""))) {
            shell::unregisterFileTypes();
            app.say(tr("Removed from \"Open with\""));
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Choose default apps..."))) shell::openDefaultApps();
    }
    ImGui::TextWrapped(tr("Windows lets only you pick the default app. After adding, right-click a MIDI file, "
                       "choose Open with, then Always. Add again if you move the program."));
#endif
}

// Asks before edited notes are thrown away.
void discardDialog(App& app) {
    if (!app.afterDiscard) return;
    if (!ImGui::IsPopupOpen(tr("Unsaved notes"))) ImGui::OpenPopup(tr("Unsaved notes"));
    if (!ImGui::BeginPopupModal(tr("Unsaved notes"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(tr("The notes you edited have not been saved."));
    if (ImGui::Button(canSaveNow(app) ? tr("Save") : tr("Save as..."))) {
        saveNow(app);
        app.afterDiscard = nullptr;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Discard"))) {
        app.dirty = false;
        app.deferred.push_back(std::move(app.afterDiscard));
        app.afterDiscard = nullptr;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"))) {
        app.afterDiscard = nullptr;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void miniPlayer(App& app) {
    auto& p = app.player;
    const std::string title = app.songPath.empty() ? tr("No song") : baseName(app.songPath);
    ImGui::TextUnformatted(title.c_str());
    if (ImGui::Button("|<")) app.deferred.push_back([&app] { skip(app, -1); });
    ImGui::SameLine();
    if (ImGui::Button(p.playing() ? tr("Pause") : tr("Play"), ImVec2(px(60), 0))) {
        if (p.playing()) p.pause();
        else if (p.song()) p.play();
        else app.deferred.push_back([&app] { skip(app, 1); });
    }
    ImGui::SameLine();
    if (ImGui::Button(">|")) app.deferred.push_back([&app] { skip(app, 1); });
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(110));
    ImGui::SliderFloat("##volume", &app.config.volume, 0, 1, tr("vol %.2f"));
    ImGui::SameLine();
    ImGui::Text("%s / %s", clockText(p.position()).c_str(), clockText(p.duration()).c_str());
    ImGui::SameLine();
    if (ImGui::Button(tr("Full"))) app.deferred.push_back([&app] { setMini(app, false); });
    float position = float(p.position());
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##position", &position, 0, float(std::max(p.duration(), 0.001)), "",
                           ImGuiSliderFlags_AlwaysClamp))
        p.seek(position);
}

void settingsWindow(App& app) {
    if (!app.showSettings) return;
    sizeDialog(app.settingsScale, 440);
    if (ImGui::Begin(tr("Settings"), &app.showSettings, ImGuiWindowFlags_NoCollapse)) {
        cw::Settings s = app.player.synth.settings();
        bool changed = false;
        if (ImGui::BeginTabBar("settings")) {
            if (ImGui::BeginTabItem(tr("Sound"), nullptr, app.startSettingsTab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) { soundSettings(app, s, changed); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Engine controls"), nullptr, app.startSettingsTab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) { engineSettings(s, changed); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Mix"), nullptr, app.startSettingsTab == 5 ? ImGuiTabItemFlags_SetSelected : 0)) { mixSettings(s, changed); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Presets"), nullptr, app.startSettingsTab == 6 ? ImGuiTabItemFlags_SetSelected : 0)) {  // only one tab draws, so no slider changes are pending
                presetSettings(app);
                s = app.player.synth.settings();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(tr("System"), nullptr, app.startSettingsTab == 7 ? ImGuiTabItemFlags_SetSelected : 0)) { systemSettings(app); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Look"), nullptr, app.startSettingsTab == 2 ? ImGuiTabItemFlags_SetSelected : 0)) { displaySettings(app); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Keyboard"), nullptr, app.startSettingsTab == 3 ? ImGuiTabItemFlags_SetSelected : 0)) { inputSettings(app); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(tr("Audio"), nullptr, app.startSettingsTab == 4 ? ImGuiTabItemFlags_SetSelected : 0)) { audioSettings(app, s, changed); ImGui::EndTabItem(); }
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
    if (app.mini && !app.restyle) return;  // the small window keeps the size of its text
    float scale = std::min(float(width) / kBaseWidth, float(height) / kBaseHeight);
    scale = std::clamp(std::round(scale * 20) / 20, 0.75f, 6.0f);  // steps avoid constant font rebuilds
    if (app.mini) scale = uiScale;
    if (scale == uiScale && !app.restyle) return;
    uiScale = scale;
    app.restyle = false;
    ImGuiStyle style;  // start from unscaled sizes, so rounding never accumulates
    themeColors(style, app.theme());
    if (const cw::Skin* skin = app.skin()) skinStyle(style, *skin);
    style.FontSizeBase = ImGui::GetStyle().FontSizeBase;
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    ImGui::GetStyle() = style;
}

// Tells of a newer version, installs it, and offers to restart. Waits while
// something else is being asked, a take is recorded, or the window is too small for it.
void updateDialog(App& app) {
    using Updating = App::Updating;
    const char* title = tr("Update");
    if (app.updating == Updating::None) return;
    if (!ImGui::IsPopupOpen(title)) {
        if (app.recording || app.afterDiscard || app.restart ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
    cw::Release release;
    std::string error;
    {
        std::lock_guard<std::mutex> g(app.statusLock);
        release = app.update;
        error = app.updateError;
    }
    const float width = std::min(px(460), ImGui::GetMainViewport()->WorkSize.x - px(40));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    const Updating state = app.updating;
    bool close = false;
    if (state == Updating::Found) {
        ImGui::TextUnformatted((tr("A new version of ChipWrite is available: ") + release.version).c_str());
        ImGui::TextDisabled("%s%s", tr("You have "), CHIPWRITE_VERSION);
        if (!release.notes.empty()) {
            const float height = std::min(px(220), ImGui::GetMainViewport()->WorkSize.y * 0.45f);
            ImGui::BeginChild("notes", ImVec2(width, height), ImGuiChildFlags_Borders);
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(release.notes.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
        }
        if (release.file.empty()) {
            if (ImGui::Button(tr("Open the download page"))) {
                SDL_OpenURL(release.page.c_str());
                close = true;
            }
        } else {
            if (ImGui::Button(tr("Update now"))) app.deferred.push_back([&app] { installUpdate(app); });
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Later"))) close = true;
        ImGui::SameLine();
        if (ImGui::Button(tr("Skip this version"))) {
            app.config.skipVersion = release.version;
            std::lock_guard<std::mutex> g(app.statusLock);
            app.update = {};
            close = true;
        }
    } else if (state == Updating::Working) {
        ImGui::TextUnformatted((tr("Installing version ") + release.version).c_str());
        ImGui::ProgressBar(app.updateProgress, ImVec2(width, 0));
        if (ImGui::Button(tr("Cancel"))) app.stopUpdate = true;
    } else if (state == Updating::Installed) {
        ImGui::TextUnformatted((tr("Installed. ChipWrite has to restart to use version ") + release.version).c_str());
        if (app.working) ImGui::TextDisabled("%s", tr("An export is still running."));
        ImGui::BeginDisabled(app.working);
        if (ImGui::Button(tr("Restart now"))) {
            auto leave = [&app] { app.restart = app.quit = true; };
            if (app.dirty) app.afterDiscard = leave;
            else app.deferred.push_back(leave);
            close = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Later"))) close = true;
        if (close) {
            std::lock_guard<std::mutex> g(app.statusLock);
            app.update = {};
        }
    } else {
        ImGui::TextUnformatted((tr("The update could not be installed: ") + error).c_str());
        if (ImGui::Button(tr("Open the download page"))) {
            SDL_OpenURL(release.page.c_str());
            close = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Close"))) close = true;
    }
    if (close) app.updating = Updating::None;
    if (app.updating == Updating::None) ImGui::CloseCurrentPopup();
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

void drawFrame(App& app) {
    std::lock_guard<std::mutex> g(app.lock);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->WorkPos);
    ImGui::SetNextWindowSize(view->WorkSize);
    drawSkinBackdrop(app);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus |
                                      (app.skin() ? ImGuiWindowFlags_NoBackground : 0));
    shortcuts(app);
    if (app.mini) {
        miniPlayer(app);
        ImGui::End();
        discardDialog(app);
        return;
    }
    if (app.fullscreen) {
        fullscreenView(app);
        ImGui::End();
        discardDialog(app);
        return;
    }
    drawSkinBanner(app);
    transport(app);
    soundBar(app);
    drawScope(app);
    const float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginTabBar("views")) {
        int index = 0;
        auto tab = [&](const char* name, auto&& body) {
            const bool wanted = app.openVisuals && std::string(name) == tr("Visuals");
            if (wanted) app.openVisuals = false;
            const ImGuiTabItemFlags flags = app.startTab == index++ || wanted ? ImGuiTabItemFlags_SetSelected : 0;
            if (!ImGui::BeginTabItem(name, nullptr, flags)) return;
            ImGui::BeginChild("body", ImVec2(0, -footer));
            body(app);
            ImGui::EndChild();
            ImGui::EndTabItem();
        };
        tab(tr("Channels"), channelTab);
        tab(tr("Piano roll"), rollTab);
        tab(tr("Playlist"), playlistTab);
        tab(tr("Library"), libraryTab);
        tab(tr("Wave editor"), waveTab);
        tab(tr("Instruments"), designerTab);
        tab(tr("Visuals"), visualsTab);
        if (app.player.song() && !app.player.song()->lyrics.empty()) tab(tr("Lyrics"), lyricsTab);
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    {
        std::lock_guard<std::mutex> s(app.statusLock);
        if (!app.update.version.empty()) {
            if (ImGui::SmallButton((tr("Get version ") + app.update.version).c_str()))
                app.updating = App::Updating::Found;
            ImGui::SameLine();
        }
        ImGui::TextUnformatted(app.status.c_str());
    }
    ImGui::End();
    settingsWindow(app);
    helpWindow(app);
    discardDialog(app);
    updateDialog(app);
}
