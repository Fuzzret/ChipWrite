#include "skinview.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

std::filesystem::path toPath(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

ImU32 ink(uint32_t rgb, float alpha = 1) {
    return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, int(alpha * 255));
}

// The skin's own picture, kept as a texture until the skin changes.
void drawPicture(App& app, const cw::Skin& skin, ImDrawList* draw, ImVec2 from, ImVec2 to) {
    if (app.skinPictureKey != skin.picture) {
        app.skinPictureKey = skin.picture;
        if (app.skinPicture) SDL_DestroyTexture(app.skinPicture);
        app.skinPicture = nullptr;
        if (!skin.picture.empty()) {
            const std::string& path = skin.picture;
            const bool png = path.size() > 4 && SDL_strcasecmp(path.c_str() + path.size() - 4, ".png") == 0;
            SDL_Surface* loaded = png ? SDL_LoadPNG(path.c_str()) : SDL_LoadBMP(path.c_str());
            if (loaded && loaded->w <= 8192 && loaded->h <= 8192)
                app.skinPicture = SDL_CreateTextureFromSurface(app.renderer, loaded);
            SDL_DestroySurface(loaded);
            if (!app.skinPicture) app.say(tr("Could not read that picture (PNG or BMP)"));
        }
    }
    float w = 0, h = 0;
    if (!app.skinPicture || !SDL_GetTextureSize(app.skinPicture, &w, &h) || w <= 0 || h <= 0) return;
    // Cover the window, cropping what does not fit.
    const float scale = std::max((to.x - from.x) / w, (to.y - from.y) / h);
    const float u = (to.x - from.x) / (w * scale) / 2, v = (to.y - from.y) / (h * scale) / 2;
    draw->AddImage(ImTextureRef(ImTextureID(app.skinPicture)), from, to, ImVec2(0.5f - u, 0.5f - v),
                   ImVec2(0.5f + u, 0.5f + v));
    draw->AddRectFilled(from, to, ink(skin.colors.background, skin.dim));
}

void corners(ImDrawList* draw, ImVec2 from, ImVec2 to, float length, ImU32 color, float thick) {
    const ImVec2 at[4] = {from, ImVec2(to.x, from.y), to, ImVec2(from.x, to.y)};
    for (int i = 0; i < 4; ++i) {
        const float dx = i == 0 || i == 3 ? length : -length, dy = i < 2 ? length : -length;
        draw->AddLine(at[i], ImVec2(at[i].x + dx, at[i].y), color, thick);
        draw->AddLine(at[i], ImVec2(at[i].x, at[i].y + dy), color, thick);
    }
}

}  // namespace

