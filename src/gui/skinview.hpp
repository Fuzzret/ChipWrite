// The window side of skins: finding them, styling and drawing.
#pragma once
#include <imgui.h>

#include "app.hpp"

void loadSkins(App& app);  // built in, then *.cwskin in the skins folder
void openSkinsFolder(App& app);
void skinStyle(ImGuiStyle& style, const cw::Skin& skin);  // unscaled shapes
void drawSkinBackdrop(App& app);  // behind every window
void drawSkinBanner(App& app);    // at the cursor, taking a strip of the window
