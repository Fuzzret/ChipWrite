// Drawing waveforms and designing instruments.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "app.hpp"
#include "imgui.h"

namespace {

ImU32 ink(uint32_t rgb, int alpha = 255) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, alpha); }

constexpr int kPreviewChannel = 15;

void preview(App& app, int program, bool on) {
    std::lock_guard<std::mutex> g(app.liveLock);
    if (on) app.liveEvents.push_back(uint32_t(0xC0 | kPreviewChannel) | uint32_t(program) << 8);
    app.liveEvents.push_back(uint32_t((on ? 0x90 : 0x80) | kPreviewChannel) | 60u << 8 | 100u << 16);
    if (!on)  // the keyboard's own instrument comes back
        app.liveEvents.push_back(uint32_t(0xC0 | kPreviewChannel) | uint32_t(app.config.liveProgram) << 8);
}

// Saves at once, so there is never anything to lose.
void usePack(App& app, std::shared_ptr<const cw::InstrumentPack> pack, bool save) {
    cw::Settings s = app.player.synth.settings();
    s.pack = std::move(pack);
    app.player.synth.setSettings(s);
    if (save && s.pack && !cw::savePack(*s.pack, packFile(app, s.pack->name))) app.say(tr("Could not save the pack"));
}

void packBar(App& app) {
    const auto pack = app.player.synth.settings().pack;
    ImGui::SetNextItemWidth(px(180));
    if (ImGui::BeginCombo("##pack", pack ? pack->name.c_str() : tr("No pack"))) {
        if (ImGui::Selectable(tr("No pack"), !pack)) usePack(app, nullptr, false);
        for (const auto& name : listPacks(app))
            if (ImGui::Selectable(name.c_str(), pack && pack->name == name))
                if (auto loaded = cw::loadPack(packFile(app, name))) usePack(app, loaded, false);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(150));
    ImGui::InputTextWithHint("##packname", tr("New pack name"), app.packText, sizeof app.packText);
    ImGui::SameLine();
    const std::string name = cw::presetName(app.packText);
    ImGui::BeginDisabled(name.empty());
    if (ImGui::Button(tr("Create"))) {
        auto made = cw::loadPack(packFile(app, name));  // never overwrites one
        if (!made) {
            made = std::make_shared<cw::InstrumentPack>();
            made->name = name;
            usePack(app, made, true);
        } else {
            usePack(app, made, false);
        }
        app.packText[0] = 0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Import..."))) showDialog(app, Pick::ImportPack);
    ImGui::SameLine();
    ImGui::BeginDisabled(!pack);
    if (ImGui::Button(tr("Export..."))) showDialog(app, Pick::ExportPack);
    ImGui::EndDisabled();
}

bool shapeButtons(cw::Wave& wave) {
    bool changed = false;
    auto shape = [&](const char* name, auto at) {
        if (ImGui::Button(name)) {
            for (int i = 0; i < 32; ++i)
                wave[i] = int8_t(std::lround(std::clamp(double(at(i / 32.0)), -1.0, 1.0) * 127));
            changed = true;
        }
        ImGui::SameLine();
    };
    shape(tr("Sine"), [](double x) { return std::sin(x * 6.283185307); });
    shape(tr("Square"), [](double x) { return x < 0.5 ? 1.0 : -1.0; });
    shape(tr("Pulse"), [](double x) { return x < 0.25 ? 1.0 : -0.6; });
    shape(tr("Triangle"), [](double x) { return x < 0.5 ? 4 * x - 1 : 3 - 4 * x; });
    shape(tr("Saw"), [](double x) { return 1 - 2 * x; });
    shape(tr("Random"), [](double) { return std::rand() / double(RAND_MAX) * 2 - 1; });
    if (ImGui::Button(tr("Smooth"))) {
        const cw::Wave old = wave;
        for (int i = 0; i < 32; ++i) wave[i] = int8_t((old[(i + 31) % 32] + 2 * old[i] + old[(i + 1) % 32]) / 4);
        changed = true;
    }
    return changed;
}

// Draw a waveform with the mouse.
bool waveCanvas(const App& app, cw::Wave& wave, ImVec2 size) {
    const cw::Theme t = app.theme();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("draw", size);
    const float step = size.x / 32, middle = origin.y + size.y / 2;
    bool changed = false;
    if (ImGui::IsItemActive()) {  // fill the columns passed since the last frame, too
        const ImVec2 mouse = ImGui::GetIO().MousePos, delta = ImGui::GetIO().MouseDelta;
        const float fromX = mouse.x - delta.x, fromY = mouse.y - delta.y;
        const int moves = 1 + int(std::abs(delta.x) / step * 2);
        for (int m = 0; m <= moves; ++m) {
            const float x = fromX + delta.x * m / moves, y = fromY + delta.y * m / moves;
            const int i = std::clamp(int((x - origin.x) / step), 0, 31);
            const int8_t v = int8_t(std::lround(std::clamp((middle - y) / (size.y / 2), -1.0f, 1.0f) * 127));
            changed |= v != wave[i];
            wave[i] = v;
        }
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                        ink(cw::mix(t.background, t.text, 0.06f)));
    for (int i = 0; i < 32; ++i) {
        const float top = middle - wave[i] / 127.0f * (size.y / 2);
        const float x = origin.x + i * step;
        draw->AddRectFilled(ImVec2(x + 1, std::min(top, middle)), ImVec2(x + step - 1, std::max(top, middle)),
                            ink(t.wave, 90));
        draw->AddLine(ImVec2(x, top), ImVec2(x + step, top), ink(t.wave), px(2));
    }
    draw->AddLine(ImVec2(origin.x, middle), ImVec2(origin.x + size.x, middle), ink(t.text, 60));
    return changed;
}

ImVec2 canvasSize() {
    return ImVec2(std::max(px(160), ImGui::GetContentRegionAvail().x),
                  std::max(px(120), ImGui::GetContentRegionAvail().y));
}

}  // namespace

