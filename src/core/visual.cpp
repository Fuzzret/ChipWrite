#include "visual.hpp"

#include "text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <complex>

namespace cw {

const Theme& builtinTheme(int index) {
    static const Theme kThemes[kThemeCount] = {
        //  name            background panel     accent    text      meter     wave
        {"Dark",          0x121318, 0x23252F, 0x3D78C8, 0xEDEFF5, 0x5ADCAA, 0xE6C85A},
        {"Light",         0xF2F3F6, 0xFFFFFF, 0x2F6FD0, 0x1B1E26, 0x178F68, 0xB06A00},
        {"Midnight",      0x0A0E1F, 0x151C38, 0x6C63FF, 0xDDE2FF, 0x4FD1FF, 0xFF9BD2},
        {"Green screen",  0x020A04, 0x0A1D0F, 0x1F8F45, 0x8CFFB0, 0x39FF77, 0xC8FF5A},
        {"Amber",         0x120A00, 0x261700, 0xA86400, 0xFFC457, 0xFFA000, 0xFFE08A},
        {"Synthwave",     0x1A0B2E, 0x2D1450, 0xD8338A, 0xF7E9FF, 0x2DE2E6, 0xF9F871},
        {"Game handheld", 0x9BBC0F, 0x8BAC0F, 0x306230, 0x0F380F, 0x306230, 0x0F380F},
        {"High contrast", 0x000000, 0x101010, 0x0057FF, 0xFFFFFF, 0x00FF00, 0xFFFF00},
    };
    return kThemes[std::clamp(index, 0, kThemeCount - 1)];
}

uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        const float x = float((a >> shift) & 255), y = float((b >> shift) & 255);
        out |= uint32_t(std::lround(std::clamp(x + (y - x) * t, 0.0f, 255.0f))) << shift;
    }
    return out;
}

bool isLight(uint32_t c) {
    return ((c >> 16 & 255) * 299 + (c >> 8 & 255) * 587 + (c & 255) * 114) / 1000 > 128;
}

uint32_t channelColor(int channel, const Theme& theme) {
    const double hue = std::fmod((channel % 16) * 0.618034 + 0.45, 1.0) * 6;  // golden ratio spreads neighbours
    auto part = [hue](double n) {
        const double k = std::fmod(n + hue, 6.0);
        return 1.0 - 0.65 * std::clamp(std::min(k, 4 - k), 0.0, 1.0);
    };
    const uint32_t color = uint32_t(part(5) * 255) << 16 | uint32_t(part(3) * 255) << 8 | uint32_t(part(1) * 255);
    return isLight(theme.background) ? mix(color, 0x000000, 0.35f) : color;
}

std::vector<Note> songNotes(const Song& song) {
    std::vector<Note> notes;
    std::array<std::array<int, 128>, 32> open;
    for (auto& c : open) c.fill(-1);
    std::map<int, NoteFx> waiting;  // effects, for the note about to start
    for (const Event& e : song.events) {
        const int kind = e.status & 0xF0;
        if (e.status == 0xF0) {
            int channel = 0, key = 0;
            NoteFx fx;
            if (readFx(e.sysex, channel, key, fx)) waiting[channel * 128 + key] = fx;
        }
        if (kind != 0x80 && kind != 0x90) continue;
        const int channel = (e.port & 1) * 16 + (e.status & 15), key = e.d1 & 127;
        int& index = open[channel][key];
        if (index >= 0) notes[index].end = float(e.time);
        index = -1;
        if (kind == 0x90 && e.d2) {
            index = int(notes.size());
            notes.push_back({float(e.time), float(song.duration), uint8_t(channel), uint8_t(key), e.d2});
            if (const auto found = waiting.find(channel * 128 + key); found != waiting.end()) {
                notes.back().fx = found->second;
                waiting.erase(found);
            }
        }
    }
    return notes;
}