void loadSkins(App& app) {
    app.skins = cw::builtinSkins();
    std::error_code error;
    for (std::filesystem::directory_iterator it(toPath(app.dataDir + "skins"), error), end; !error && it != end;
         it.increment(error)) {
        if (it->path().extension() != ".cwskin" || it->file_size(error) > 65536) continue;
        std::ifstream in(it->path(), std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        cw::Skin skin;
        if (!cw::parseSkin(text, skin)) continue;
        if (!skin.picture.empty()) {  // relative to the skin's folder
            const auto full = (it->path().parent_path() / toPath(skin.picture)).u8string();
            skin.picture.assign(full.begin(), full.end());
        }
        bool taken = false;
        for (const auto& s : app.skins) taken |= s.name == skin.name;
        if (!taken) app.skins.push_back(std::move(skin));
    }
    app.skinPictureKey = "?";  // read pictures again
    app.restyle = true;
}

void openSkinsFolder(App& app) {
    std::error_code error;
    const auto folder = toPath(app.dataDir.empty() ? "skins" : app.dataDir + "skins");
    std::filesystem::create_directories(folder, error);
    const auto example = folder / "example.cwskin";
    if (!std::filesystem::exists(example, error)) {
        std::ofstream(example, std::ios::binary)
            << "; A ChipWrite skin. Copy this file, edit it, then press Reload skins.\n"
               "name = My skin\n"
               "banner = MY OWN SKIN\n"
               "; start from a built-in skin, then change what you like\n"
               "base = Ring Visor\n"
               "; ornament = none, visor, classic, hazard, reticle or terminal\n"
               "; background = #101018\n; panel = #202030\n; accent = #C04080\n"
               "; text = #FFFFFF\n; meter = #60F0A0\n; wave = #FFD060\n"
               "; rounding = 6\n; border = 1\n"
               "; a PNG or BMP in this folder, and how much to darken it (0 to 1)\n"
               "; picture = mine.png\n; dim = 0.6\n";
        loadSkins(app);
    }
    const auto full = std::filesystem::absolute(folder, error).generic_u8string();
    std::string url = "file:///";
    url.append(full.begin() + (full.size() && full[0] == '/' ? 1 : 0), full.end());
    SDL_OpenURL(url.c_str());
}

void skinStyle(ImGuiStyle& style, const cw::Skin& skin) {
    style.WindowRounding = style.ChildRounding = style.PopupRounding = skin.rounding;
    style.FrameRounding = style.GrabRounding = style.TabRounding = style.ScrollbarRounding = skin.rounding;
    style.FrameBorderSize = style.TabBorderSize = skin.border;
    style.WindowBorderSize = skin.border;
    style.WindowPadding = ImVec2(16, 14);  // room for the frame around the window
}

void drawSkinBackdrop(App& app) {
    const cw::Skin* skin = app.skin();
    if (!skin) return;
    const ImGuiViewport* view = ImGui::GetMainViewport();
    const ImVec2 from = view->WorkPos, size = view->WorkSize, to(from.x + size.x, from.y + size.y);
    const ImVec2 middle(from.x + size.x / 2, from.y + size.y / 2);
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const cw::Theme& c = skin->colors;
    drawPicture(app, *skin, draw, from, to);
    const float edge = px(5), thick = std::max(1.0f, px(1.5f));
    const ImVec2 in(from.x + edge, from.y + edge), out(to.x - edge, to.y - edge);

    switch (skin->ornament) {
        case cw::Ornament::Visor: {
            const float r = px(22), dx = r * 1.732f, dy = r * 1.5f;  // honeycomb
            for (int row = 0; row * dy < size.y + r; ++row)
                for (int col = 0; col * dx < size.x + r; ++col)
                    draw->AddNgon(ImVec2(from.x + col * dx + (row & 1 ? dx / 2 : 0), from.y + row * dy), r,
                                  ink(c.accent, 0.10f), 6, 1);
            draw->AddBezierCubic(ImVec2(from.x, from.y + px(40)), ImVec2(from.x + size.x * .25f, from.y + px(4)),
                                 ImVec2(from.x + size.x * .75f, from.y + px(4)), ImVec2(to.x, from.y + px(40)),
                                 ink(c.wave, 0.7f), thick * 2);
            draw->AddBezierCubic(ImVec2(from.x, to.y - px(40)), ImVec2(from.x + size.x * .25f, to.y - px(3)),
                                 ImVec2(from.x + size.x * .75f, to.y - px(3)), ImVec2(to.x, to.y - px(40)),
                                 ink(c.wave, 0.7f), thick * 2);
            corners(draw, in, out, px(26), ink(c.wave, 0.8f), thick);
            break;
        }
        case cw::Ornament::Classic: {
            draw->AddRectFilledMultiColor(from, ImVec2(to.x, from.y + px(36)), ink(c.accent), ink(c.background),
                                          ink(c.background), ink(c.accent));
            for (int i = 0; i < 3; ++i) {  // a raised edge
                const float d = px(float(i)) + 1;
                const ImU32 light = ink(c.text, 0.55f - 0.15f * i), dark = ink(0x000000, 0.8f - 0.2f * i);
                draw->AddLine(ImVec2(from.x + d, from.y + d), ImVec2(to.x - d, from.y + d), light, px(1));
                draw->AddLine(ImVec2(from.x + d, from.y + d), ImVec2(from.x + d, to.y - d), light, px(1));
                draw->AddLine(ImVec2(from.x + d, to.y - d), ImVec2(to.x - d, to.y - d), dark, px(1));
                draw->AddLine(ImVec2(to.x - d, from.y + d), ImVec2(to.x - d, to.y - d), dark, px(1));
            }
            break;
        }
        case cw::Ornament::Hazard: {
            const float high = px(10), wide = px(14);
            for (const float top : {from.y, to.y - high}) {
                draw->AddRectFilled(ImVec2(from.x, top), ImVec2(to.x, top + high), ink(0x0A0A0A));
                draw->PushClipRect(ImVec2(from.x, top), ImVec2(to.x, top + high), true);
                for (float x = from.x - high; x < to.x; x += wide * 2)
                    draw->AddQuadFilled(ImVec2(x, top + high), ImVec2(x + high, top), ImVec2(x + high + wide, top),
                                        ImVec2(x + wide, top + high), ink(c.meter));
                draw->PopClipRect();
            }
            for (float x = from.x; x < to.x; x += px(160))  // plate seams
                draw->AddLine(ImVec2(x, from.y + high), ImVec2(x, to.y - high), ink(0x000000, 0.35f), px(2));
            for (const float x : {from.x + px(8), to.x - px(8)})
                for (const float y : {from.y + px(20), to.y - px(20)}) {
                    draw->AddCircleFilled(ImVec2(x, y), px(4), ink(c.text, 0.45f));
                    draw->AddLine(ImVec2(x - px(2.5f), y), ImVec2(x + px(2.5f), y), ink(c.background), px(1));
                }
            break;
        }
        case cw::Ornament::Reticle: {
            for (float x = from.x; x < to.x; x += px(40))
                draw->AddLine(ImVec2(x, from.y), ImVec2(x, to.y), ink(c.accent, 0.14f));
            for (float y = from.y; y < to.y; y += px(40))
                draw->AddLine(ImVec2(from.x, y), ImVec2(to.x, y), ink(c.accent, 0.14f));
            const float r = std::min(size.x, size.y) * 0.32f;
            draw->AddCircle(middle, r, ink(c.meter, 0.22f), 96, thick);
            draw->AddCircle(middle, r * 0.55f, ink(c.meter, 0.18f), 64, thick);
            for (int i = 0; i < 48; ++i) {
                const float a = float(i) / 48 * 6.2831853f, inner = i % 12 ? r * 1.04f : r * 0.8f;
                draw->AddLine(ImVec2(middle.x + std::cos(a) * inner, middle.y + std::sin(a) * inner),
                              ImVec2(middle.x + std::cos(a) * r * 1.1f, middle.y + std::sin(a) * r * 1.1f),
                              ink(c.meter, 0.3f), thick);
            }
            const float sweep = from.y + float(std::fmod(ImGui::GetTime() / 4, 1.0)) * size.y;
            draw->AddRectFilledMultiColor(ImVec2(from.x, sweep - px(50)), ImVec2(to.x, sweep), ink(c.meter, 0),
                                          ink(c.meter, 0), ink(c.meter, 0.16f), ink(c.meter, 0.16f));
            corners(draw, in, out, px(30), ink(c.meter), thick * 1.5f);
            break;
        }
        case cw::Ornament::Terminal: {
            const float reach = size.x * 0.3f;  // the tube glows in the middle
            draw->AddRectFilledMultiColor(from, ImVec2(from.x + reach, to.y), ink(0, 0.6f), ink(0, 0), ink(0, 0),
                                          ink(0, 0.6f));
            draw->AddRectFilledMultiColor(ImVec2(to.x - reach, from.y), to, ink(0, 0), ink(0, 0.6f), ink(0, 0.6f),
                                          ink(0, 0));
            draw->AddRect(in, out, ink(c.meter, 0.75f), 0, 0, thick);
            draw->AddRect(ImVec2(in.x + px(3), in.y + px(3)), ImVec2(out.x - px(3), out.y - px(3)),
                          ink(c.meter, 0.35f), 0, 0, thick);
            // Scan lines go over the controls, faintly.
            ImDrawList* over = ImGui::GetForegroundDrawList();
            const float step = std::max(3.0f, std::round(px(3)));
            for (float y = from.y; y < to.y; y += step)
                over->AddRectFilled(ImVec2(from.x, y), ImVec2(to.x, y + 1), ink(0, 0.22f));
            break;
        }
        case cw::Ornament::None: break;
    }
}

void drawSkinBanner(App& app) {
    const cw::Skin* skin = app.skin();
    if (!skin || skin->banner.empty()) return;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float size = px(17), width = ImGui::GetContentRegionAvail().x;
    ImFont* font = ImGui::GetFont();
    const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, 0, skin->banner.c_str());
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const cw::Theme& c = skin->colors;
    const float x = at.x + std::max(0.0f, (width - text.x) / 2), y = at.y + px(2);
    draw->AddText(font, size, ImVec2(x + px(1.5f), y + px(1.5f)), ink(0x000000, 0.7f), skin->banner.c_str());
    draw->AddText(font, size, ImVec2(x, y), ink(c.text), skin->banner.c_str());
    if (skin->ornament == cw::Ornament::Terminal && std::fmod(ImGui::GetTime(), 1.0) < 0.5)
        draw->AddRectFilled(ImVec2(x + text.x + px(4), y + px(2)), ImVec2(x + text.x + px(12), y + size - px(2)),
                            ink(c.text));
    const float line = y + size / 2;
    if (x - at.x > px(30)) {
        draw->AddLine(ImVec2(at.x + px(8), line), ImVec2(x - px(10), line), ink(c.meter, 0.6f), px(1.5f));
        draw->AddLine(ImVec2(x + text.x + px(18), line), ImVec2(at.x + width - px(8), line), ink(c.meter, 0.6f),
                      px(1.5f));
    }
    ImGui::Dummy(ImVec2(width, size + px(6)));
}