std::string packFile(const App& app, const std::string& name) { return app.dataDir + "packs/" + name + ".cwpack"; }

std::vector<std::string> listPacks(const App& app) { return cw::listFiles(app.dataDir + "packs", ".cwpack"); }

void waveTab(App& app) {
    auto& synth = app.player.synth;
    cw::Settings s = synth.settings();
    bool changed = shapeButtons(s.custom);
    const bool active = s.engine == cw::Engine::Wavetable && s.instruments == cw::InstrumentSet::Custom;
    if (active) {
        ImGui::TextDisabled(tr("Playing your wave. Choose another instrument set in Settings to stop."));
    } else if (ImGui::Button(tr("Play songs with this wave"))) {
        s.engine = cw::Engine::Wavetable;
        s.instruments = cw::InstrumentSet::Custom;
        changed = true;
    }
    changed |= waveCanvas(app, s.custom, canvasSize());
    if (changed) synth.setSettings(s);
}

void designerTab(App& app) {
    packBar(app);
    const auto pack = app.player.synth.settings().pack;
    if (app.previewing >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        preview(app, app.previewing, false);
        app.previewing = -1;
    }
    if (!pack) {
        ImGui::TextWrapped(tr("An instrument pack replaces any of the 128 MIDI instruments with your own. "
                           "Create a pack, or import one somebody gave you."));
        return;
    }

    const int program = app.designProgram;
    char label[64];
    ImGui::SetNextItemWidth(px(230));
    std::snprintf(label, sizeof label, "%3d %s%s", program + 1, cw::programName(program),
                  pack->find(program) ? " *" : "");
    if (ImGui::BeginCombo("##program", label)) {
        for (int i = 0; i < 128; ++i) {
            std::snprintf(label, sizeof label, "%3d %s%s", i + 1, cw::programName(i), pack->find(i) ? " *" : "");
            if (ImGui::Selectable(label, i == program)) app.designProgram = i;
        }
        ImGui::EndCombo();
    }
    if (!pack->find(program)) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Design this instrument"))) {
            auto copy = std::make_shared<cw::InstrumentPack>(*pack);
            copy->instruments[program] = cw::instrumentFrom(program);
            usePack(app, copy, true);
        }
        ImGui::TextDisabled(tr("Still the built-in sound. * marks the ones this pack replaces."));
        return;
    }
    ImGui::SameLine();
    ImGui::Button(tr("Hold to hear"));
    if (ImGui::IsItemActivated()) {
        app.previewing = program;
        preview(app, program, true);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Use built-in again"))) {
        auto copy = std::make_shared<cw::InstrumentPack>(*pack);
        copy->instruments.erase(program);
        usePack(app, copy, true);
        return;
    }

    cw::UserInstrument u = *pack->find(program);
    bool changed = false, finished = false;
    auto slider = [&](const char* name, float& value, float low, float high, const char* format,
                      ImGuiSliderFlags flags = 0) {
        ImGui::SetNextItemWidth(px(150));
        changed |= ImGui::SliderFloat(name, &value, low, high, format, flags | ImGuiSliderFlags_AlwaysClamp);
        finished |= ImGui::IsItemDeactivatedAfterEdit();
    };
    if (ImGui::BeginTable("controls", 2)) {
        ImGui::TableNextColumn();
        slider(tr("Attack"), u.attack, 0.001f, 2, "%.3f s", ImGuiSliderFlags_Logarithmic);
        slider(tr("Decay"), u.decay, 0.01f, 4, "%.2f s", ImGuiSliderFlags_Logarithmic);
        slider(tr("Sustain"), u.sustain, 0, 1, "%.2f");
        slider(tr("Release"), u.release, 0.005f, 2, "%.3f s", ImGuiSliderFlags_Logarithmic);
        ImGui::SetNextItemWidth(px(150));
        changed |= ImGui::SliderInt(tr("Octave"), &u.octave, -3, 3, "%+d", ImGuiSliderFlags_AlwaysClamp);
        finished |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::TableNextColumn();
        slider(tr("Vibrato"), u.vibrato, 0, 2, tr("%.2f semi"));
        slider(tr("Speed"), u.vibratoRate, 0.5f, 15, "%.1f Hz");
        slider(tr("Delay"), u.vibratoDelay, 0, 2, "%.2f s");
        ImGui::SetNextItemWidth(px(150));
        changed |= ImGui::SliderInt(tr("Arp notes"), &u.arpLength, 0, cw::kArpSteps, u.arpLength > 1 ? "%d" : tr("off"),
                                    ImGuiSliderFlags_AlwaysClamp);
        finished |= ImGui::IsItemDeactivatedAfterEdit();
        slider(tr("Arp speed"), u.arpRate, 2, 60, "%.0f /s");
        ImGui::EndTable();
    }
    for (int i = 0; i < u.arpLength && u.arpLength > 1; ++i) {
        ImGui::PushID(i);
        if (i) ImGui::SameLine();
        ImGui::VSliderInt("##step", ImVec2(px(30), px(70)), &u.arp[i], -12, 24, "%d");
        changed |= ImGui::IsItemEdited();
        finished |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::PopID();
    }
    if (shapeButtons(u.wave)) changed = finished = true;
    changed |= waveCanvas(app, u.wave, canvasSize());
    finished |= ImGui::IsItemDeactivated();

    if (changed || finished) {
        auto copy = std::make_shared<cw::InstrumentPack>(*app.player.synth.settings().pack);
        copy->instruments[program] = u;
        usePack(app, copy, finished);
    }
}