std::vector<int> usedChannels(const std::vector<Note>& notes) {
    std::array<bool, 32> used{};
    for (const Note& n : notes) used[n.channel % 32] = true;
    std::vector<int> out;
    for (int i = 0; i < 32; ++i)
        if (used[i]) out.push_back(i);
    return out;
}

Image fitBackground(const Image& source, int width, int height, const Theme& theme) {
    Image out;
    if (source.width <= 0 || source.height <= 0 || width <= 0 || height <= 0 ||
        source.pixels.size() < size_t(source.width) * source.height)
        return out;
    out.width = width;
    out.height = height;
    out.pixels.resize(size_t(width) * height);
    const double scale = std::max(double(width) / source.width, double(height) / source.height);
    for (int y = 0; y < height; ++y) {
        const int sy = std::clamp(int((y - height / 2.0) / scale + source.height / 2.0), 0, source.height - 1);
        for (int x = 0; x < width; ++x) {
            const int sx = std::clamp(int((x - width / 2.0) / scale + source.width / 2.0), 0, source.width - 1);
            const uint32_t p = source.pixels[size_t(sy) * source.width + sx];
            // Transparent parts show the theme; the rest is dimmed by half.
            const float alpha = (p >> 24) / 255.0f * 0.5f;
            out.pixels[size_t(y) * width + x] = mix(theme.background, p & 0xFFFFFF, alpha);
        }
    }
    return out;
}

