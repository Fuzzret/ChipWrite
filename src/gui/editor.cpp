// The piano roll, and writing songs in it.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include "app.hpp"
#include "imgui.h"

namespace {

ImU32 ink(uint32_t rgb, int alpha = 255) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, alpha); }

bool blackKey(int key) {
    const int n = key % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

// Seconds between grid lines at `time`; 0 when snapping is off.
double gridStep(const App& app, double time) {
    if (!app.snap) return 0;
    double bpm = 120;
    for (const auto& t : app.player.song()->tempos) {
        if (t.time > time + 1e-6) break;
        bpm = t.bpm;
    }
    return 60.0 / bpm / (app.snap == 1 ? 1 : app.snap == 2 ? 2 : 4);
}

// To the nearest grid line, counted from the last tempo change.
double snapped(const App& app, double time) {
    const double step = gridStep(app, time);
    if (step <= 0) return time;
    double from = 0;
    for (const auto& t : app.player.song()->tempos) {
        if (t.time > time) break;
        from = t.time;
    }
    return from + std::round((time - from) / step) * step;
}

void noteRange(const App& app, int& low, int& span) {
    int bottom = 127, top = 0;
    for (const auto& n : app.notes)
        if (n.channel % 16 != cw::kDrumChannel) { bottom = std::min<int>(bottom, n.key); top = std::max<int>(top, n.key); }
    if (bottom > top) { bottom = 48; top = 72; }
    span = std::clamp(top - bottom + 5, 36, 128);
    low = std::clamp((bottom + top) / 2 - span / 2, 0, 128 - span);
}

bool anySelected(const App& app) {
    return std::any_of(app.notes.begin(), app.notes.end(), [](const cw::Note& n) { return n.selected; });
}

void unselect(App& app) {
    for (auto& n : app.notes) n.selected = false;
}

void copySelection(App& app) {
    if (!anySelected(app)) return;
    app.clipboard.clear();
    float first = 1e30f;
    for (const auto& n : app.notes)
        if (n.selected) first = std::min(first, n.start);
    for (cw::Note n : app.notes)
        if (n.selected) {
            n.start -= first;
            n.end -= first;
            app.clipboard.push_back(n);
        }
    app.say(tr("Copied ") + std::to_string(app.clipboard.size()) + tr(" notes"));
}

void deleteSelection(App& app) {
    if (!anySelected(app)) return;
    pushUndo(app);
    std::erase_if(app.notes, [](const cw::Note& n) { return n.selected; });
    app.dragNote = -1;
    commitNotes(app);
}

// At the play line. Notes copied from one channel go to the channel being edited.
void paste(App& app) {
    if (app.clipboard.empty()) return;
    pushUndo(app);
    unselect(app);
    const bool one = std::all_of(app.clipboard.begin(), app.clipboard.end(), [&](const cw::Note& n) {
        return n.channel == app.clipboard.front().channel;
    });
    const float at = float(std::max(0.0, snapped(app, app.player.position())));
    float end = at;
    for (cw::Note n : app.clipboard) {
        n.start += at;
        n.end += at;
        if (one) n.channel = uint8_t(app.editChannel);
        end = std::max(end, n.end);
        app.notes.push_back(n);
    }
    commitNotes(app);
    app.player.seek(end);  // so pasting again follows on
}

void editKeys(App& app) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || app.dragNote >= 0) return;
    auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (pressed(ImGuiKey_Delete) || pressed(ImGuiKey_Backspace)) deleteSelection(app);
    if (!io.KeyCtrl) return;
    if (pressed(ImGuiKey_C)) copySelection(app);
    if (pressed(ImGuiKey_X)) { copySelection(app); deleteSelection(app); }
    if (pressed(ImGuiKey_V)) paste(app);
    if (pressed(ImGuiKey_A))
        for (auto& n : app.notes) n.selected = n.channel == app.editChannel;
}

std::string channelLabel(int channel) {
    return tr("Ch ") + std::to_string(channel + 1) + (channel % 16 == cw::kDrumChannel ? tr(" drums") : "");
}

