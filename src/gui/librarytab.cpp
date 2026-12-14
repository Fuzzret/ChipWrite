// The library tab.
#include <algorithm>

#include "app.hpp"
#include "imgui.h"

namespace {

// Which songs to list, in order.
std::vector<int> visible(const App& app) {
    std::vector<int> rows;
    const auto& tracks = app.library.tracks;
    for (int i = 0; i < int(tracks.size()); ++i)
        if (tracks[i].present && (!app.favouritesOnly || tracks[i].favourite) &&
            cw::matches(tracks[i].path, app.searchText))
            rows.push_back(i);
    if (app.librarySort == 1)
        std::stable_sort(rows.begin(), rows.end(),
                         [&](int a, int b) { return tracks[a].plays > tracks[b].plays; });
    return rows;
}

}  // namespace

void startScan(App& app) {
    if (app.scanning) {
        app.rescan = true;  // again when this one is done
        return;
    }
    if (app.scanner.joinable()) app.scanner.join();
    app.scanning = true;
    app.rescan = false;
    app.scanner = std::thread([&app, folders = app.library.folders, known = app.library] {
        auto found = cw::scanFolders(folders, known, [&app] { return !app.stopScan; });
        std::lock_guard<std::mutex> g(app.statusLock);
        app.found = std::move(found);
        app.scanDone = true;
        app.scanning = false;
    });
}

// Called each frame on the main thread.
void takeScan(App& app) {
    {
        std::lock_guard<std::mutex> g(app.statusLock);
        if (!app.scanDone) return;
        app.scanDone = false;
        app.library.update(app.found);
        app.found.clear();
    }
    app.library.save(app.dataDir + "library.txt");
    if (app.rescan) startScan(app);
}

void libraryTab(App& app) {
    auto& library = app.library;
    if (ImGui::Button(tr("Add folder..."))) showDialog(app, Pick::LibraryFolder);
    ImGui::SameLine();
    ImGui::BeginDisabled(library.folders.empty());
    if (ImGui::Button(tr("Folders"))) ImGui::OpenPopup("folders");
    ImGui::SameLine();
    if (ImGui::Button(tr("Rescan"))) startScan(app);
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("folders")) {
        for (size_t i = 0; i < library.folders.size(); ++i) {
            ImGui::PushID(int(i));
            const bool gone = ImGui::SmallButton(tr("Remove"));
            ImGui::SameLine();
            ImGui::TextUnformatted(library.folders[i].c_str());
            ImGui::PopID();
            if (gone) {
                library.folders.erase(library.folders.begin() + i);
                library.save(app.dataDir + "library.txt");
                startScan(app);
                break;
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(200));
    ImGui::InputTextWithHint("##search", tr("Search"), app.searchText, sizeof app.searchText);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Favourites"), &app.favouritesOnly);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(130));
    ImGui::Combo("##sort", &app.librarySort, tr("By name\0Most played\0"));

    const std::vector<int> rows = visible(app);
    if (library.folders.empty()) {
        ImGui::TextDisabled(tr("Add the folders where you keep your MIDI files."));
        return;
    }
    ImGui::TextDisabled(app.scanning ? tr("Looking through your folders...") : tr("%d songs"), int(rows.size()));
    ImGui::SameLine();
    ImGui::BeginDisabled(rows.empty());
    if (ImGui::SmallButton(tr("Play these")))
        app.deferred.push_back([&app, rows] {
            std::vector<std::string> files;
            for (int i : rows)
                if (i < int(app.library.tracks.size())) files.push_back(app.library.tracks[i].path);
            if (files.empty() || app.dirty) return;
            app.playlist.clear();
            openFiles(app, files);
        });
    ImGui::EndDisabled();

    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
    if (!ImGui::BeginTable("songs", 5, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Fav"), ImGuiTableColumnFlags_WidthFixed, px(32));
    ImGui::TableSetupColumn(tr("Song"), ImGuiTableColumnFlags_WidthStretch, 3);
    ImGui::TableSetupColumn(tr("Folder"), ImGuiTableColumnFlags_WidthStretch, 2);
    ImGui::TableSetupColumn(tr("Length"), ImGuiTableColumnFlags_WidthFixed, px(56));
    ImGui::TableSetupColumn(tr("Plays"), ImGuiTableColumnFlags_WidthFixed, px(48));
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(int(rows.size()));
    while (clipper.Step())
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            cw::LibraryTrack& track = library.tracks[rows[row]];
            ImGui::PushID(rows[row]);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##favourite", &track.favourite)) library.save(app.dataDir + "library.txt");
            ImGui::TableNextColumn();
            const std::string name = baseName(track.path);
            if (ImGui::Selectable(name.c_str(), track.path == app.songPath))
                app.deferred.push_back([&app, path = track.path] { openFiles(app, {path}); });
            ImGui::SetItemTooltip("%s", track.path.c_str());
            ImGui::TableNextColumn();
            const size_t slash = track.path.find_last_of("/\\");
            const std::string folder = slash == std::string::npos ? "" : baseName(track.path.substr(0, slash));
            ImGui::TextUnformatted(folder.c_str());
            ImGui::TableNextColumn();
            const int seconds = int(track.seconds + 0.5f);
            ImGui::Text("%d:%02d", seconds / 60, seconds % 60);
            ImGui::TableNextColumn();
            ImGui::Text("%d", track.plays);
            ImGui::PopID();
        }
    ImGui::EndTable();
}