namespace {

struct Canvas {
    std::vector<uint32_t>& pixels;
    int width, height;
    void box(int x0, int y0, int x1, int y1, uint32_t color) {
        x0 = std::max(x0, 0);
        y0 = std::max(y0, 0);
        x1 = std::min(x1, width);
        y1 = std::min(y1, height);
        for (int y = y0; y < y1 && x1 > x0; ++y)
            std::fill_n(pixels.begin() + ptrdiff_t(size_t(y) * width + x0), x1 - x0, color);
    }
};

// Falling notes over a keyboard.
// Where the piano keys begin under the falling notes.
int keyboardTop(int width, int height) { return height - std::min(height / 8, width / 6); }

void drawNotes(Canvas& c, const Scene& scene, const Theme& theme) {
    const std::vector<Note>& notes = *scene.notes;
    // Show the range the song uses, at least four octaves.
    int low = 127, high = 0;
    for (const Note& n : notes)
        if (n.channel % 16 != 9) { low = std::min<int>(low, n.key); high = std::max<int>(high, n.key); }
    if (low > high) { low = 48; high = 72; }
    const int middle = (low + high) / 2, span = std::clamp(high - low + 5, 48, 128);
    low = std::clamp(middle - span / 2, 0, 128 - span);
    const double key = double(c.width) / span;
    const int height = c.height, keyboard = keyboardTop(c.width, height);
    const double window = 3.0;  // seconds visible above the keyboard
    auto x = [&](int k) { return int(std::lround((k - low) * key)); };
    auto black = [](int k) { const int n = k % 12; return n == 1 || n == 3 || n == 6 || n == 8 || n == 10; };

    if (!scene.background)
        for (int k = low; k < low + span; ++k)
            if (black(k)) c.box(x(k), 0, x(k + 1), keyboard, mix(theme.background, theme.panel, 0.55f));

    std::array<uint32_t, 128> lit{};
    std::array<bool, 128> sounding{};
    for (const Note& n : notes) {
        if (n.start > scene.time + window) break;
        if (n.end < scene.time || n.channel % 16 == 9) continue;  // drums have no pitch to show
        const uint32_t color = channelColor(n.channel, theme);
        const int bottom = int(keyboard - (n.start - scene.time) / window * keyboard);
        const int top = int(keyboard - (n.end - scene.time) / window * keyboard);
        const int gap = std::max(1, int(key / 10));
        c.box(x(n.key) + gap, top, x(n.key + 1) - gap, std::min(bottom, keyboard) - 2, color);
        if (n.start <= scene.time) { sounding[n.key] = true; lit[n.key] = color; }
    }

    c.box(0, keyboard, c.width, height, theme.text);
    for (int k = low; k < low + span; ++k) {
        const uint32_t color = sounding[k] ? lit[k] : black(k) ? 0x202020 : 0xF0F0F0;
        c.box(x(k) + 1, keyboard + 2, x(k + 1), black(k) ? keyboard + (height - keyboard) * 2 / 3 : height, color);
    }
    c.box(0, keyboard - 2, c.width, keyboard, theme.accent);
}

// One oscilloscope per channel, in a grid.
void drawScopes(Canvas& c, const Scene& scene, const Theme& theme, int top) {
    const int count = int(scene.traces.size());
    if (!count) return;
    int columns = count <= 4 ? 1 : count <= 10 ? 2 : count <= 18 ? 3 : 4;
    if (c.height > c.width) columns = count <= 9 ? 1 : 2;
    const int rows = (count + columns - 1) / columns;
    const int thick = std::max(2, std::min(c.width, c.height) / 300);
    for (int i = 0; i < count; ++i) {
        const Trace& trace = scene.traces[i];
        const int x0 = c.width * (i % columns) / columns, x1 = c.width * (i % columns + 1) / columns;
        const int y0 = top + (c.height - top) * (i / columns) / rows;
        const int y1 = top + (c.height - top) * (i / columns + 1) / rows;
        const uint32_t color = channelColor(trace.channel, theme);
        const int middle = (y0 + y1) / 2;
        const float half = (y1 - y0) * 0.44f;
        c.box(x0, y0, x1, y0 + 1, theme.panel);
        c.box(x0, y0, x0 + 1, y1, theme.panel);
        c.box(x0 + thick * 2, y0 + thick * 2, x0 + thick * 6, y0 + thick * 6, color);
        if (trace.samples.empty()) {
            c.box(x0 + thick, middle, x1 - thick, middle + 1, mix(theme.background, color, 0.5f));
            continue;
        }
        const int last = int(trace.samples.size()) - 1, span = std::max(1, x1 - x0 - 2 * thick);
        int previous = middle;
        for (int x = 0; x < span; ++x) {
            const float v = std::clamp(trace.samples[size_t(int64_t(x) * last / span)] * 1.4f, -1.0f, 1.0f);
            const int y = middle - int(v * half);
            const int from = x ? previous : y;
            c.box(x0 + thick + x, std::min(from, y), x0 + thick + x + 1, std::max(from, y) + thick, color);
            previous = y;
        }
    }
}

// Loudness from 40 Hz to 16 kHz, on a musical (logarithmic) scale.
void drawSpectrum(Canvas& c, const Scene& scene, const Theme& theme, std::vector<float>& bars) {
    size_t size = 1;
    while (size * 2 <= scene.sound.size() && size < 4096) size *= 2;
    std::vector<std::complex<float>> data(size);
    const float* from = scene.sound.data() + (scene.sound.size() - size);
    for (size_t i = 0; i < size && !scene.sound.empty(); ++i) {  // Hann window
        const float w = size > 1 ? 0.5f - 0.5f * std::cos(6.2831853f * i / (size - 1)) : 1.0f;
        data[i] = from[i] * w;
    }
    for (size_t i = 1, j = 0; i < size; ++i) {  // bit-reversed order, then butterflies
        size_t bit = size >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    for (size_t length = 2; length <= size; length *= 2) {
        const std::complex<float> turn = std::polar(1.0f, -6.2831853f / length);
        for (size_t at = 0; at < size; at += length) {
            std::complex<float> w = 1;
            for (size_t k = 0; k < length / 2; ++k, w *= turn) {
                const auto a = data[at + k], b = data[at + k + length / 2] * w;
                data[at + k] = a + b;
                data[at + k + length / 2] = a - b;
            }
        }
    }
    constexpr int kBars = 64;
    bars.resize(kBars, 0.0f);
    const double low = 40, high = 16000;
    for (int i = 0; i < kBars; ++i) {
        const double a = low * std::pow(high / low, double(i) / kBars);
        const double b = low * std::pow(high / low, double(i + 1) / kBars);
        const size_t first = std::min(size_t(a * size / scene.sampleRate), size / 2);
        const size_t end = std::clamp(size_t(b * size / scene.sampleRate), first + 1, size / 2 + 1);
        float peak = 0;
        for (size_t k = first; k < end && k < size; ++k) peak = std::max(peak, std::abs(data[k]));
        const float db = 20 * std::log10(peak / (size / 4.0f) + 1e-6f);
        bars[i] = std::max(std::clamp((db + 66) / 60, 0.0f, 1.0f), bars[i] * 0.86f);
        const int x0 = c.width * i / kBars, x1 = c.width * (i + 1) / kBars;
        const int base = c.height * 7 / 8, tall = int(bars[i] * c.height * 0.7f);
        c.box(x0 + 1, base - tall, x1 - 1, base, mix(theme.meter, theme.wave, bars[i]));
        c.box(x0 + 1, base + 3, x1 - 1, base + 3 + tall / 5, mix(theme.background, theme.meter, 0.3f));
    }
}

}  // namespace

std::vector<LyricLine> lyricLines(const Song& song) {
    std::vector<LyricLine> lines;
    LyricLine line;
    auto finish = [&] {
        while (!line.text.empty() && line.text.back() == ' ') line.text.pop_back();
        if (!line.text.empty()) lines.push_back(std::move(line));
        line = {};
    };
    for (const Lyric& l : song.lyrics) {
        const std::string text = toUtf8(l.text);
        if (text.empty() || text[0] == '@') continue;  // karaoke files keep notes about themselves this way
        if (!line.sung.empty() && l.time - line.sung.back().first > 6) finish();
        bool fresh = true;  // a new syllable
        for (const unsigned char ch : text) {
            if (ch == '\r' || ch == '\n' || ch == '/' || ch == '\\') {
                finish();
                fresh = true;
                continue;
            }
            if (ch < 32 || (ch == ' ' && line.text.empty())) continue;
            // A line that never ends is broken at a word.
            if (ch == ' ' && line.text.size() > 44) {
                finish();
                fresh = true;
                continue;
            }
            if (fresh) line.sung.push_back({l.time, line.text.size()});
            fresh = false;
            line.text += char(ch);
        }
    }
    finish();
    for (size_t i = 0; i < lines.size(); ++i) {
        LyricLine& l = lines[i];
        l.sung.erase(std::remove_if(l.sung.begin(), l.sung.end(), [&](const auto& s) { return s.second >= l.text.size(); }),
                     l.sung.end());
        const double lead = 1.0;  // shown a little before it is sung
        l.start = l.sung.front().first - lead;
        if (i) l.start = std::max(l.start, std::min(lines[i - 1].sung.back().first + 0.3, l.sung.front().first));
        if (i) lines[i - 1].end = std::min(lines[i - 1].end, l.start);
        l.end = l.sung.back().first + 4;
    }
    return lines;
}

int lineAt(const std::vector<LyricLine>& lines, double time) {
    const auto after = std::upper_bound(lines.begin(), lines.end(), time,
                                        [](double t, const LyricLine& l) { return t < l.start; });
    if (after == lines.begin() || (after - 1)->end <= time) return -1;
    return int(after - lines.begin()) - 1;
}

int SungLine::reached(double time) const {
    for (size_t i = edges.size(); i-- > 0;) {
        if (edges[i].first > time) continue;
        if (i + 1 == edges.size()) return edges[i].second;
        const double part = (time - edges[i].first) / std::max(1e-6, edges[i + 1].first - edges[i].first);
        return edges[i].second + int((edges[i + 1].second - edges[i].second) * part);
    }
    return 0;
}

SungLine layOut(const LyricLine& line, const TextDrawer& draw) {
    SungLine out;
    out.image = draw(line.text);
    for (const auto& [time, at] : line.sung) {
        // Each syllable is wiped over in at most half a second.
        if (!out.edges.empty() && time - out.edges.back().first > 0.5) {
            const double begun = out.edges.back().first;
            out.edges.push_back({begun + 0.5, at ? draw(line.text.substr(0, at)).width : 0});
        }
        out.edges.push_back({time, at ? std::min(draw(line.text.substr(0, at)).width, out.image.width) : 0});
    }
    if (!out.edges.empty()) out.edges.push_back({out.edges.back().first + 0.5, out.image.width});
    return out;
}

namespace {

void drawLyric(Canvas& c, const SungLine& line, double time, int top, float strength, const Theme& theme) {
    const Image& image = line.image;
    const int left = (c.width - image.width) / 2, sung = line.reached(time);
    for (int y = 0; y < image.height; ++y) {
        const int py = top + y;
        if (py < 0 || py >= c.height) continue;
        for (int x = std::max(0, -left); x < image.width && left + x < c.width; ++x) {
            const uint32_t alpha = image.pixels[size_t(y) * image.width + x] >> 24;
            if (!alpha) continue;
            uint32_t& out = c.pixels[size_t(py) * c.width + left + x];
            out = mix(out, x < sung ? theme.meter : theme.text, alpha / 255.0f * strength);
        }
    }
}

void drawLyrics(Canvas& c, const Scene& scene, const Theme& theme) {
    const SungLine *now = scene.lyric, *next = scene.nextLyric;
    const int height = now && now->image.height ? now->image.height : next ? next->image.height : 0;
    if (!height) return;
    const int floor = scene.style == Visual::Notes ? keyboardTop(c.width, c.height) : c.height - c.height / 20;
    const int top = floor - height * 11 / 4;  // clear of the piano keys
    for (int y = std::max(0, top - height / 4); y < std::min(c.height, top + height * 9 / 4 + height / 4); ++y)
        for (int x = 0; x < c.width; ++x) {  // a band behind, so it reads over anything
            uint32_t& out = c.pixels[size_t(y) * c.width + x];
            out = mix(out, theme.background, 0.72f);
        }
    if (now) drawLyric(c, *now, scene.time, top, 1, theme);
    if (next) drawLyric(c, *next, -1e9, top + height * 5 / 4, 0.5f, theme);
}

}  // namespace

void drawScene(std::vector<uint32_t>& pixels, int width, int height, const Scene& scene, const Theme& theme,
               std::vector<float>& bars) {
    if (width <= 0 || height <= 0) return;
    const Image* back = scene.background;
    if (back && back->width == width && back->height == height) pixels = back->pixels;
    else pixels.assign(size_t(width) * height, theme.background);
    Canvas c{pixels, width, height};

    const Image* title = scene.title;
    const int titleTop = height / 40;
    static const std::vector<Note> kNone;
    Scene s = scene;
    if (!s.notes) s.notes = &kNone;
    if (s.style == Visual::Scopes) drawScopes(c, s, theme, title ? titleTop + title->height : 0);
    else if (s.style == Visual::Spectrum) drawSpectrum(c, s, theme, bars);
    else drawNotes(c, s, theme);

    if (title) {
        const int left = (width - title->width) / 2;
        for (int y = 0; y < title->height; ++y)
            for (int x = 0; x < title->width; ++x) {
                const int px = left + x, py = titleTop + y;
                const uint32_t alpha = title->pixels[size_t(y) * title->width + x] >> 24;
                if (!alpha || px < 0 || px >= width || py >= height) continue;
                uint32_t& out = pixels[size_t(py) * width + px];
                out = mix(out, theme.text, alpha / 255.0f);
            }
    }
    drawLyrics(c, s, theme);
    c.box(0, 0, scene.duration > 0 ? int(width * std::clamp(scene.time / scene.duration, 0.0, 1.0)) : 0,
          std::max(3, height / 180), theme.accent);
}

}  // namespace cw