void songBar(App& app) {
    auto& p = app.player;
    if (ImGui::Button(tr("New song"))) app.deferred.push_back([&app] { startNewSong(app); });
    if (!p.song() || p.song()->module) return;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Edit notes"), &app.editing) && app.editing) {
        noteRange(app, app.rollLow, app.rollSpan);
        p.pause();
    }
    if (!app.editing) {
        unselect(app);
        ImGui::SameLine();
        ImGui::TextDisabled(tr("Click to seek, wheel to zoom"));
        return;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(90));
    if (ImGui::BeginCombo("##channel", channelLabel(app.editChannel).c_str())) {
        for (int i = 0; i < cw::kChannels; ++i)
            if (ImGui::Selectable(channelLabel(i).c_str(), i == app.editChannel)) {
                app.editChannel = i;
                unselect(app);
            }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(130));
    const bool drums = app.editChannel % 16 == cw::kDrumChannel;
    const int program = cw::programOf(*p.song(), app.editChannel);
    ImGui::BeginDisabled(drums);
    if (ImGui::BeginCombo("##instrument", drums ? tr("Drum kit") : cw::programName(program))) {
        for (int i = 0; i < 128; ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable(cw::programName(i), i == program)) {
                pushUndo(app);
                replaceSong(app, cw::withProgram(*p.song(), app.editChannel, i));
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(90));
    ImGui::Combo("##snap", &app.snap, tr("No snap\0Beat\0Half beat\0Quarter\0"));
    ImGui::SameLine();
    ImGui::BeginDisabled(app.undo.empty());
    if (ImGui::Button(tr("Undo"))) undoNotes(app);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Save as..."))) showDialog(app, Pick::SaveSong);
    if (app.dirty) {
        ImGui::SameLine();
        ImGui::TextDisabled(tr("unsaved"));
    }

    // Second row: the song as a whole.
    const float bpm = float(p.song()->tempos.empty() || p.song()->tempos.front().time > 0
                                ? 120.0
                                : p.song()->tempos.front().bpm);
    float entry = app.tempoEntry > 0 ? app.tempoEntry : bpm;
    ImGui::BeginDisabled(p.song()->timeBase <= 0);
    ImGui::SetNextItemWidth(px(60));
    if (ImGui::InputFloat("BPM", &entry, 0, 0, "%.0f")) app.tempoEntry = entry;
    if (ImGui::IsItemDeactivatedAfterEdit() && app.tempoEntry > 0) {
        const float wanted = std::clamp(app.tempoEntry, 20.0f, 400.0f);
        pushUndo(app);
        const double factor = bpm / wanted;
        replaceSong(app, cw::withTempo(*p.song(), wanted));
        for (auto& n : app.notes) {
            n.start = float(n.start * factor);
            n.end = float(n.end * factor);
        }
    }
    if (!ImGui::IsItemActive()) app.tempoEntry = 0;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("+4 bars"))) {
        pushUndo(app);
        cw::Song longer = *p.song();
        longer.duration += 16 * 60.0 / bpm;
        replaceSong(app, std::move(longer));
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!anySelected(app));
    if (ImGui::Button(tr("Loop selection"))) {
        double from = 1e30, to = 0;
        for (const auto& n : app.notes)
            if (n.selected) {
                from = std::min<double>(from, n.start);
                to = std::max<double>(to, n.end);
            }
        p.loopFrom = from;
        p.loopTo = to;
        p.seek(from);
        p.play();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(p.loopTo <= p.loopFrom);
    if (ImGui::Button(tr("Clear loop"))) p.loopFrom = p.loopTo = 0;
    ImGui::EndDisabled();
}

}  // namespace

// Notes scrolling right to left past a fixed play line.
void rollTab(App& app) {
    const cw::Theme t = app.theme();
    auto& p = app.player;
    songBar(app);
    if (!p.song()) {
        ImGui::TextDisabled(tr("Open a song to see its notes, or start a new one."));
        return;
    }
    if (p.song()->module) {
        app.editing = false;
        ImGui::TextDisabled(tr("A %s plays from its own data, so there are no notes to show or edit."),
                            p.song()->module->format.c_str());
        return;
    }
    if (app.editing) editKeys(app);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float velocityHeight = app.editing ? px(56) : 0;
    const ImVec2 size(std::max(px(100), ImGui::GetContentRegionAvail().x),
                      std::max(px(100), ImGui::GetContentRegionAvail().y - velocityHeight));
    ImGui::InvisibleButton("roll", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool rollHovered = ImGui::IsItemHovered();
    const float keys = px(34), lane = size.x - keys;
    const double seconds = app.rollSeconds, now = p.position(), left = now - seconds * 0.25;
    int low = 0, span = 0;
    if (app.editing) { low = app.rollLow; span = app.rollSpan; }
    else noteRange(app, low, span);
    const float row = size.y / span;
    auto y = [&](int key) { return origin.y + size.y - (key - low + 1) * row; };
    auto x = [&](double time) { return origin.x + keys + float((time - left) / seconds) * lane; };
    const bool drums = app.editing && app.editChannel % 16 == cw::kDrumChannel;
    auto shown = [&](const cw::Note& n) { return (n.channel % 16 == cw::kDrumChannel) == drums; };

    const ImGuiIO& io = ImGui::GetIO();
    const bool over = rollHovered && io.MousePos.x > origin.x + keys;
    const double atMouse = left + (io.MousePos.x - origin.x - keys) / lane * seconds;
    const int keyAtMouse = std::clamp(low + int((origin.y + size.y - io.MousePos.y) / row), 0, 127);
    if (rollHovered && io.MouseWheel != 0) {
        if (app.editing && io.KeyShift)  // up and down the keyboard
            app.rollLow = std::clamp(app.rollLow + (io.MouseWheel > 0 ? 3 : -3), 0, 128 - app.rollSpan);
        else
            app.rollSeconds = std::clamp(app.rollSeconds * std::pow(0.85f, io.MouseWheel), 2.0f, 30.0f);
    }
    if (!app.editing) {
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) p.seek(atMouse);
    } else if (app.dragNote < 0 && !app.boxing && over) {
        int hit = -1;
        for (int i = int(app.notes.size()) - 1; i >= 0; --i) {  // the one being edited, on top
            const auto& n = app.notes[i];
            if (n.channel == app.editChannel && n.key == keyAtMouse && atMouse >= n.start && atMouse < n.end) {
                hit = i;
                break;
            }
        }
        const bool edge = hit >= 0 && io.MousePos.x > x(app.notes[hit].end) - px(6);
        if (hit >= 0) ImGui::SetMouseCursor(edge ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeAll);
        const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (hit >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            pushUndo(app);
            app.notes.erase(app.notes.begin() + hit);
            commitNotes(app);
        } else if (click && io.KeyShift) {
            app.boxing = true;
            app.boxTime = atMouse;
            app.boxKey = keyAtMouse;
        } else if (click && hit >= 0 && io.KeyCtrl) {
            app.notes[hit].selected = !app.notes[hit].selected;
        } else if (click && atMouse >= 0) {
            pushUndo(app);
            if (hit >= 0) {
                if (!app.notes[hit].selected) {
                    unselect(app);
                    app.notes[hit].selected = true;
                }
                app.dragNote = hit;
                app.dragMode = edge ? 1 : 0;
                app.dragOffset = float(atMouse - app.notes[hit].start);
            } else {  // a new note starts on the grid line before the pointer
                double start = snapped(app, atMouse);
                const double step = gridStep(app, atMouse);
                if (step > 0 && start > atMouse) start -= step;
                const double length = step > 0 ? step : 0.25;
                start = std::max(0.0, start);
                unselect(app);
                app.notes.push_back({float(start), float(start + length), uint8_t(app.editChannel),
                                     uint8_t(keyAtMouse), 100, true});
                app.dragNote = int(app.notes.size()) - 1;
                app.dragMode = 1;
            }
        }
    }
    if (app.boxing) {
        const double fromTime = std::min(app.boxTime, atMouse), toTime = std::max(app.boxTime, atMouse);
        const int fromKey = std::min(app.boxKey, keyAtMouse), toKey = std::max(app.boxKey, keyAtMouse);
        for (auto& n : app.notes)
            n.selected = n.channel == app.editChannel && n.end > fromTime && n.start < toTime && n.key >= fromKey &&
                         n.key <= toKey;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) app.boxing = false;
    }
    if (app.dragNote >= int(app.notes.size())) app.dragNote = -1;
    if (app.dragNote >= 0) {
        cw::Note& n = app.notes[app.dragNote];
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                const double step = gridStep(app, std::max(0.0, atMouse));
                if (app.dragMode == 0) {
                    // Every selected note moves by as much as the dragged one.
                    const float move = float(std::max(0.0, snapped(app, atMouse - app.dragOffset))) - n.start;
                    const int shift = keyAtMouse - n.key;
                    float first = n.start;
                    for (const auto& other : app.notes)
                        if (other.selected) first = std::min(first, other.start);
                    const float by = std::max(move, -first);
                    for (auto& other : app.notes)
                        if (other.selected) {
                            other.start += by;
                            other.end += by;
                            other.key = uint8_t(std::clamp(other.key + shift, 0, 127));
                        }
                } else {
                    n.end = float(std::max(snapped(app, atMouse), n.start + (step > 0 ? step : 0.05)));
                }
            }
        } else {
            app.dragNote = -1;
            commitNotes(app);
        }
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    std::array<uint32_t, 128> lit{};
    std::array<bool, 128> sounding{};
    for (int k = low; k < low + span; ++k)
        draw->AddRectFilled(ImVec2(origin.x + keys, y(k)), ImVec2(origin.x + size.x, y(k) + row),
                            ink(cw::mix(t.background, t.text, blackKey(k) ? 0.03f : 0.08f)));
    if (p.loopTo > p.loopFrom)
        draw->AddRectFilled(ImVec2(x(p.loopFrom), origin.y), ImVec2(x(p.loopTo), origin.y + size.y), ink(t.accent, 40));
    if (app.editing) {
        if (const double step = gridStep(app, std::max(0.0, now)); step > 0)
            for (double at = snapped(app, std::max(0.0, left)); at < left + seconds; at += step)
                draw->AddLine(ImVec2(x(at), origin.y), ImVec2(x(at), origin.y + size.y), ink(t.text, 30), px(1));
        // Where the song ends.
        draw->AddLine(ImVec2(x(p.duration()), origin.y), ImVec2(x(p.duration()), origin.y + size.y),
                      ink(t.accent, 200), px(2));
    }
    for (const auto& n : app.notes) {
        if (n.end < left || n.start > left + seconds || !shown(n)) continue;
        const float x0 = x(n.start), x1 = x(n.end);
        const uint32_t color = cw::channelColor(n.channel, t);
        const bool on = n.start <= now && n.end > now;
        const bool faded = p.synth.muted(n.channel) || (app.editing && n.channel != app.editChannel);
        const ImVec2 a(std::max(x0, origin.x + keys), y(n.key) + 1), b(std::max(x1 - 1, x0 + 1), y(n.key) + row);
        draw->AddRectFilled(a, b, ink(color, faded ? 70 : on ? 255 : 190));
        if (app.editing && n.selected && b.x > a.x) draw->AddRect(a, b, ink(t.text), 0, 0, px(1.5f));
        if (on && !p.synth.muted(n.channel)) { sounding[n.key] = true; lit[n.key] = color; }
    }
    {
        std::lock_guard<std::mutex> g(app.liveLock);
        for (int k = 0; k < 128; ++k)
            if (app.liveHeld[k]) { sounding[k] = true; lit[k] = t.accent; }
    }
    if (app.boxing)
        draw->AddRect(ImVec2(x(app.boxTime), y(app.boxKey)), io.MousePos, ink(t.text, 180), 0, 0, px(1));
    draw->AddLine(ImVec2(x(now), origin.y), ImVec2(x(now), origin.y + size.y), ink(t.text, 160), px(1));
    for (int k = low; k < low + span; ++k) {
        draw->AddRectFilled(ImVec2(origin.x, y(k) + 1), ImVec2(origin.x + keys - 2, y(k) + row),
                            ink(sounding[k] ? lit[k] : blackKey(k) ? 0x202020 : 0xF0F0F0));
        if (k % 12 == 0 && row >= px(7)) {
            char name[8];
            std::snprintf(name, sizeof name, "C%d", k / 12 - 1);
            draw->AddText(ImGui::GetFont(), std::min(ImGui::GetFontSize(), row * 1.4f), ImVec2(origin.x + 2, y(k) - 1),
                          ink(0x404040), name);
        }
    }
    draw->PopClipRect();

    if (!app.editing) return;
    // How hard each note is played: one bar per note of the channel.
    const ImVec2 base = ImGui::GetCursorScreenPos();
    const float height = std::max(px(20), velocityHeight - ImGui::GetStyle().ItemSpacing.y);
    ImGui::InvisibleButton("velocity", ImVec2(size.x, height));
    if (ImGui::IsItemActivated()) pushUndo(app);
    if (ImGui::IsItemActive()) {
        const int value = std::clamp(int((base.y + height - io.MousePos.y) / height * 127 + 0.5f), 1, 127);
        const bool selection = anySelected(app);
        for (auto& n : app.notes)
            if (n.channel == app.editChannel && (selection ? n.selected : std::abs(x(n.start) - io.MousePos.x) < px(5)))
                n.velocity = uint8_t(value);
    }
    if (ImGui::IsItemDeactivated()) commitNotes(app);
    draw->AddRectFilled(base, ImVec2(base.x + size.x, base.y + height), ink(cw::mix(t.background, t.text, 0.05f)));
    draw->AddText(ImVec2(base.x + 2, base.y + 2), ink(t.text, 140), tr("Vel"));
    for (const auto& n : app.notes) {
        if (n.channel != app.editChannel || n.start < left || n.start > left + seconds) continue;
        const float at = x(n.start), top = base.y + height * (1 - n.velocity / 127.0f);
        draw->AddRectFilled(ImVec2(at, top), ImVec2(at + px(4), base.y + height),
                            ink(n.selected ? t.text : cw::channelColor(n.channel, t)));
    }
}
