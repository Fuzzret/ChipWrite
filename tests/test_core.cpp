// Behaviour checks for the engine, measured on rendered samples.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

#include "chipexport.hpp"
#include "config.hpp"
#include "encode.hpp"
#include "files.hpp"
#include "inflate.hpp"
#include "library.hpp"
#include "metronome.hpp"
#include "pack.hpp"
#include "player.hpp"
#include "tune.hpp"
#include "midiwrite.hpp"
#include "playlist.hpp"
#include "presets.hpp"
#include "skin.hpp"
#include "text.hpp"
#include "update.hpp"
#include "vrc7.hpp"
#include "xmwrite.hpp"

using namespace cw;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// Builds a format-0 file at 480 ticks per quarter, 120 BPM (960 ticks = 1 s).
struct Track {
    std::vector<uint8_t> bytes;
    Track& at(uint32_t delta, std::initializer_list<int> msg) {
        uint8_t v[4];
        int n = 0;
        do { v[n++] = delta & 0x7F; delta >>= 7; } while (delta);
        while (n--) bytes.push_back(uint8_t(v[n] | (n ? 0x80 : 0)));
        for (int b : msg) bytes.push_back(uint8_t(b));
        return *this;
    }
    std::shared_ptr<const Song> song() {
        at(0, {0xFF, 0x2F, 0});
        std::vector<uint8_t> f = {'M','T','h','d',0,0,0,6,0,0,0,1,0x01,0xE0,'M','T','r','k'};
        const uint32_t n = uint32_t(bytes.size());
        for (int s = 24; s >= 0; s -= 8) f.push_back(uint8_t(n >> s));
        f.insert(f.end(), bytes.begin(), bytes.end());
        return std::make_shared<const Song>(parseMidi(f));
    }
};

static double rms(Player& p, double seconds) {
    std::vector<float> buf(size_t(seconds * p.synth.sampleRate()) * 2);
    p.render(buf.data(), int(buf.size() / 2));
    double sum = 0;
    for (float s : buf) sum += double(s) * s;
    return std::sqrt(sum / buf.size());
}

static bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * b; }

static std::vector<uint8_t> scc(std::initializer_list<int> body) {
    std::vector<uint8_t> m = {0x7D, 0x77, 0x57, 0x33};
    unsigned sum = 0;
    for (int b : body) { m.push_back(uint8_t(b)); sum += unsigned(b); }
    m.push_back(uint8_t((128 - sum % 128) % 128));
    m.push_back(0xF7);
    return m;
}

// Upward zero crossings per second of the left channel.
static double pitch(Synth& s) {
    std::vector<float> b(48000 * 2);
    s.render(b.data(), 48000);
    int n = 0;
    for (int i = 1; i < 48000; ++i) n += b[2 * i - 2] < 0 && b[2 * i] >= 0;
    return n;
}

static double level(Synth& s) {
    std::vector<float> b(4800 * 2);
    s.render(b.data(), 4800);
    double sum = 0;
    for (float v : b) sum += double(v) * v;
    return std::sqrt(sum / b.size());
}

static void extraFeatures() {
    {   // SCC mode 1: silent until a waveform is defined; bad checksums ignored.
        Synth s;
        s.sysex(scc({0, 1}));
        CHECK(s.sccMode());
        s.message(0, 0x90, 69, 100);
        CHECK(level(s) < 1e-6);
        std::vector<uint8_t> wave = {0x7D, 0x77, 0x57, 0x33, 0x11, 5};
        unsigned sum = 0x11 + 5;
        for (int i = 0; i < 32; ++i) { wave.push_back(i < 16 ? 7 : 8); sum += wave.back(); }
        auto bad = wave;
        bad.push_back(uint8_t((129 - sum % 128) % 128));
        s.sysex(bad);
        CHECK(!s.userWaveDefined(5));
        wave.push_back(uint8_t((128 - sum % 128) % 128));
        wave.push_back(0xF7);
        s.sysex(wave);
        CHECK(s.userWaveDefined(5));
        s.message(0, 0xC0, 5, 0);
        s.message(0, 0x90, 69, 100);
        CHECK(level(s) > 0.01);
        CHECK(std::abs(pitch(s) - 440) <= 2);  // no detune in this mode
        Wave w{};
        CHECK(s.channelWave(0, w) && w[0] == 0x70 && w[31] == -128);
        s.sysex(scc({0, 0}));
        CHECK(!s.sccMode() && s.activeVoices() == 0);
    }
    {   // 8-bit waveform entry: high nibble first.
        Synth s;
        s.sysex(scc({0, 1}));
        std::vector<uint8_t> m = {0x7D, 0x77, 0x57, 0x33, 1, 2};
        unsigned sum = 3;
        for (int i = 0; i < 32; ++i) { m.push_back(1); m.push_back(2); sum += 3; }
        m.push_back(uint8_t((128 - sum % 128) % 128));
        m.push_back(0xF7);
        s.sysex(m);
        s.message(0, 0xC0, 2, 0);
        s.message(0, 0x90, 60, 100);
        Wave w{};
        CHECK(s.channelWave(0, w) && w[0] == 0x12);
    }
    {   // FM mode: audible, one port, 36 melodic voices, one snare at a time.
        Synth s;
        Settings set;
        set.engine = Engine::Fm;
        s.setSettings(set);
        s.message(1, 0x90, 60, 100);
        CHECK(s.activeVoices() == 0);
        s.message(0, 0x90, 60, 100);
        CHECK(level(s) > 0.005);
        for (int ch = 0; ch < 8; ++ch)
            for (int k = 40; k < 50; ++k) s.message(0, uint8_t(0x90 + ch), uint8_t(k), 90);
        CHECK(s.activeVoices() == kFmVoices);
        s.message(0, 0x99, 38, 100);
        s.message(0, 0x99, 40, 100);
        CHECK(s.activeVoices() == kFmVoices + 1);
        s.message(0, 0x99, 36, 100);
        CHECK(s.activeVoices() == kFmVoices + 2);
    }
    {   // RPN fine and coarse tuning.
        Synth s;
        Settings set;
        set.detuneCents = 0;
        s.setSettings(set);
        s.message(0, 0xC0, 80, 0);
        s.message(0, 0xB0, 101, 0); s.message(0, 0xB0, 100, 2); s.message(0, 0xB0, 6, 76);
        s.message(0, 0x90, 57, 100);  // A3 raised an octave
        CHECK(std::abs(pitch(s) - 440) <= 3);
        s.message(0, 0xB0, 100, 1); s.message(0, 0xB0, 6, 127); s.message(0, 0xB0, 38, 127);
        pitch(s);
        CHECK(std::abs(pitch(s) - 466) <= 3);
    }
    {   // XG bank 127 makes a drum part; the same bank means nothing in GS.
        Synth s;
        s.sysex({0x43, 0x10, 0x4C, 0, 0, 0x7E, 0, 0xF7});
        CHECK(s.system() == System::XG);
        s.message(0, 0xB1, 0, 127);
        CHECK(s.channel(1).drums);
        s.sysex({0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7F, 0, 0x41, 0xF7});
        s.message(0, 0xB1, 0, 127);
        CHECK(s.system() == System::GS && !s.channel(1).drums);
    }
    {   // Tempo list, time base and a MacBinary-style wrapper.
        Track t;
        t.at(0, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(480, {0x90, 60, 80});
        const auto song = t.song();
        CHECK(song->timeBase == 480 && song->tempos.size() == 1 && std::abs(song->tempos[0].bpm - 60) < 1e-9);
        std::vector<uint8_t> wrapped(128, 0);
        const std::vector<uint8_t> file = {'M','T','h','d',0,0,0,6,0,0,0,1,0,96,'M','T','r','k',0,0,0,4,0,0xFF,0x2F,0};
        wrapped.insert(wrapped.end(), file.begin(), file.end());
        CHECK(parseMidi(wrapped).timeBase == 96);
    }
    {   // Text encodings.
        CHECK(toUtf8("plain") == "plain");
        CHECK(toUtf8("\x82\xA0") == "\xE3\x81\x82");      // Shift-JIS hiragana a
        CHECK(toUtf8("\xE3\x81\x82") == "\xE3\x81\x82");  // already UTF-8
        CHECK(toUtf8("\xFF") == "?");
    }
    {   // Settings survive a save and load; bad values are ignored.
        const std::string path = (std::filesystem::temp_directory_path() / "chipwrite-test.ini").string();
        Config c;
        c.synth.engine = Engine::Fm;
        c.synth.detuneCents = 7.5f;
        c.synth.mono = true;
        c.volume = 0.25f;
        c.sampleRate = 44100;
        CHECK(saveConfig(c, path));
        const Config d = loadConfig(path);
        CHECK(d.synth.engine == Engine::Fm && d.synth.detuneCents == 7.5f && d.synth.mono);
        CHECK(d.volume == 0.25f && d.sampleRate == 44100);
        { std::FILE* f = std::fopen(path.c_str(), "w"); std::fputs("engine=9\nvolume=abc\njunk\n", f); std::fclose(f); }
        const Config e = loadConfig(path);
        CHECK(e.synth.engine == Engine::Wavetable && e.volume == 1.0f);
        std::filesystem::remove(path);
    }
}

// Every program and drum key in the chip sets sounds, stays in range and ends.
// Every program and drum of a console set sounds at a sensible level and ends.
template <int set>
static void chipSet() {
    {
        Settings cfg;
        cfg.instruments = InstrumentSet(set);
        cfg.drums = matchingDrums(cfg.instruments);
        int quiet = 0, hung = 0, loud = 0;
        for (int n = 0; n < 128 + 47; ++n) {
            Synth s(24000);
            s.setSettings(cfg);
            const bool drum = n >= 128;
            const int key = drum ? 35 + n - 128 : 60;
            if (!drum) s.message(0, 0xC0, uint8_t(n), 0);
            s.message(0, drum ? 0x99 : 0x90, uint8_t(key), 110);
            std::vector<float> b(24000 * 2);
            s.render(b.data(), 24000);
            float peak = 0;
            for (float v : b) peak = std::max(peak, std::abs(v));
            quiet += !(peak > 0.005f);
            loud += !(peak < 0.5f);
            s.message(0, drum ? 0x89 : 0x80, uint8_t(key), 0);
            for (int i = 0; i < 4; ++i) s.render(b.data(), 24000);
            hung += s.activeVoices() != 0;
        }
        CHECK(quiet == 0);
        CHECK(loud == 0);
        CHECK(hung == 0);
    }
}

// A one-sample SoundFont: a looped 100-step sine at 44100 Hz, so 441 Hz at its root.
// `settings` are pairs of generator and value, `modulators` groups of five words, and
// `packed` takes the place of the sample, as in an .sf3 file.
static std::vector<uint8_t> tinyFont(const std::vector<int>& settings = {}, const std::vector<int>& modulators = {},
                                     const std::vector<uint8_t>& packed = {}) {
    using Bytes = std::vector<uint8_t>;
    auto u16 = [](Bytes& b, int v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); };
    auto u32 = [&](Bytes& b, uint32_t v) { u16(b, int(v & 0xFFFF)); u16(b, int(v >> 16)); };
    auto name = [](Bytes& b, const char* n) {
        char text[20] = {};
        std::snprintf(text, 20, "%s", n);
        b.insert(b.end(), text, text + 20);
    };
    auto chunk = [&](Bytes& to, const char* id, const Bytes& body) {
        to.insert(to.end(), id, id + 4);
        u32(to, uint32_t(body.size()));
        to.insert(to.end(), body.begin(), body.end());
    };
    auto words = [&](Bytes& b, std::initializer_list<int> v) { for (int x : v) u16(b, x); };
    Bytes imod, smpl, phdr, pbag, pgen, inst, ibag, igen, shdr;
    for (int i = 0; i < 1046; ++i) u16(smpl, i < 1000 ? int(20000 * std::sin(6.283185307 * i / 100)) : 0);
    name(phdr, "Sine"); words(phdr, {0, 0, 0}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    name(phdr, "EOP");  words(phdr, {0, 0, 1}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    words(pbag, {0, 0, 1, 0});
    words(pgen, {41, 0, 0, 0});
    name(inst, "Sine"); u16(inst, 0); name(inst, "EOI"); u16(inst, 1);
    words(ibag, {0, 0, int(settings.size() / 2 + 2), int(modulators.size() / 5)});
    for (int v : settings) u16(igen, v);
    words(igen, {54, 1, 53, 0, 0, 0});
    for (int v : modulators) u16(imod, v);
    words(imod, {0, 0, 0, 0, 0});
    if (!packed.empty()) smpl = packed;
    if (smpl.size() % 2) smpl.push_back(0);  // chunks have an even length
    name(shdr, "s"); u32(shdr, 0); u32(shdr, packed.empty() ? 1000 : uint32_t(packed.size())); u32(shdr, 100); u32(shdr, 900); u32(shdr, 44100);
    shdr.push_back(69); shdr.push_back(0); words(shdr, {0, packed.empty() ? 1 : 0x11});
    name(shdr, "EOS"); for (int i = 0; i < 26; ++i) shdr.push_back(0);
    Bytes sdta = {'s','d','t','a'}, pdta = {'p','d','t','a'}, file = {'s','f','b','k'}, riff;
    chunk(sdta, "smpl", smpl);
    chunk(pdta, "phdr", phdr); chunk(pdta, "pbag", pbag); chunk(pdta, "pgen", pgen); chunk(pdta, "inst", inst);
    chunk(pdta, "ibag", ibag); chunk(pdta, "imod", imod); chunk(pdta, "igen", igen); chunk(pdta, "shdr", shdr);
    chunk(file, "LIST", sdta); chunk(file, "LIST", pdta);
    chunk(riff, "RIFF", file);
    return riff;
}

static void soundFonts() {
    const auto data = tinyFont();
    const auto font = parseSoundFont(data);
    CHECK(font->presets.size() == 1 && font->presets[0].name == "Sine");
    Synth s(44100);
    Settings cfg;
    cfg.instruments = InstrumentSet::SoundFont;
    cfg.detuneCents = 0;
    cfg.reverb = 0;  // levels below are measured dry
    s.setSettings(cfg);
    s.message(0, 0x90, 69, 100);  // no font yet: the built-in set plays
    CHECK(level(s) > 0.005 && s.preset(0) == nullptr);
    s.setSoundFont(font);
    s.message(0, 0x90, 69, 100);
    std::vector<float> b(44100 * 2);
    s.render(b.data(), 44100);
    int crossings = 0;
    for (int i = 1; i < 44100; ++i) crossings += b[2 * i - 2] < 0 && b[2 * i] >= 0;
    CHECK(std::abs(crossings - 441) <= 2);
    CHECK(s.preset(0) && s.activeVoices() == 1);
    s.message(0, 0xB0, 7, 25);
    level(s);
    const double quiet = level(s);
    s.message(0, 0xB0, 7, 100);
    level(s);
    CHECK(near(quiet, level(s) * 0.25, 0.1));
    s.message(0, 0x80, 69, 0);
    level(s);
    CHECK(s.activeVoices() == 0);

    // One second of the note after half a second: its pitch and level.
    struct Heard { int hz; double loud; };
    auto play = [&](const std::vector<uint8_t>& file, int velocity = 100, std::vector<std::array<int, 2>> controls = {}) {
        Synth one(44100);
        one.setSettings(cfg);
        one.setSoundFont(parseSoundFont(file));
        for (const auto& c : controls) one.message(0, 0xB0, uint8_t(c[0]), uint8_t(c[1]));
        one.message(0, 0x90, 69, uint8_t(velocity));
        std::vector<float> out(44100 * 2);
        one.render(out.data(), 22050);
        one.render(out.data(), 44100);
        Heard h{0, 0};
        for (int i = 1; i < 44100; ++i) {
            h.hz += out[2 * i - 2] < 0 && out[2 * i] >= 0;
            h.loud += double(out[2 * i]) * out[2 * i] / 44100;
        }
        h.loud = std::sqrt(h.loud);
        return h;
    };
    const Heard usual = play(data);
    CHECK(play(tinyFont({8, 5000})).loud < usual.loud * 0.3);                    // the filter
    CHECK(near(play(tinyFont({8, 11000})).loud, usual.loud, 0.1));
    CHECK(play(tinyFont({8, 6900, 9, 200})).loud > usual.loud * 2);              // and its resonance, near 440 Hz
    CHECK(std::abs(play(tinyFont({7, 1200})).hz - 882) <= 3);                    // modulation envelope to pitch
    CHECK(std::abs(play(tinyFont({7, 1200, 29, 1000, 28, -6000})).hz - 441) <= 3);  // which has fallen again
    CHECK(near(play(tinyFont({48, 100})).loud, usual.loud * 0.631, 0.03));       // 40% of 10 dB
    CHECK(near(play(tinyFont({46, 57})).hz, 220.5, 0.02));                       // always the same key
    // A controller opens the filter; how hard a key is played no longer matters.
    const auto brightness = tinyFont({8, 5000}, {0x00CA, 8, 8000, 0, 0});
    CHECK(play(brightness).loud < usual.loud * 0.3 && near(play(brightness, 100, {{74, 127}}).loud, usual.loud, 0.1));
    CHECK(near(play(tinyFont({}, {0x0502, 48, 0, 0, 0}), 20).loud, play(tinyFont({}, {0x0502, 48, 0, 0, 0}), 120).loud, 0.01));
    CHECK(near(play(data, 50).loud, usual.loud * 0.25, 0.02));
    CHECK(near(modulatorCurve(0x0500, 0.5f), 0.1254, 0.01) && modulatorCurve(0x0A00, 0) == -1 && modulatorCurve(0x0C00, 0.6f) == 1);
    if (formatForPath("x.ogg")) {  // .sf3: the same sound as an Ogg Vorbis file inside the SoundFont.
        const auto path = std::filesystem::temp_directory_path() / "chipwrite-sf3.ogg";
        {
            auto out = openWriter(*formatForPath("x.ogg"), path.string(), 44100);
            std::vector<float> sine(2 * 4410);
            for (size_t i = 0; i < sine.size(); ++i) sine[i] = float(0.61 * std::sin(6.283185307 * double(i / 2) / 100));
            out->write(sine.data(), 4410);
            out->finish();
        }
        const auto sf3 = tinyFont({}, {}, readFile(path.string()));
        std::filesystem::remove(path);
        const Heard heard = play(sf3);
        CHECK(std::abs(heard.hz - 441) <= 2 && near(heard.loud, usual.loud, 0.05));
        auto broken = sf3;
        for (size_t i = 200; i < broken.size() - 400; i += 37) broken[i] ^= 0x55;
        try { play(broken); } catch (const std::exception&) {}
    }

    // Damaged files are refused; no cut-off point may crash the reader.
    int accepted = 0;
    for (size_t n = 0; n < data.size(); n += 7) {
        try { parseSoundFont(std::vector<uint8_t>(data.begin(), data.begin() + n)); ++accepted; }
        catch (const std::exception&) {}
    }
    CHECK(accepted < 10);
    auto mixed = tinyFont({8, 5000, 9, 100, 7, 300, 13, 50}, {0x00CA, 8, 8000, 0x0502, 2, 0x0081, 22, 900, 0, 0});
    uint32_t dice = 12345;
    for (int round = 0; round < 150; ++round) {  // nor may odd values make it put out nonsense
        auto odd = mixed;
        for (int i = 0; i < 4; ++i) {
            dice = dice * 1664525 + 1013904223;
            odd[odd.size() - 1 - (dice >> 8) % 700] = uint8_t(dice >> 24);
        }
        try {
            CHECK(std::isfinite(play(odd).loud));
        } catch (const std::exception&) {}
    }
}

// The added engines: every program sounds at a sensible level, plays in tune and ends.
static void engines() {
    for (int e = int(Engine::Analog); e < kEngineCount; ++e) {
        Settings cfg;
        cfg.engine = Engine(e);
        cfg.detuneCents = 0;
        int quiet = 0, hung = 0, loud = 0;
        double total = 0;
        for (int program = 0; program < 128; ++program) {
            Synth s(24000);
            s.setSettings(cfg);
            s.message(0, 0xC0, uint8_t(program), 0);
            s.message(0, 0x90, 60, 100);
            std::vector<float> b(12000 * 2);
            s.render(b.data(), 12000);
            float peak = 0;
            double sum = 0;
            for (float v : b) { peak = std::max(peak, std::abs(v)); sum += double(v) * v; }
            total += std::sqrt(sum / b.size()) / 128;
            quiet += !(peak > 0.01f);
            loud += !(peak < 0.5f);
            Wave w{};
            CHECK(s.channelWave(0, w));
            s.message(0, 0x80, 60, 0);
            for (int i = 0; i < 8; ++i) s.render(b.data(), 12000);
            hung += s.activeVoices() != 0;
        }
        std::printf("engine %s: mean level %.4f\n", engineName(Engine(e)), total);
        CHECK(quiet == 0);
        CHECK(loud == 0);
        CHECK(hung == 0);
        Synth s;  // A4 on a lead program stays at 440 Hz
        s.setSettings(cfg);
        s.message(0, 0xC0, 80, 0);
        s.message(0, 0x90, 69, 100);
        std::vector<float> b(48000 * 2);
        s.render(b.data(), 48000);
        double best = 0;
        int lag = 0;
        for (int d = 60; d <= 180; ++d) {  // autocorrelation, since partials add zero crossings
            double sum = 0;
            for (int i = 24000; i < 36000; ++i) sum += double(b[2 * i]) * b[2 * (i + d)];
            if (sum > best) { best = sum; lag = d; }
        }
        CHECK(lag >= 108 && lag <= 110);
    }
}

// Each export format produces a file of the right kind; cancelling leaves none.
static void exports() {
    Track t;
    t.at(0, {0x90, 69, 100}).at(960, {0x80, 69, 0});
    const auto song = t.song();
    Synth source(96000);  // above what MP3 and AAC accept
    for (const auto& f : exportFormats()) {
        const auto path = std::filesystem::temp_directory_path() / (std::string("chipwrite-test.") + f.extension);
        const std::string name = path.string(), ext = f.extension;
        try {
            CHECK(exportAudio(song, source, name));
            char head[12] = {};
            if (std::FILE* in = std::fopen(name.c_str(), "rb")) {
                CHECK(std::fread(head, 1, sizeof head, in) == sizeof head);
                std::fclose(in);
            }
            const std::string h(head, sizeof head);
            if (ext == "wav") CHECK(h.substr(0, 4) == "RIFF");
            if (ext == "ogg") CHECK(h.substr(0, 4) == "OggS");
            if (ext == "flac") CHECK(h.substr(0, 4) == "fLaC");
            if (ext == "m4a") CHECK(h.substr(4, 4) == "ftyp");
            if (ext == "mp3") CHECK(h.substr(0, 3) == "ID3" || uint8_t(head[0]) == 0xFF);
            if (ext == "aac") CHECK(uint8_t(head[0]) == 0xFF);
            CHECK(std::filesystem::file_size(path) > 4000);
            CHECK(!exportAudio(song, source, name, [](double) { return false; }));
            CHECK(!std::filesystem::exists(path));
        } catch (const std::exception& e) {
            ++failures;
            std::printf("FAIL export %s: %s\n", f.extension, e.what());
        }
    }
    bool refused = false;
    try { exportAudio(song, source, "song.xyz"); } catch (const std::exception&) { refused = true; }
    CHECK(refused);
}

static void playlistAndVisuals() {
    Playlist list;
    for (const char* f : {"a.mid", "b.MID", "c.midi", "notes.txt"}) list.add(f);
    CHECK(list.size() == 3);
    CHECK(list.next(true) == 0);
    CHECK(list.next(true) == 1);
    CHECK(list.next(true) == 2);
    CHECK(list.next(true) == -1);
    CHECK(list.previous() == 1);
    list.repeat = Repeat::One;
    CHECK(list.next(true) == 1);
    CHECK(list.next(false) == 2);
    list.repeat = Repeat::All;
    CHECK(list.next(true) == 0);
    list.shuffle = true;
    list.repeat = Repeat::Off;
    list.clear();
    for (int i = 0; i < 8; ++i) list.add(std::to_string(i) + ".mid");
    std::vector<int> heard(8, 0);
    for (int i = list.next(true); i >= 0; i = list.next(true)) ++heard[size_t(i)];
    CHECK(heard == std::vector<int>(8, 1));  // shuffle plays each exactly once

    Track t;
    t.at(0, {0x90, 60, 80}).at(960, {0x80, 60, 0}).at(0, {0x91, 64, 90}).at(960, {0x81, 64, 0});
    const auto notes = songNotes(*t.song());
    CHECK(notes.size() == 2 && notes[0].key == 60 && std::abs(notes[0].end - 1.0f) < 1e-4f && notes[1].channel == 1);
    std::vector<uint32_t> pixels;
    // Every style draws something over the background, with and without extras.
    Image picture{4, 4, std::vector<uint32_t>(16, 0xFFFFFFFF)}, title{8, 4, std::vector<uint32_t>(32, 0xFFFFFFFF)};
    const Image back = fitBackground(picture, 320, 180, builtinTheme(0));
    CHECK(back.pixels.size() == 320u * 180u && back.pixels[0] != builtinTheme(0).background);
    Synth synth(48000);
    synth.setCapture(true);
    synth.message(0, 0x90, 69, 110);
    std::vector<float> sound(4096);
    synth.render(sound.data(), 2048);
    Scene scene;
    scene.notes = &notes;
    scene.time = 0.5;
    scene.duration = 2;
    scene.traces.resize(1);
    CHECK(synth.trace(0, kTraceShown, scene.traces[0].samples) && scene.traces[0].samples.size() == kTraceShown);
    CHECK(!synth.trace(5, kTraceShown, sound));
    for (int i = 0; i < 2048; ++i) scene.sound.push_back(std::sin(i * 0.1f));
    CHECK(usedChannels(notes).size() == 2);
    for (Visual style : {Visual::Notes, Visual::Scopes, Visual::Spectrum}) {
        std::vector<float> bars;
        scene.style = style;
        scene.background = nullptr;
        scene.title = nullptr;
        drawScene(pixels, 320, 180, scene, builtinTheme(0), bars);
        CHECK(pixels.size() == 320u * 180u);
        CHECK(std::count(pixels.begin(), pixels.end(), builtinTheme(0).background) < 320 * 180);
        scene.background = &back;
        scene.title = &title;
        drawScene(pixels, 320, 180, scene, builtinTheme(0), bars);
        drawScene(pixels, 90, 160, scene, builtinTheme(0), bars);  // phone shape, wrong-size background
        CHECK(pixels.size() == 90u * 160u);
    }
}

static void hardwareLimits() {
    Settings cfg;
    cfg.instruments = InstrumentSet::Famicom;
    cfg.drums = DrumSet::Famicom;
    cfg.hardwareLimits = true;
    std::vector<float> buffer(2 * 128);
    auto sounding = [](const Synth& s) {
        std::vector<int> keys;
        for (const auto& v : s.voices())
            if (v.stage != Voice::Stage::Off && !v.silenced) keys.push_back(v.key);
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    {   // Three notes on two pulse channels: the top stays, the others take turns.
        Synth s;
        s.setSettings(cfg);
        for (int key : {60, 64, 67}) s.message(0, 0x90, key, 100);
        bool sixty = false, sixtyFour = false;
        for (int i = 0; i < 100; ++i) {
            s.render(buffer.data(), 128);
            const auto keys = sounding(s);
            CHECK(keys.size() == 2 && keys[1] == 67);
            sixty = sixty || keys[0] == 60;
            sixtyFour = sixtyFour || keys[0] == 64;
        }
        CHECK(sixty && sixtyFour);
        s.message(0, 0x80, 64, 0);  // two notes fit, and the released one gives way
        s.render(buffer.data(), 128);
        CHECK((sounding(s) == std::vector<int>{60, 67}));
        s.message(0, 0xB0, 64, 127);  // a note the pedal holds gives way to keys
        s.message(0, 0x80, 60, 0);
        s.message(0, 0x90, 72, 100);
        s.render(buffer.data(), 128);
        CHECK((sounding(s) == std::vector<int>{67, 72}));
        s.message(0, 0xB0, 64, 0);
        s.message(0, 0x80, 72, 0);
        s.message(0, 0x90, 60, 100);
        s.message(0, 0x90, 64, 100);
        cfg.hardwareLimits = false;
        s.setSettings(cfg);
        for (int i = 0; i < 200; ++i) s.render(buffer.data(), 128);  // let the tails end
        s.render(buffer.data(), 128);
        CHECK(sounding(s).size() == 3);
        cfg.hardwareLimits = true;
    }
    {   // The C64's drums take one of its three voices.
        cfg.instruments = InstrumentSet::Commodore64;
        cfg.drums = DrumSet::Commodore64;
        Synth s;
        s.setSettings(cfg);
        s.message(0, 0xC0, 19, 0);  // an organ, which holds
        for (int key : {48, 60, 64}) s.message(0, 0x90, key, 100);
        s.render(buffer.data(), 128);
        CHECK(sounding(s).size() == 3);
        s.message(0, 0x99, 42, 100);
        s.message(0, 0x99, 36, 100);
        s.render(buffer.data(), 128);
        for (int i = 0; i < 4; ++i) s.render(buffer.data(), 128);  // the hat fades out
        const auto keys = sounding(s);  // the kick beats the hat, and the chord shares what is left
        CHECK(keys.size() == 3 && keys[0] == 36 && keys[2] == 64);
        for (int i = 0; i < 800; ++i) s.render(buffer.data(), 128);
        CHECK((sounding(s) == std::vector<int>{48, 60, 64}));
    }
    {   // Saved with the rest of the sound.
        SoundPreset a, b;
        a.channelEngine.fill(-1);
        b.channelEngine.fill(-1);
        b.synth.hardwareLimits = true;
        CHECK(withTone(a, b).synth.hardwareLimits);
        Config c;
        c.synth.hardwareLimits = true;
        CHECK(configText(c).find("hardwarelimits=1") != std::string::npos);
    }
}

static void noteEffects() {
    Settings cfg;
    std::vector<float> buffer(2 * 128);
    auto sing = [&](Synth& s, double seconds) {
        for (int i = 0; i < int(seconds * 48000 / 128); ++i) s.render(buffer.data(), 128);
    };
    auto sounding = [](const Synth& s) {
        int count = 0;
        for (const auto& v : s.voices()) count += v.stage != Voice::Stage::Off && v.wait <= 0;
        return count;
    };
    {   // Saved with the song and read back.
        Song song = newSong();
        std::vector<Note> notes{{0, 0.5f, 0, 60, 100}, {0, 0.5f, 17, 64, 90}, {1, 1.5f, 0, 60, 100}};
        notes[0].fx = {-12, 0x47, 2, 1};
        notes[1].fx = {5, 0, 3, 0};
        const Song back = parseMidi(writeMidi(withNotes(song, notes)));
        const auto read = songNotes(back);
        CHECK(read.size() == 3);
        for (const Note& n : read)
            CHECK(n.fx == (n.start >= 1 ? NoteFx{} : n.channel == 0 ? notes[0].fx : notes[1].fx));
        // Editing again does not pile the messages up.
        const Song twice = withNotes(back, read);
        CHECK(std::count_if(twice.events.begin(), twice.events.end(), [](const Event& e) { return e.status == 0xF0; }) == 2);
    }
    {   // An echo sounds after the note has gone, and ends.
        Synth s;
        s.setSettings(cfg);
        s.sysex(fxSysex(0, 69, {0, 0, 2, 0}));
        s.message(0, 0x90, 69, 100);
        CHECK(s.activeVoices() == 3);
        sing(s, 0.05);
        CHECK(sounding(s) == 1);
        s.message(0, 0x80, 69, 0);
        sing(s, 0.22);
        CHECK(sounding(s) == 1);  // the first repeat
        sing(s, 1.5);
        CHECK(s.activeVoices() == 0);
        s.message(0, 0x90, 69, 100);  // used up: the next note is plain
        CHECK(s.activeVoices() == 1);
    }
    {   // A slide and an arpeggio change the pitch heard.
        auto crossings = [&](const NoteFx& fx, double from, double length) {
            Synth s;
            s.setSettings(cfg);
            if (fx.any()) s.sysex(fxSysex(0, 69, fx));
            s.message(0, 0x90, 69, 100);
            sing(s, from);
            std::vector<float> out(2 * size_t(length * 48000));
            s.render(out.data(), int(out.size() / 2));
            int count = 0;
            for (size_t i = 2; i < out.size(); i += 2) count += out[i - 2] <= 0 && out[i] > 0;
            return count;
        };
        const int plain = crossings({}, 0, 0.05);
        CHECK(crossings({-12, 0, 0, 0}, 0, 0.05) < plain * 3 / 4);
        CHECK(crossings({-12, 0, 0, 0}, 0.3, 0.05) <= crossings({}, 0.3, 0.05) + 1);
        CHECK(crossings({0, 0xC0, 0, 0}, 0, 0.5) > crossings({}, 0, 0.5) * 5 / 4);
    }
    {   // Width changes a pulse.
        Settings pulse;
        pulse.instruments = InstrumentSet::Commodore64;
        Synth s;
        s.setSettings(pulse);
        s.sysex(fxSysex(0, 60, {0, 0, 0, 1}));
        s.message(0, 0x90, 60, 100);
        for (const auto& v : s.voices())
            if (v.stage != Voice::Stage::Off) CHECK(v.inst.duty == 0.125f && v.inst.pwm == 0);
    }
}

static void chipExport() {
    Song song = newSong(120, 1);
    std::vector<Note> notes{{0, 0.6f, 0, 69, 110}, {1, 1.2f, 9, 36, 110}};
    const auto made = std::make_shared<const Song>(withNotes(song, notes));
    // Rising edges a second, over a stretch of what the file plays.
    auto pitch = [](const std::shared_ptr<const Module>& module, double* after) {
        auto tune = module->open(48000, 0);
        std::vector<float> out(2 * 48000 / 2);
        tune->render(out.data(), 4800, 1);
        tune->render(out.data(), 24000, 1);
        float middle = 0;
        for (size_t i = 0; i < out.size(); i += 2) middle += out[i] / 24000;
        int rises = 0;
        bool high = false;
        for (size_t i = 0; i < out.size(); i += 2) {
            if (!high && out[i] - middle > 0.02f) high = true, ++rises;
            else if (high && out[i] - middle < -0.02f) high = false;
        }
        tune->render(out.data(), 14400, 1);
        tune->render(out.data(), 4800, 1);  // 0.9 to 1.0 s: between the notes
        float least = 1, most = -1;
        for (size_t i = 0; i < 2 * 4800; i += 2) least = std::min(least, out[i]), most = std::max(most, out[i]);
        *after = most - least;
        return rises * 2;
    };
    for (InstrumentSet set : {InstrumentSet::Famicom, InstrumentSet::GameBoy, InstrumentSet::MasterSystem,
                              InstrumentSet::Genesis}) {
        Synth synth;
        Settings s;
        s.instruments = set;
        synth.setSettings(s);
        synth.message(0, 0xC0, 80, 0);
        CHECK(canExportVgm(s));
        const auto module = parseVgm(makeVgm(made, synth));
        CHECK(module != nullptr);
        double after = 1;
        const int heard = pitch(module, &after);
        std::printf("  set %d: %d Hz, %.3f between the notes\n", int(set), heard, after);
        CHECK(heard > 425 && heard < 455);
        CHECK(after < 0.02);
        if (set != InstrumentSet::Famicom) continue;
        const auto nsf = parseNsf(makeNsf(made, synth));
        CHECK(nsf != nullptr);
        after = 1;
        const int same = pitch(nsf, &after);
        CHECK(same > 425 && same < 455);
        CHECK(after < 0.02);
    }
    {   // A long song runs through several banks of the NSF file.
        std::vector<Note> many;
        for (int i = 0; i < 1200; ++i) many.push_back({i * 0.1f, i * 0.1f + 0.08f, 0, uint8_t(60 + i % 24), 100});
        many.push_back({121, 122, 0, 69, 110});
        const auto longOne = std::make_shared<const Song>(withNotes(newSong(120, 61), many));
        Synth synth;
        Settings s;
        s.instruments = InstrumentSet::Famicom;
        synth.setSettings(s);
        synth.message(0, 0xC0, 80, 0);
        const auto data = makeNsf(longOne, synth);
        CHECK(data.size() > 0x80 + 3 * 4096);
        auto tune = parseNsf(data)->open(48000, 0);
        tune->skip(121.2, 1);
        std::vector<float> out(2 * 24000);
        tune->render(out.data(), 24000, 1);
        float most = 0;
        for (size_t i = 0; i < out.size(); ++i) most = std::max(most, std::abs(out[i]));
        CHECK(most > 0.05f);
    }
    {   // Other sets have no chip to write for.
        Synth synth;
        bool refused = false;
        try { makeVgm(made, synth); }
        catch (const std::runtime_error&) { refused = true; }
        CHECK(refused);
    }
}

static void soundOptions() {
    {   // Comparing two sounds changes the instruments and leaves the rest alone.
        SoundPreset a, b;
        a.channelEngine.fill(-1);
        b.channelEngine.fill(2);
        a.synth.tempo = 1.5;
        a.synth.transpose = 3;
        a.synth.eq[0] = 4;
        b.synth.instruments = InstrumentSet::Genesis;
        b.synth.drums = DrumSet::Genesis;
        b.synth.engine = Engine::Fm;
        b.synth.custom[0] = 5;
        const SoundPreset c = withTone(a, b);
        CHECK(c.synth.instruments == InstrumentSet::Genesis && c.synth.drums == DrumSet::Genesis);
        CHECK(c.synth.engine == Engine::Fm && c.synth.custom[0] == 5 && c.channelEngine[3] == 2);
        CHECK(c.synth.tempo == 1.5 && c.synth.transpose == 3 && c.synth.eq[0] == 4);
    }
    auto after = [](Synth& s) {  // level a little while after the key is up
        s.message(0, 0x90, 69, 100);
        level(s);
        s.message(0, 0x80, 69, 0);
        level(s);
        level(s);
        return level(s);
    };
    Synth wet, dry;
    wet.message(0, 0xB0, 91, 127);
    dry.message(0, 0xB0, 91, 0);
    CHECK(after(dry) < 1e-6);
    CHECK(after(wet) > 1e-4);

    Synth s;  // one channel on its own engine
    s.setChannelEngine(1, int(Engine::Pluck));
    CHECK(s.engineFor(0) == Engine::Wavetable && s.engineFor(1) == Engine::Pluck);
    s.message(0, 0x91, 60, 100);
    CHECK(level(s) > 0.001);
    for (const auto& v : s.voices())
        if (v.stage != Voice::Stage::Off) CHECK(v.kind == Engine::Pluck);

    Settings cfg;  // a drawn wave is what plays
    cfg.instruments = InstrumentSet::Custom;
    cfg.custom.fill(0);
    Synth silent;
    silent.setSettings(cfg);
    silent.message(0, 0x90, 69, 100);
    CHECK(level(silent) < 1e-6);

    const std::string path = (std::filesystem::temp_directory_path() / "chipwrite-test2.ini").string();
    Config c;
    c.synth.custom[3] = -7;
    c.theme = 5;
    c.recent = {"x.mid", "y.mid"};
    c.playlist = {"z.mid"};
    c.channelEngine[31] = 4;
    CHECK(saveConfig(c, path));
    const Config d = loadConfig(path);
    CHECK(d.synth.custom[3] == -7 && d.theme == 5 && d.recent == c.recent && d.playlist == c.playlist);
    CHECK(d.channelEngine[31] == 4 && d.channelEngine[0] == -1 && d.colors == c.colors);
    std::filesystem::remove(path);
}

static void video() {
    if (!videoSupported()) return;
    Track t;
    t.at(0, {0x90, 69, 100}).at(960, {0x80, 69, 0});
    const auto path = std::filesystem::temp_directory_path() / "chipwrite-test.mp4";
    try {
        CHECK(exportVideo(t.song(), Synth(48000), builtinTheme(0), path.string(), 320, 240));
        CHECK(std::filesystem::file_size(path) > 8000);
        const auto slow = std::filesystem::file_size(path);
        VideoLook look;
        look.fps = 60;
        look.text = [](const std::string&) { return Image{40, 10, std::vector<uint32_t>(400, 0xFFFFFFFF)}; };
        CHECK(exportVideo(t.song(), Synth(48000), builtinTheme(0), path.string(), 320, 240, {}, look));
        CHECK(std::filesystem::file_size(path) > slow / 2);
        std::filesystem::remove(path);
    } catch (const std::exception& e) {
        ++failures;
        std::printf("FAIL video: %s\n", e.what());
    }
}

static void updates() {
    CHECK(isNewer("v0.4.0", "0.3.0") && isNewer("0.10", "0.9.9") && isNewer("1.0", "0.99"));
    CHECK(!isNewer("v0.3.0", "0.3.0") && !isNewer("0.3", "0.3.0") && !isNewer("0.2.9", "0.3") && !isNewer("", "0.1"));
    Release r;
    CHECK(parseRelease(R"({"html_url": "https://github.com/Fuzzret/ChipWrite/releases/tag/v1.2.0",
                           "tag_name":"v1.2.0","author":{"html_url":"https://github.com/x"}})", r));
    CHECK(r.version == "1.2.0");
    CHECK(!parseRelease(R"({"html_url":"https://example.com/","tag_name":"v9"})", r));
    CHECK(!parseRelease(R"({"message":"Not Found"})", r));
    CHECK(!parseRelease("", r) && !parseRelease("{", r) && !parseRelease(R"({"tag_name":"v1)", r));
    CHECK(!parseRelease(std::string(100000, '['), r));
    CHECK(!parseRelease(R"({"html_url":"https://github.com/Fuzzret/ChipWrite/releases/x","tag_name":"v1/../2"})", r));

    // The zip is taken only from this project, by its exact name, and with a checksum.
    const std::string digest(64, 'a');
    auto answer = [&](const std::string& url, const std::string& sum) {
        return R"({"tag_name":"v1.2.0","html_url":"https://github.com/Fuzzret/ChipWrite/releases/tag/v1.2.0","assets":[
            {"name":"ChipWrite-1.2.0-windows-x64.zip","uploader":{"name":"x","size":3},"size":1234,"digest":)" + sum +
               R"(,"browser_download_url":")" + url + R"("}],"body":"## New\r\n- **Bold** \"a\" \u00e9\ud83d\ude00\n* `b`"})";
    };
    const std::string good = "https://github.com/Fuzzret/ChipWrite/releases/download/v1.2.0/ChipWrite-1.2.0-windows-x64.zip";
    CHECK(parseRelease(answer(good, "\"sha256:" + digest + "\""), r));
    CHECK(r.file == "ChipWrite-1.2.0-windows-x64.zip" && r.size == 1234 && r.sha256 == digest);
    CHECK(r.notes == "New\n- Bold \"a\" \xC3\xA9\xF0\x9F\x98\x80\n* b");
    CHECK(parseRelease(answer(good, "\"sha256:" + digest + "\""), r, "windows-x86") && r.file.empty());
    CHECK(parseRelease(answer(good, "null"), r) && r.file.empty() && r.version == "1.2.0");
    CHECK(parseRelease(answer("https://example.com/ChipWrite-1.2.0-windows-x64.zip", "\"sha256:" + digest + "\""), r) && r.file.empty());

    auto bytes = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    CHECK(sha256({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256(bytes("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256(std::vector<uint8_t>(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // An archive of files stored as they are.
    auto zip = [&](const std::vector<std::pair<std::string, std::string>>& files) {
        std::vector<uint8_t> out, list;
        auto put = [](std::vector<uint8_t>& to, uint32_t v, int n) { for (int i = 0; i < n; ++i) to.push_back(uint8_t(v >> 8 * i)); };
        for (const auto& [name, text] : files) {
            uint32_t sum = ~0u;
            for (char c : text) {
                sum ^= uint8_t(c);
                for (int i = 0; i < 8; ++i) sum = sum & 1 ? sum >> 1 ^ 0xEDB88320u : sum >> 1;
            }
            const uint32_t at = uint32_t(out.size()), size = uint32_t(text.size());
            put(out, 0x04034B50, 4); put(out, 20, 2); put(out, 0, 8); put(out, ~sum, 4); put(out, size, 4);
            put(out, size, 4); put(out, uint32_t(name.size()), 2); put(out, 0, 2);
            out.insert(out.end(), name.begin(), name.end());
            out.insert(out.end(), text.begin(), text.end());
            put(list, 0x02014B50, 4); put(list, 20, 2); put(list, 20, 2); put(list, 0, 8); put(list, ~sum, 4);
            put(list, size, 4); put(list, size, 4); put(list, uint32_t(name.size()), 2); put(list, 0, 12); put(list, at, 4);
            list.insert(list.end(), name.begin(), name.end());
        }
        const uint32_t at = uint32_t(out.size());
        out.insert(out.end(), list.begin(), list.end());
        put(out, 0x06054B50, 4); put(out, 0, 4); put(out, uint32_t(files.size()), 2); put(out, uint32_t(files.size()), 2);
        put(out, uint32_t(list.size()), 4); put(out, at, 4); put(out, 0, 2);
        return out;
    };
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "chipwrite-update-test";
    fs::remove_all(folder);
    fs::create_directories(folder);
    auto text = [&](const char* name) {
        std::ifstream in(folder / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    auto fails = [&](const std::vector<uint8_t>& data) {
        try { installRelease(data, folder.string(), "mine.exe"); } catch (const std::runtime_error&) { return true; }
        return false;
    };
    std::ofstream(folder / "mine.exe") << "old program";
    std::ofstream(folder / "song.mid") << "kept";
    auto damagedZip = zip({{"chipwrite.exe", "MZ new"}});
    damagedZip[30 + 13] ^= 1;
    CHECK(fails(damagedZip) && fails(bytes("not a zip")) && fails(zip({{"README.md", "x"}})));
    CHECK(fails(zip({{"chipwrite.exe", "MZ new"}, {"../out.txt", "x"}})) && fails(zip({{"chipwrite.exe", "MZ new"}, {"C:x", "x"}})));
    fs::create_directories(folder / "LICENSE" / "inside");  // renamed out of the way, but the next one cannot be
    fs::create_directories(folder / ("README.md" + std::string(".chipwrite-old")) / "inside");
    std::ofstream(folder / "README.md") << "old notes";
    CHECK(fails(zip({{"chipwrite.exe", "MZ new"}, {"README.md", "new notes"}})));  // and everything is put back
    CHECK(text("mine.exe") == "old program" && text("README.md") == "old notes" && !fs::exists(folder / "mine.exe.chipwrite-new"));
    fs::remove_all(folder / "README.md.chipwrite-old");
    CHECK(!fails(zip({{"chipwrite.exe", "MZ new"}, {"README.md", "new notes"}})));
    CHECK(text("mine.exe") == "MZ new" && text("README.md") == "new notes" && text("song.mid") == "kept");
    CHECK(text("mine.exe.chipwrite-old") == "old program");
    // The Linux and macOS downloads hold a program without the ending.
    std::ofstream(folder / "mine") << "old";
    CHECK(!fails(zip({{"chipwrite.exe", "MZ new"}})));
    try {
        installRelease(zip({{"chipwrite", "\x7F" "ELF new"}, {"chipwrite-render", "\x7F" "ELF too"}}), folder.string(), "mine");
    } catch (const std::runtime_error&) {
        CHECK(false);
    }
    CHECK(text("mine") == "\x7F" "ELF new" && text("chipwrite-render") == "\x7F" "ELF too");
    CHECK(fails(zip({{"chipwrite", "not a program"}})));
    cleanUpUpdate(folder.string());
    CHECK(!fs::exists(folder / "mine.exe.chipwrite-old") && text("mine.exe") == "MZ new" && text("song.mid") == "kept");
    fs::remove_all(folder);

    for (int set = 0; set <= int(InstrumentSet::MasterSystem); ++set) {  // every set is remembered
        const fs::path file = fs::temp_directory_path() / "chipwrite-sets.ini";
        Config chosen;
        chosen.synth.instruments = InstrumentSet(set);
        chosen.synth.drums = matchingDrums(InstrumentSet(set));
        saveConfig(chosen, file.string());
        const Config back = loadConfig(file.string());
        fs::remove(file);
        if (InstrumentSet(set) == InstrumentSet::Gba) continue;  // plays as the SNES one
        CHECK(back.synth.instruments == InstrumentSet(set) && back.synth.drums == matchingDrums(InstrumentSet(set)));
    }
    Config skipping;
    skipping.skipVersion = "1.2.0";
    CHECK(configText(skipping).find("skipversion=1.2.0") != std::string::npos);
}

// How the console sets behave beyond their levels.
static void consoleSound() {
    auto start = [](int set) {
        auto s = std::make_unique<Synth>(48000);
        Settings cfg;
        cfg.instruments = InstrumentSet(set);
        cfg.drums = matchingDrums(cfg.instruments);
        cfg.reverb = 0;
        cfg.detuneCents = 0;
        s->setSettings(cfg);
        return s;
    };
    for (int set : {3, 4, 5, 6, 7, 9, 11, 13, 14, 15}) {
        double offset = 0, below = 0;
        for (int program = 0; program < 128; program += 5) {
            auto s = start(set);
            std::vector<float> b(2 * 9600);
            s->message(0, 0xC0, uint8_t(program), 0);
            s->message(0, 0x90, 96, 110);
            s->render(b.data(), 4800);
            s->render(b.data(), 9600);
            double mean = 0, power = 0, low = 0;
            for (int i = 0; i < 9600; ++i) mean += b[2 * i] / 9600, power += double(b[2 * i]) * b[2 * i];
            // Tones below the note played can only come from aliasing.
            for (int hz = 100; hz < 900; hz += 5) {
                const double w = 6.283185307179586 * hz / 48000, k = 2 * std::cos(w);
                double x = 0, y = 0;
                for (int i = 0; i < 9600; ++i) {
                    const double window = 0.5 - 0.5 * std::cos(6.283185307179586 * i / 9600);
                    const double z = b[2 * i] * window + k * x - y;
                    y = x;
                    x = z;
                }
                low += (x * x + y * y - k * x * y) / 9600;
            }
            offset = std::max(offset, std::abs(mean));
            below = std::max(below, low / std::max(power, 1e-9));
        }
        CHECK(offset < 0.002);
        CHECK(below < 0.004);

        // How much is asked for at once makes no more than a slight difference.
        auto one = start(set), many = start(set);
        std::vector<float> a(2 * 12800), c(2 * 12800);
        for (Synth* s : {one.get(), many.get()}) s->message(0, 0x90, 60, 110);
        one->render(a.data(), 12800);
        for (int i = 0; i < 100; ++i) many->render(c.data() + i * 256, 128);
        float apart = 0;
        for (size_t i = 0; i < a.size(); ++i) apart = std::max(apart, std::abs(a[i] - c[i]));
        CHECK(apart < 1e-6f);

        // A drum hit again takes over without a jump.
        auto s = start(set);
        std::vector<float> d(2 * 1024);
        s->message(9, 0x99, 36, 110);
        s->render(d.data(), 1024);
        const float last = d[2 * 1023];
        s->message(9, 0x99, 36, 110);
        s->render(d.data(), 64);
        CHECK(std::abs(d[0] - last) < 0.02f);
    }
    CHECK(matchingDrums(InstrumentSet::Famicom) == DrumSet::Famicom && matchingDrums(InstrumentSet::X16) == DrumSet::X16);
    CHECK(matchingDrums(InstrumentSet::Commodore64) == DrumSet::Commodore64 &&
          matchingDrums(InstrumentSet::MasterSystem) == DrumSet::MasterSystem);
    CHECK(matchingDrums(InstrumentSet::Triangle) == DrumSet::Standard && matchingDrums(InstrumentSet::Custom) == DrumSet::Standard);
    // Closing the hi-hat ends the open one; resetting the controllers lets go of the pressure.
    auto s = start(3);
    std::vector<float> b(2 * 4800);
    s->message(9, 0x99, 46, 110);
    s->render(b.data(), 480);
    s->message(9, 0x99, 42, 110);
    s->render(b.data(), 960);
    CHECK(s->activeVoices() == 1);
}

static void editingAndSaving() {
    Track t;
    t.at(0, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(0, {0xC0, 24}).at(0, {0x90, 60, 80}).at(480, {0x80, 60, 0})
     .at(0, {0xFF, 0x51, 3, 0x07, 0xA1, 0x20}).at(480, {0x91, 64, 90}).at(480, {0x81, 64, 0});
    const auto song = t.song();
    auto notes = songNotes(*song);
    const Song same = parseMidi(writeMidi(withNotes(*song, notes)));
    const auto back = songNotes(same);
    CHECK(back.size() == notes.size() && same.tempos.size() == 2 && same.timeBase == 480);
    for (size_t i = 0; i < back.size() && i < notes.size(); ++i)
        CHECK(back[i].key == notes[i].key && back[i].channel == notes[i].channel &&
              std::abs(back[i].start - notes[i].start) < 0.002f && std::abs(back[i].end - notes[i].end) < 0.002f);
    CHECK(std::abs(same.duration - song->duration) < 0.002);

    notes.erase(notes.begin());
    notes.push_back({4.0f, 5.0f, 17, 72, 100});  // on the second port, past the old end
    const Song changed = parseMidi(writeMidi(withNotes(*song, notes)));
    const auto after = songNotes(changed);
    CHECK(after.size() == 2 && after[1].channel == 17 && after[1].key == 72);
    CHECK(std::abs(changed.duration - 5.0) < 0.002);
}

static void mixing() {
    Track t;
    t.at(0, {0xC0, 80}).at(0, {0x90, 69, 40}).at(0, {0x91, 57, 40}).at(1920, {0x80, 69, 0}).at(0, {0x81, 57, 0});
    const auto song = t.song();
    Synth source;
    Settings s = source.settings();
    s.detuneCents = 0;
    s.reverb = 0;
    source.setSettings(s);

    auto loud = [&](const Settings& cfg) {
        Player p;
        p.synth.setSettings(cfg);
        p.load(song);
        p.synth.setMute(1, true);
        p.play();
        return rms(p, 1.0);
    };
    const double flat = loud(s);
    Settings boosted = s;
    boosted.eq[2] = 9;  // the 1 kHz band
    CHECK(loud(boosted) > flat * 1.2);
    Settings shifted = s;
    shifted.transpose = 12;
    Synth up;
    up.setSettings(shifted);
    up.message(0, 0xC0, 80, 0);
    up.message(0, 0x90, 57, 100);
    CHECK(std::abs(pitch(up) - 440) <= 4);

    const float gain = loudnessGain(song, source);
    CHECK(gain > 1.2f && gain < 10.0f);  // two quiet notes are brought up

    const auto folder = std::filesystem::temp_directory_path() / "chipwrite-stems";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    CHECK(exportStems(song, source, folder.string(), "song", "wav") == 2);
    int files = 0;
    for (const auto& f : std::filesystem::directory_iterator(folder)) files += std::filesystem::file_size(f) > 4000;
    CHECK(files == 2);
    std::filesystem::remove_all(folder);

    const std::string presets = (std::filesystem::temp_directory_path() / "chipwrite-presets").string();
    std::filesystem::remove_all(presets);
    SoundPreset p;
    p.synth = boosted;
    p.synth.transpose = -3;
    p.channelEngine.fill(-1);
    p.channelEngine[4] = 2;
    CHECK(presetName(" ../a:b. ") == "ab" && !savePreset(presets, "../x", p));
    CHECK(savePreset(presets, "mine", p) && listPresets(presets) == std::vector<std::string>{"mine"});
    SoundPreset q;
    CHECK(loadPreset(presets, "mine", q) && q.synth.transpose == -3 && q.synth.eq[2] == 9 && q.channelEngine[4] == 2);
    deletePreset(presets, "mine");
    CHECK(listPresets(presets).empty() && !loadPreset(presets, "mine", q));
    std::filesystem::remove_all(presets);
}

static void composing() {
    const Song blank = newSong(120, 2);
    CHECK(std::abs(blank.duration - 4.0) < 1e-9 && blank.events.empty());
    std::vector<Note> notes = {{0.0f, 0.5f, 2, 60, 90}, {1.0f, 1.5f, 2, 64, 30}};
    Song song = withProgram(withNotes(blank, notes), 2, 33);
    CHECK(std::abs(song.duration - 4.0) < 1e-9 && programOf(song, 2) == 33 && programOf(song, 0) == 0);
    song = withProgram(song, 2, 40);  // replaces, not adds
    const Song back = parseMidi(writeMidi(song));
    CHECK(programOf(back, 2) == 40 && back.lyrics.empty() && std::abs(back.duration - 4.0) < 0.002);
    CHECK(songNotes(back).size() == 2 && songNotes(back)[1].velocity == 30);

    const Song fast = withTempo(back, 240);
    CHECK(std::abs(fast.duration - 2.0) < 0.002 && std::abs(songNotes(fast)[1].start - 0.5f) < 0.002f);
    CHECK(std::abs(parseMidi(writeMidi(fast)).tempos.front().bpm - 240) < 0.1);

    Player p;  // a looped section never runs past its end
    p.load(std::make_shared<const Song>(back));
    p.loopFrom = 1;
    p.loopTo = 2;
    p.play();
    rms(p, 5.0);
    CHECK(p.playing() && p.position() >= 1 && p.position() <= 2.001);
}

static void instruments() {
    InstrumentPack pack;
    pack.name = "test";
    UserInstrument u = instrumentFrom(0);
    u.name = "Blip\nsneaky=1";
    u.arp = {0, 4, 7};
    u.arpLength = 3;
    u.vibrato = 0.5f;
    u.octave = -1;
    pack.instruments[0] = u;
    const std::string path = "pack-test/test.cwpack";
    CHECK(savePack(pack, path));
    const auto back = loadPack(path);
    CHECK(back && back->name == "test" && back->instruments.size() == 1);
    const UserInstrument* b = back ? back->find(0) : nullptr;
    CHECK(b && b->arpLength == 3 && b->arp[2] == 7 && b->octave == -1 && b->wave == u.wave);
    CHECK(b && b->name == "Blip sneaky=1" && std::abs(b->vibrato - 0.5f) < 0.001f);
    CHECK(!loadPack("pack-test/missing.cwpack"));

    // The pack's instrument changes what program 0 sounds like, and nothing else.
    auto play = [&](std::shared_ptr<const InstrumentPack> with, int program) {
        Synth synth(48000);
        Settings s;
        s.pack = std::move(with);
        synth.setSettings(s);
        synth.message(0, 0xC0, uint8_t(program), 0);
        synth.message(0, 0x90, 60, 100);
        std::vector<float> out(9600);
        synth.render(out.data(), 4800);
        return out;
    };
    CHECK(play(back, 0) != play(nullptr, 0));
    CHECK(play(back, 40) == play(nullptr, 40));
    std::filesystem::remove_all("pack-test");
}

static void libraryAndFading() {
    std::filesystem::create_directories("lib-test/sub");
    Song song = withNotes(newSong(120, 1), {{0.0f, 1.9f, 0, 60, 100}});
    saveMidi(song, "lib-test/One.mid");
    saveMidi(song, "lib-test/sub/two.mid");
    std::ofstream("lib-test/notes.txt") << "not a song";
    std::ofstream("lib-test/broken.mid") << "not a song either";

    Library library;
    library.folders = {"lib-test"};
    library.update(scanFolders(library.folders, library));
    CHECK(library.tracks.size() == 2 && std::abs(library.tracks[0].seconds - 2) < 0.1f);
    CHECK(matches(library.tracks[0].path, "lib ONE") && !matches(library.tracks[0].path, "two"));
    const std::string first = library.tracks[0].path;
    library.played(first);
    library.find(first)->favourite = true;
    CHECK(library.save("lib-test/library.txt"));
    Library back;
    CHECK(back.load("lib-test/library.txt") && back.folders == library.folders && back.tracks.size() == 2);
    CHECK(back.find(first) && back.find(first)->plays == 1 && back.find(first)->favourite);

    std::filesystem::remove("lib-test/One.mid");  // a favourite is kept for when it comes back
    std::filesystem::remove("lib-test/sub/two.mid");
    back.update(scanFolders(back.folders, back));
    CHECK(back.tracks.size() == 1 && !back.tracks[0].present && back.tracks[0].favourite);
    std::filesystem::remove_all("lib-test");

    // A crossfade ends after its length; gapless ends when the old song does.
    auto shared = std::make_shared<const Song>(song);
    for (double seconds : {0.5, 0.0}) {
        Player player;
        player.load(shared);
        player.play();
        rms(player, 1.0);
        Crossfader fader;
        fader.begin(player, seconds);
        player.load(shared);
        player.play();
        std::vector<float> buffer(2 * 4800);
        int blocks = 0;
        for (; fader.active() && blocks < 200; ++blocks) {
            player.render(buffer.data(), 4800);
            fader.mix(buffer.data(), 4800);
        }
        CHECK(seconds > 0 ? blocks >= 5 && blocks <= 6 : blocks > 8 && blocks < 100);
    }
}

// Loudness of a stretch of a module, and how often it crosses upwards.
static std::pair<double, double> listen(Tune& tune, double seconds) {
    std::vector<float> buffer(size_t(48000 * seconds) * 2);
    tune.render(buffer.data(), int(buffer.size() / 2), 1);
    double sum = 0, mean = 0;
    for (size_t i = 0; i < buffer.size(); i += 2) mean += buffer[i] + buffer[i + 1];
    mean /= double(buffer.size() / 2);
    int crossings = 0;
    bool above = false;
    for (size_t i = 0; i < buffer.size(); i += 2) {
        const double v = buffer[i] + buffer[i + 1] - mean;
        sum += v * v;
        if (!above && v > 0.02) { above = true; ++crossings; }
        if (above && v < -0.02) above = false;
    }
    return {std::sqrt(sum / double(buffer.size() / 2)), crossings / seconds};
}

static void be16(std::vector<uint8_t>& d, int v) { d.push_back(uint8_t(v >> 8)); d.push_back(uint8_t(v)); }
static void le16(std::vector<uint8_t>& d, int v) { d.push_back(uint8_t(v)); d.push_back(uint8_t(v >> 8)); }
static void le32(std::vector<uint8_t>& d, int v) { le16(d, v); le16(d, v >> 16); }

// One 64-row pattern, one looping square wave of 32 samples, note C-2 (428).
static std::vector<uint8_t> tinyMod() {
    std::vector<uint8_t> d(20, 0);
    for (int i = 0; i < 31; ++i) {
        d.insert(d.end(), 22, 0);
        be16(d, i ? 0 : 16);  // length in words
        d.push_back(0);
        d.push_back(i ? 0 : 64);
        be16(d, 0);
        be16(d, i ? 1 : 16);
    }
    d.push_back(1);
    d.push_back(0);
    d.insert(d.end(), 128, 0);
    for (char c : std::string("M.K.")) d.push_back(uint8_t(c));
    std::vector<uint8_t> pattern(64 * 4 * 4, 0);
    pattern[0] = 0x01;  // period 428, instrument 1
    pattern[1] = 0xAC;
    pattern[2] = 0x10;
    d.insert(d.end(), pattern.begin(), pattern.end());
    for (int i = 0; i < 32; ++i) d.push_back(uint8_t(i < 16 ? 100 : -100));
    return d;
}

// The same idea as XM: note 49 (C-4) on a looping 32-sample square.
static std::vector<uint8_t> tinyXm() {
    std::vector<uint8_t> d;
    for (char c : std::string("Extended Module: tiny")) d.push_back(uint8_t(c));
    d.resize(37, ' ');
    d.push_back(0x1A);
    d.resize(58, ' ');
    le16(d, 0x0104);
    le32(d, 276);
    for (int v : {1, 0, 2, 1, 1, 1, 6, 125}) le16(d, v);  // length, restart, channels...
    d.resize(60 + 276, 0);
    le32(d, 9);
    d.push_back(0);
    le16(d, 32);
    le16(d, 3 + 2 * 32 - 1);  // packed size
    d.insert(d.end(), {0x83, 49, 1, 0x80});
    for (int i = 0; i < 2 * 32 - 2; ++i) d.push_back(0x80);
    const size_t start = d.size();
    le32(d, 263);
    d.resize(start + 27, 0);
    le16(d, 1);
    le32(d, 40);
    d.resize(start + 263, 0);
    le32(d, 32);
    le32(d, 0);
    le32(d, 32);
    d.insert(d.end(), {64, 0, 1, 128, 0, 0});
    d.resize(d.size() + 22, 0);
    int last = 0;
    for (int i = 0; i < 32; ++i) {
        const int v = i < 16 ? 100 : -100;
        d.push_back(uint8_t(v - last));
        last = v;
    }
    return d;
}

// A 6502 program: init starts a 440 Hz square on pulse 1, play does nothing.
static std::vector<uint8_t> tinyNsf() {
    std::vector<uint8_t> d(0x80, 0);
    const char magic[] = {'N', 'E', 'S', 'M', 0x1A, 1, 3, 2};
    std::copy(magic, magic + 8, d.begin());
    d[9] = 0x80;   // load 0x8000
    d[11] = 0x80;  // init 0x8000
    const int count = 253;  // 1789773 / (16 * (count + 1)) = 440 Hz
    std::vector<uint8_t> code;
    auto store = [&](int value, int at) {
        code.insert(code.end(), {0xA9, uint8_t(value), 0x8D, uint8_t(at), uint8_t(at >> 8)});
    };
    store(0x01, 0x4015);
    store(0xBF, 0x4000);  // half duty, constant volume 15
    store(0x08, 0x4001);
    store(count, 0x4002);
    code.insert(code.end(), {0x20, 0x00, 0x00, 0x60});  // JSR (patched), RTS
    const size_t call = code.size() - 3;
    const int sub = 0x8000 + int(code.size());
    // A loop with arithmetic: X = 8 - 8, so the high timer byte written is 0.
    code.insert(code.end(), {0xA2, 0x08, 0xCA, 0xD0, 0xFD, 0x8A, 0x09, 0x08, 0x8D, 0x03, 0x40, 0x60});
    code[call] = uint8_t(sub);
    code[call + 1] = uint8_t(sub >> 8);
    d[13] = 0x80;
    d[12] = uint8_t(call + 2);  // play: the RTS
    d.insert(d.end(), code.begin(), code.end());
    return d;
}

// A Game Boy program doing the same on square 2.
static std::vector<uint8_t> tinyGbs() {
    std::vector<uint8_t> d(0x70, 0);
    const char magic[] = {'G', 'B', 'S', 1, 1, 1};
    std::copy(magic, magic + 6, d.begin());
    d[7] = 0x04;   // load 0x400
    d[9] = 0x04;   // init 0x400
    d[13] = 0xE0;  // stack 0xE000
    std::vector<uint8_t> code;
    auto store = [&](int value, int reg) { code.insert(code.end(), {0x3E, uint8_t(value), 0xE0, uint8_t(reg)}); };
    store(0x80, 0x16);
    store(0xF0, 0x17);
    const int f = 2048 - 298;  // 131072 / 298 = 440 Hz
    store(f & 255, 0x18);
    // B = 3; A = 0; three times A += 2; A -= 6 (zero); A |= 0x80 | high bits.
    code.insert(code.end(), {0x06, 0x03, 0xAF, 0xC6, 0x02, 0x05, 0x20, 0xFB, 0xD6, 0x06,
                             0xF6, uint8_t(0x80 | f >> 8), 0xE0, 0x19, 0xC9});
    d[10] = uint8_t(code.size() - 1);  // play: the RET
    d[11] = 0x04;
    d.insert(d.end(), code.begin(), code.end());
    return d;
}

static void put16(std::vector<uint8_t>& d, size_t at, int v) { d[at] = uint8_t(v); d[at + 1] = uint8_t(v >> 8); }
static void put32(std::vector<uint8_t>& d, size_t at, int v) { put16(d, at, v); put16(d, at + 2, v >> 16); }
static void putText(std::vector<uint8_t>& d, size_t at, const std::string& s) { std::copy(s.begin(), s.end(), d.begin() + std::ptrdiff_t(at)); }

// The same tune as tinyMod for Scream Tracker: C-4 on a 32-sample square.
static std::vector<uint8_t> tinyS3m() {
    std::vector<uint8_t> d(0x200, 0);
    putText(d, 0, "tiny");
    putText(d, 0x2C, "SCRM");
    put16(d, 0x20, 2);  // orders, samples, patterns
    put16(d, 0x22, 1);
    put16(d, 0x24, 1);
    put16(d, 0x28, 0x1320);
    put16(d, 0x2A, 2);  // unsigned samples
    d[0x30] = 64;
    d[0x31] = 6;
    d[0x32] = 125;
    d[0x33] = 0xB0;
    std::fill(d.begin() + 0x41, d.begin() + 0x60, uint8_t(255));
    d[0x61] = 255;  // end of the order list
    put16(d, 0x62, 0x10);
    put16(d, 0x64, 0x18);
    d[0x100] = 1;
    put16(d, 0x10E, 0x1E);
    put32(d, 0x110, 32);
    put32(d, 0x118, 32);
    d[0x11C] = 64;
    d[0x11F] = 1;
    put32(d, 0x120, 8363);
    const std::vector<uint8_t> row = {0x20, 0x40, 1, 0};
    std::copy(row.begin(), row.end(), d.begin() + 0x182);
    for (size_t i = 0; i < 32; ++i) d[0x1E0 + i] = uint8_t(i < 16 ? 228 : 28);
    return d;
}

// And for Impulse Tracker, with an instrument, an envelope and a packed sample.
static std::vector<uint8_t> tinyIt() {
    std::vector<uint8_t> d(0x600, 0);
    putText(d, 0, "IMPMtiny");
    for (size_t at : {0x20u, 0x22u, 0x24u, 0x26u}) put16(d, at, 1);
    put16(d, 0x2A, 0x214);
    put16(d, 0x2C, 1 | 4 | 8);
    d[0x30] = 128;
    d[0x31] = 48;
    d[0x32] = 6;
    d[0x33] = 125;
    std::fill(d.begin() + 0x40, d.begin() + 0x80, uint8_t(32));
    std::fill(d.begin() + 0x80, d.begin() + 0xC0, uint8_t(64));
    put32(d, 0xC1, 0x100);
    put32(d, 0xC5, 0x400);
    put32(d, 0xC9, 0x500);
    putText(d, 0x100, "IMPI");
    d[0x118] = 128;
    d[0x119] = 128;
    for (size_t n = 0; n < 120; ++n) d[0x140 + n * 2] = uint8_t(n), d[0x141 + n * 2] = 1;
    d[0x230] = 1 | 4;  // an envelope that sustains at its first point
    d[0x231] = 2;
    d[0x236] = 64;
    put16(d, 0x23A, 20);
    putText(d, 0x400, "IMPS");
    d[0x411] = 64;
    d[0x412] = 1 | 8 | 16;
    d[0x413] = 64;
    d[0x42E] = 1;
    put32(d, 0x430, 32);
    put32(d, 0x438, 32);
    put32(d, 0x43C, 8363);
    put32(d, 0x448, 0x580);
    put16(d, 0x500, 5);
    put16(d, 0x502, 64);
    const std::vector<uint8_t> row = {0x81, 3, 60, 1, 0};
    std::copy(row.begin(), row.end(), d.begin() + 0x508);
    // 100, then 15 times no change, then -200, then no change; narrow where it can be.
    size_t bit = 0x582 * 8;
    auto bits = [&](int v, int n) {
        for (int i = 0; i < n; ++i, ++bit) d[bit / 8] |= uint8_t((v >> i & 1) << (bit & 7));
    };
    bits(0x107, 9);  // to 8 bits
    bits(100, 8);
    bits(125, 8);  // to 2 bits
    for (int i = 0; i < 15; ++i) bits(0, 2);
    bits(2, 2);  // back to 8
    bits(6, 3);
    bits(56, 8);
    bits(125, 8);
    for (int i = 0; i < 15; ++i) bits(0, 2);
    put16(d, 0x580, int(bit / 8 + 1 - 0x582));
    return d;
}

// A Mega Drive log: 440 Hz on the square-wave chip, or on an FM channel.
static std::vector<uint8_t> tinyVgm(bool fm) {
    std::vector<uint8_t> d(0x40, 0);
    putText(d, 0, "Vgm ");
    put32(d, 8, 0x150);
    put32(d, 0x0C, fm ? 0 : 3579545);
    put32(d, 0x2C, fm ? 7670453 : 0);
    put32(d, 0x34, 0x0C);
    put32(d, 0x18, 44100 * 3);
    auto reg = [&](int at, int v) { d.insert(d.end(), {0x52, uint8_t(at), uint8_t(v)}); };
    if (fm) {
        reg(0xB0, 7);  // all four operators heard; three are turned down
        reg(0xB4, 0xC0);
        reg(0x30, 1);
        for (int op : {0x44, 0x48, 0x4C}) reg(op, 127);
        reg(0x40, 0);
        reg(0x50, 31);
        reg(0x80, 0x0F);
        reg(0xA4, 4 << 3 | 1083 >> 8);
        reg(0xA0, 1083 & 255);
        reg(0x28, 0xF0);
    } else {
        for (int v : {0x80 | (254 & 15), 254 >> 4, 0x90, 0xBF, 0xDF, 0xFF}) d.insert(d.end(), {0x50, uint8_t(v)});
    }
    for (int i = 0; i < 3; ++i) d.insert(d.end(), {0x61, 0x44, 0xAC});  // a second each
    d.push_back(0x66);
    return d;
}

// A sound-unit snapshot whose program copies a table into the sound chip.
static std::vector<uint8_t> tinySpc() {
    std::vector<uint8_t> d(0x10200, 0);
    putText(d, 0, "SNES-SPC700 Sound File Data v0.30");
    d[0x23] = 26;
    putText(d, 0x2E, "tiny");
    putText(d, 0xA9, "3");
    d[0x26] = 0x02;  // starts at 0x200
    d[0x2B] = 0xEF;
    const size_t ram = 0x100;
    const std::vector<uint8_t> code = {0xCD, 0x00, 0xF5, 0x00, 0x05, 0x30, 0x0A, 0xC4, 0xF2, 0x3D,
                                       0xF5, 0x00, 0x05, 0xC4, 0xF3, 0x3D, 0x2F, 0xF0, 0x2F, 0xFE};
    std::copy(code.begin(), code.end(), d.begin() + std::ptrdiff_t(ram + 0x200));
    const std::vector<uint8_t> table = {0x0C, 127, 0x1C, 127, 0x00, 127, 0x01, 127, 0x02, 1802 & 255, 0x03, 1802 >> 8,
                                        0x07, 127, 0x5D, 3,   0x6C, 0x20, 0x4C, 1, 0xFF};
    std::copy(table.begin(), table.end(), d.begin() + std::ptrdiff_t(ram + 0x500));
    put16(d, ram + 0x300, 0x400);
    put16(d, ram + 0x302, 0x400);
    d[ram + 0x400] = 0xC0;  // two blocks of 16: high, then low, for ever
    d[ram + 0x409] = 0xC3;
    for (size_t i = 1; i < 9; ++i) d[ram + 0x400 + i] = 0x77, d[ram + 0x409 + i] = 0x99;
    return d;
}

static void modules() {
    struct Case { std::vector<uint8_t> data; const char* format; double hz; };
    // MOD: 8287 Hz class clock / 32 samples; XM C-4: 8363 / 32.
    for (const Case& c : {Case{tinyMod(), "MOD", 261.3}, Case{tinyXm(), "XM", 261.3},
                          Case{tinyNsf(), "NSF", 440}, Case{tinyGbs(), "GBS", 440},
                          Case{tinyS3m(), "S3M", 261.3}, Case{tinyIt(), "IT", 261.3}, Case{tinySpc(), "SPC", 440},
                          Case{tinyVgm(false), "VGM", 440.4}, Case{tinyVgm(true), "VGM", 440.1}}) {
        const auto module = parseModule(c.data);
        CHECK(module && module->format == c.format);
        if (!module) continue;
        const auto tune = module->open(48000, module->firstTrack);
        tune->setCapture(true);
        const auto [loud, hz] = listen(*tune, 0.5);
        CHECK(loud > 0.02);
        CHECK(std::abs(hz - c.hz) < c.hz * 0.03);
        std::vector<float> trace;
        bool traced = false;
        for (int ch = 0; ch < tune->channels(); ++ch) traced |= tune->trace(ch, 900, trace);
        CHECK(traced);
        for (int ch = 0; ch < tune->channels(); ++ch) tune->setMute(ch, true);
        CHECK(listen(*tune, 0.1).first < 1e-6);

        // Through the player: seeking both ways, ending, and damaged copies.
        Player player;
        player.load(std::make_shared<const Song>(trackOf(module, module->firstTrack)));
        CHECK(player.tune() && player.duration() > 1);
        player.play();
        CHECK(rms(player, 0.5) > 0.01);
        player.seek(2);
        player.seek(1);
        CHECK(std::abs(player.position() - 1) < 1e-9 && rms(player, 0.2) > 0.01);
        player.seek(player.duration() - 0.1);
        rms(player, 0.5);
        CHECK(!player.playing() && player.finished());
        for (size_t length = 0; length < c.data.size(); length += 7) {
            std::vector<uint8_t> cut(c.data.begin(), c.data.begin() + length);
            try {
                if (const auto m = parseModule(cut)) listen(*m->open(8000, 0), 0.05);
            } catch (const std::runtime_error&) {
            }
        }
    }
    CHECK(!parseModule(std::vector<uint8_t>(2000, 7)));
    // Random damage must not crash the readers or players.
    uint32_t random = 12345;
    for (const auto& data : {tinyMod(), tinyXm(), tinyNsf(), tinyGbs(), tinyS3m(), tinyIt(), tinySpc(), tinyVgm(false), tinyVgm(true)})
        for (int round = 0; round < 200; ++round) {
            std::vector<uint8_t> bad = data;
            for (int k = 0; k < 8; ++k) {
                random = random * 1664525 + 1013904223;
                bad[(random >> 8) % bad.size()] ^= uint8_t(random);
            }
            try {
                if (const auto m = parseModule(bad)) listen(*m->open(8000, 0), 0.02);
            } catch (const std::exception&) {
            }
        }
}

// The sound chips a cartridge could add to the NES, each at about 440 Hz.
static void cartridgeChips() {
    struct Case { int chip; std::vector<std::pair<int, int>> writes; double hz; };
    std::vector<std::pair<int, int>> disk = {{0x4089, 0x80}}, namco = {{0xF800, 0x80}};
    for (int i = 0; i < 64; ++i) disk.push_back({0x4040 + i, i < 32 ? 63 : 0});
    for (auto w : {std::pair{0x4089, 0}, {0x4080, 0xA0}, {0x4087, 0x80}, {0x4082, 0x07}, {0x4083, 0x04}}) disk.push_back(w);
    for (int i = 0; i < 16; ++i) namco.push_back({0x4800, i < 8 ? 0xFF : 0});  // a wave of 32 steps
    const int step = int(440 * 15.0 * 65536 * 32 / 1789773);
    namco.push_back({0xF800, 0x80 | 0x78});
    for (int v : {step & 255, 0, step >> 8 & 255, 0, (256 - 32) | step >> 16, 0, 0, 0x0F}) namco.push_back({0x4800, v});
    // A plain sine as the song's own instrument: 290 in octave 4 is A.
    std::vector<std::pair<int, int>> konami;
    for (auto [reg, v] : {std::pair{0, 0x21}, {1, 0x21}, {2, 0x3F}, {3, 0}, {4, 0xF0}, {5, 0xF0}, {6, 0x0F}, {7, 0x0F},
                          {0x30, 0}, {0x10, 290 & 255}, {0x20, 0x19}}) {
        konami.push_back({0x9010, reg});
        konami.push_back({0x9030, v});
    }
    {   // Every built-in instrument sounds, stays in range, and ends when let go.
        for (int instrument = 1; instrument < 16; ++instrument) {
            Vrc7 chip;
            auto set = [&](int reg, int v) { chip.select(uint8_t(reg)); chip.write(uint8_t(v)); };
            auto peak = [&](int samples) {
                float most = 0, value[6];
                for (int i = 0; i < samples; ++i) {
                    chip.render(value, Vrc7::kRate / 48000);
                    for (float v : value) most = std::max(most, std::abs(v));
                }
                return most;
            };
            CHECK(peak(1000) == 0);
            set(0x35, instrument << 4);
            set(0x15, 290 & 255);
            set(0x25, 0x19);
            const float loud = peak(24000);
            CHECK(loud > 0.2f && loud <= 1.0f);
            set(0x25, 0x09);
            peak(48000 * 6);
            CHECK(peak(1000) < 0.01f);
        }
    }
    const std::vector<Case> cases = {
        {2, konami, 440},                                                                             // VRC7
        {1, {{0x9000, 0x7F}, {0x9001, 253}, {0x9002, 0x80}}, 440},                                   // VRC6
        {4, disk, 440.1},                                                                             // Disk System
        {8, {{0x5015, 1}, {0x5000, 0xBF}, {0x5002, 253}, {0x5003, 8}}, 440},                         // MMC5
        {16, namco, 440},                                                                             // Namco
        {32, {{0xC000, 7}, {0xE000, 0x3E}, {0xC000, 0}, {0xE000, 127}, {0xC000, 8}, {0xE000, 15}}, 440.4}};  // 5B
    for (const Case& c : cases) {
        std::vector<uint8_t> d(0x80, 0);
        const char magic[] = {'N', 'E', 'S', 'M', 0x1A, 1, 1, 1};
        std::copy(magic, magic + 8, d.begin());
        d[9] = d[11] = d[13] = 0x80;
        d[0x7B] = uint8_t(c.chip);
        for (const auto& [at, v] : c.writes) d.insert(d.end(), {0xA9, uint8_t(v), 0x8D, uint8_t(at), uint8_t(at >> 8)});
        put16(d, 12, 0x8000 + int(d.size() - 0x80));
        d.push_back(0x60);
        const auto module = parseModule(d);
        CHECK(module != nullptr);
        if (!module) continue;
        const auto [loud, hz] = listen(*module->open(48000, 0), 0.5);
        if (loud < 0.02 || std::abs(hz - c.hz) > c.hz * 0.03) {
            ++failures;
            std::printf("FAIL cartridge chip %d: level %.4f, %.1f Hz\n", c.chip, loud, hz);
        }
    }
}

static void compressedFiles() {
    const std::vector<uint8_t> packed = {
        31, 139, 8, 0, 0, 0, 0, 0, 2, 255, 37, 151, 75, 118, 196, 32, 12, 4, 47, 228, 5, 32, 64, 210, 227, 52,
        120, 108, 223, 255, 8, 169, 38, 59, 133, 96, 104, 244, 173, 41, 87, 89, 245, 242, 213, 175, 119, 229,
        85, 199, 170, 243, 170, 191, 213, 198, 213, 108, 217, 188, 218, 94, 61, 47, 171, 107, 246, 203, 98,
        69, 189, 236, 91, 181, 148, 171, 207, 85, 91, 189, 250, 179, 106, 239, 215, 232, 124, 152, 215, 184,
        87, 205, 121, 205, 182, 26, 39, 204, 228, 156, 121, 121, 89, 45, 242, 114, 95, 214, 250, 229, 47, 199,
        214, 43, 198, 234, 156, 18, 191, 213, 123, 189, 210, 86, 143, 126, 229, 94, 163, 229, 181, 235, 26,
        62, 175, 29, 107, 114, 202, 254, 214, 228, 175, 123, 46, 231, 127, 247, 179, 156, 157, 191, 190, 130,
        239, 126, 247, 74, 78, 121, 218, 74, 206, 124, 18, 101, 92, 241, 242, 164, 194, 141, 175, 175, 90, 17,
        240, 190, 72, 229, 164, 143, 215, 53, 228, 125, 191, 85, 13, 181, 181, 152, 196, 119, 140, 189, 234,
        224, 53, 181, 86, 222, 193, 137, 181, 6, 70, 104, 133, 231, 58, 143, 175, 141, 7, 7, 190, 168, 141,
        39, 39, 174, 169, 214, 87, 43, 156, 91, 237, 94, 173, 202, 113, 93, 15, 47, 236, 233, 60, 221, 10, 95,
        13, 30, 223, 11, 231, 12, 199, 25, 58, 121, 188, 171, 77, 173, 204, 177, 154, 107, 207, 196, 223, 161,
        175, 220, 86, 75, 157, 227, 123, 217, 57, 57, 234, 178, 170, 187, 34, 228, 61, 246, 196, 183, 204,
        164, 39, 231, 178, 46, 133, 249, 224, 81, 157, 188, 251, 50, 215, 43, 246, 189, 44, 244, 174, 187, 45,
        75, 189, 244, 78, 220, 157, 10, 109, 89, 93, 190, 168, 63, 98, 110, 67, 43, 47, 33, 192, 91, 245, 33,
        36, 19, 247, 213, 135, 160, 56, 254, 172, 47, 97, 145, 127, 235, 75, 96, 10, 254, 174, 31, 161, 193,
        11, 24, 177, 134, 17, 143, 250, 125, 107, 176, 251, 106, 101, 174, 161, 120, 181, 242, 16, 62, 173,
        212, 190, 70, 178, 167, 213, 123, 205, 194, 87, 173, 53, 66, 202, 57, 173, 37, 9, 197, 201, 56, 105,
        205, 193, 93, 205, 156, 48, 115, 123, 179, 119, 205, 64, 79, 235, 99, 121, 65, 97, 235, 63, 66, 175,
        147, 135, 45, 231, 61, 24, 123, 249, 224, 93, 109, 214, 229, 206, 75, 219, 140, 229, 201, 219, 219,
        252, 72, 82, 157, 236, 115, 69, 195, 63, 205, 31, 114, 5, 143, 181, 32, 105, 38, 62, 108, 113, 175, 8,
        37, 119, 146, 56, 242, 115, 203, 92, 124, 173, 116, 47, 43, 241, 20, 134, 147, 83, 68, 167, 109, 10,
        35, 136, 87, 187, 135, 18, 95, 71, 223, 63, 37, 154, 214, 126, 100, 80, 233, 218, 246, 35, 133, 202,
        212, 151, 79, 85, 250, 233, 176, 135, 36, 170, 231, 252, 135, 44, 170, 77, 87, 190, 164, 17, 73, 199,
        190, 151, 60, 170, 83, 194, 62, 170, 135, 8, 115, 222, 119, 171, 170, 184, 131, 240, 99, 25, 47, 178,
        66, 90, 183, 193, 35, 173, 146, 216, 188, 75, 245, 232, 74, 101, 92, 97, 149, 228, 54, 121, 199, 26,
        250, 172, 227, 48, 107, 39, 193, 241, 161, 25, 250, 44, 113, 171, 25, 250, 122, 197, 211, 214, 171,
        178, 94, 119, 116, 244, 225, 25, 173, 161, 175, 7, 33, 34, 37, 40, 5, 206, 198, 66, 223, 48, 2, 73,
        186, 97, 41, 182, 54, 209, 55, 66, 107, 142, 190, 121, 246, 57, 250, 166, 233, 219, 64, 223, 60, 231,
        133, 171, 31, 232, 142, 64, 159, 159, 123, 19, 125, 222, 165, 37, 127, 170, 41, 233, 219, 232, 243,
        148, 230, 141, 190, 56, 239, 184, 235, 41, 52, 214, 110, 244, 197, 121, 239, 141, 190, 44, 242, 193,
        111, 170, 250, 228, 151, 159, 234, 80, 137, 111, 15, 250, 82, 254, 179, 135, 74, 44, 85, 189, 234,
        165, 20, 139, 252, 108, 47, 181, 88, 28, 223, 219, 71, 49, 158, 120, 216, 71, 53, 86, 171, 90, 163,
        28, 171, 226, 214, 11, 245, 168, 75, 176, 40, 200, 166, 248, 246, 106, 234, 100, 106, 119, 117, 99,
        41, 15, 122, 171, 212, 118, 213, 190, 22, 88, 202, 150, 222, 62, 44, 158, 121, 117, 155, 42, 120, 238,
        232, 246, 96, 81, 171, 23, 45, 6, 75, 153, 215, 59, 250, 120, 26, 223, 14, 244, 13, 229, 103, 31, 167,
        77, 158, 150, 138, 190, 161, 44, 238, 19, 125, 84, 10, 251, 166, 218, 133, 114, 189, 59, 250, 112, 26,
        231, 57, 250, 78, 69, 244, 64, 159, 15, 252, 215, 3, 125, 174, 186, 233, 137, 62, 60, 201, 183, 137,
        190, 80, 117, 245, 252, 212, 131, 117, 199, 70, 95, 170, 6, 251, 70, 95, 14, 226, 214, 111, 244, 165,
        42, 181, 223, 183, 26, 15, 241, 237, 63, 90, 71, 81, 204, 251, 47, 177, 82, 107, 79, 81, 55, 210, 190,
        135, 102, 78, 127, 228, 219, 135, 126, 222, 212, 27, 250, 59, 212, 162, 116, 199, 251, 195, 82, 7,
        233, 31, 67, 196, 170, 180, 124, 180, 52, 83, 159, 25, 133, 158, 102, 200, 194, 162, 169, 157, 110,
        52, 10, 93, 13, 71, 176, 86, 213, 214, 212, 179, 70, 165, 175, 13, 211, 112, 105, 52, 182, 161, 206,
        54, 218, 173, 233, 193, 29, 52, 31, 44, 245, 191, 97, 232, 155, 20, 54, 67, 168, 168, 1, 226, 103, 58,
        18, 214, 196, 247, 163, 163, 47, 20, 143, 49, 134, 186, 34, 49, 26, 3, 125, 161, 142, 59, 38, 250, 18,
        249, 88, 91, 173, 146, 248, 14, 175, 26, 77, 186, 195, 3, 171, 159, 181, 15, 43, 180, 47, 230, 234,
        85, 61, 126, 196, 179, 84, 80, 156, 151, 157, 166, 122, 238, 200, 27, 171, 235, 222, 221, 176, 52, 47,
        198, 166, 247, 90, 147, 190, 155, 230, 107, 154, 42, 227, 118, 205, 61, 221, 113, 171, 253, 106, 246,
        140, 31, 253, 183, 167, 222, 251, 163, 1, 15, 77, 168, 241, 208, 129, 135, 203, 47, 207, 86, 119, 214,
        29, 47, 250, 230, 148, 255, 94, 244, 185, 38, 221, 120, 209, 231, 248, 233, 26, 31, 250, 92, 211, 112,
        124, 143, 134, 42, 119, 208, 198, 150, 138, 187, 98, 161, 47, 145, 117, 81, 186, 88, 154, 168, 179,
        38, 205, 157, 122, 100, 108, 23, 44, 197, 124, 54, 167, 207, 151, 179, 246, 98, 105, 42, 79, 27, 88,
        169, 111, 237, 199, 156, 214, 220, 158, 221, 52, 177, 117, 71, 103, 68, 152, 38, 251, 28, 204, 8, 11,
        180, 204, 193, 144, 232, 154, 253, 115, 156, 41, 129, 230, 57, 25, 19, 227, 208, 193, 100, 78, 144,
        216, 172, 57, 131, 98, 138, 31, 166, 223, 88, 19, 31, 204, 104, 76, 17, 17, 6, 41, 47, 28, 208, 29,
        137, 190, 160, 181, 98, 161, 143, 20, 98, 95, 162, 143, 162, 229, 219, 141, 190, 196, 109, 88, 63,
        230, 141, 226, 49, 111, 195, 34, 167, 176, 246, 82, 226, 176, 239, 7, 204, 48, 151, 249, 246, 39, 194,
        40, 196, 119, 254, 62, 177, 134, 238, 120, 230, 154, 118, 214, 158, 7, 235, 236, 123, 251, 153, 86,
        124, 251, 50, 201, 250, 57, 239, 99, 148, 141, 115, 199, 199, 44, 27, 186, 215, 11, 195, 108, 74, 139,
        23, 166, 217, 148, 62, 47, 140, 51, 151, 102, 7, 174, 230, 121, 135, 3, 88, 100, 1, 111, 115, 32, 75,
        169, 203, 62, 64, 107, 166, 124, 224, 130, 173, 148, 95, 28, 224, 242, 34, 95, 57, 208, 197, 153, 130,
        41, 184, 11, 183, 136, 167, 64, 47, 175, 242, 179, 67, 95, 156, 132, 239, 29, 0, 243, 19, 15, 135,
        193, 220, 20, 35, 250, 167, 166, 38, 113, 115, 72, 204, 187, 98, 233, 192, 152, 15, 197, 215, 225, 49,
        63, 189, 221, 65, 50, 106, 86, 107, 80, 153, 79, 229, 134, 3, 102, 238, 202, 23, 135, 205, 220, 149,
        67, 14, 158, 249, 201, 43, 135, 208, 60, 148, 107, 14, 164, 209, 198, 165, 5, 78, 139, 162, 156, 116,
        80, 45, 138, 242, 212, 69, 107, 135, 192, 28, 96, 139, 170, 124, 118, 152, 45, 154, 114, 220, 193,
        182, 104, 202, 123, 7, 220, 194, 84, 11, 14, 186, 197, 169, 15, 7, 222, 152, 222, 242, 31, 248, 22,
        67, 117, 228, 0, 92, 12, 213, 86, 64, 112, 184, 15, 223, 7, 8, 23, 174, 120, 4, 12, 199, 208, 32, 70,
        1, 196, 69, 168, 86, 3, 138, 139, 80, 253, 6, 24, 23, 169, 154, 14, 56, 46, 79, 157, 7, 32, 151, 69,
        181, 31, 144, 92, 86, 245, 131, 0, 229, 178, 170, 71, 112, 207, 82, 195, 228, 60, 96, 46, 15, 151, 5,
        52, 7, 2, 234, 94, 112, 46, 187, 122, 78, 192, 115, 217, 213, 135, 2, 160, 203, 161, 222, 20, 16, 93,
        158, 126, 21, 32, 93, 78, 245, 48, 230, 212, 74, 133, 6, 43, 176, 212, 235, 2, 170, 203, 80, 255, 195,
        157, 139, 86, 172, 59, 224, 186, 76, 245, 201, 0, 236, 56, 67, 205, 51, 64, 187, 90, 170, 58, 106, 0,
        119, 85, 117, 203, 145, 247, 63, 249, 30, 160, 22, 252, 154, 26, 114, 128, 120, 152, 234, 210, 1, 228,
        49, 177, 212, 186, 227, 17, 198, 116, 245, 243, 120, 196, 49, 39, 248, 241, 10, 100, 166, 58, 127,
        188, 135, 100, 52, 14, 226, 19, 202, 184, 102, 68, 0, 124, 80, 141, 6, 71, 124, 223, 225, 107, 110,
        195, 107, 152, 169, 17, 147, 229, 57, 176, 131, 178, 172, 226, 153, 162, 97, 148, 160, 31, 80, 173, 9,
        197, 163, 196, 64, 122, 26, 103, 203, 212, 44, 195, 159, 152, 166, 1, 151, 38, 94, 239, 154, 122, 9,
        4, 98, 106, 20, 38, 24, 40, 138, 215, 109, 128, 32, 196, 164, 161, 73, 157, 203, 212, 36, 77, 96, 176,
        10, 209, 57, 1, 28, 4, 164, 52, 115, 115, 138, 189, 14, 220, 229, 20, 124, 165, 166, 51, 175, 94, 10,
        47, 97, 77, 176, 144, 18, 212, 28, 167, 54, 100, 106, 184, 103, 220, 231, 183, 130, 110, 203, 127, 2,
        211, 106, 10, 193, 76, 108, 144, 91, 12, 214, 5, 12, 185, 5, 97, 67, 20, 145, 91, 63, 49, 230, 185,
        77, 152, 216, 166, 120, 35, 197, 137, 205, 5, 33, 41, 80, 68, 184, 244, 138, 20, 91, 8, 87, 82, 168,
        216, 14, 195, 164, 88, 209, 138, 192, 38, 5, 139, 2, 12, 246, 138, 22, 129, 61, 121, 71, 184, 168,
        159, 0, 156, 43, 94, 180, 3, 125, 41, 96, 52, 19, 65, 109, 17, 163, 117, 97, 213, 22, 50, 218, 16,
        107, 109, 49, 35, 173, 129, 8, 109, 65, 163, 29, 42, 219, 135, 26, 93, 168, 182, 15, 54, 134, 248,
        109, 31, 110, 76, 65, 221, 254, 7, 71, 145, 222, 62, 228, 120, 198, 194, 62, 232, 168, 15, 49, 197,
        142, 237, 236, 61, 240, 216, 68, 143, 91, 244, 72, 57, 234, 220, 113, 126, 25, 42, 39, 183, 248, 81,
        93, 147, 85, 1, 36, 131, 94, 202, 68, 144, 12, 50, 233, 21, 66, 118, 23, 187, 110, 49, 100, 63, 32,
        184, 5, 145, 36, 125, 106, 21, 189, 202, 89, 246, 10, 35, 71, 17, 15, 111, 113, 228, 168, 242, 217,
        22, 72, 142, 67, 206, 123, 159, 31, 115, 242, 239, 22, 74, 210, 153, 241, 250, 22, 75, 242, 17, 177,
        216, 130, 73, 102, 16, 17, 218, 162, 201, 113, 226, 182, 133, 147, 99, 138, 219, 183, 120, 82, 35,
        135, 189, 207, 1, 94, 17, 254, 134, 40, 43, 202, 201, 135, 253, 230, 250, 3, 171, 136, 100, 178, 57,
        15, 0, 0};
    std::string expected;
    char item[32];
    for (int i = 0; i < 400; ++i) std::snprintf(item, sizeof item, "%d,%x;", i * i, i * 7), expected += item;
    const auto out = gunzip(packed);
    CHECK(std::string(out.begin(), out.end()) == expected);
    auto refused = [](const std::vector<uint8_t>& d, size_t most) {
        try { gunzip(d, most); } catch (const std::runtime_error&) { return true; }
        return false;
    };
    CHECK(refused(packed, 100));  // too large for the limit
    for (size_t n = 0; n < packed.size() - 8; n += 13) CHECK(refused({packed.begin(), packed.begin() + std::ptrdiff_t(n)}, 1 << 20));
}


// One check for each bug that was found in version 0.7.0.
static void regressions() {
    {   // A note keeps its own program after an edit, wherever its time rounds to.
        Track t;
        t.at(0, {0xFF, 0x51, 3, 0x07, 0x53, 0x11});
        for (int i = 0; i < 200; ++i) t.at(i ? 37 : 0, {0xC0, i % 100 + 1}).at(0, {0x90, 60, 100}).at(40, {0x80, 60, 0});
        const auto song = t.song();
        const Song edited = withNotes(*song, songNotes(*song)), back = parseMidi(writeMidi(edited));
        for (const Song* s : {&edited, &back}) {
            int program = 0, count = 0, wrong = 0;
            for (const Event& e : s->events) {
                if ((e.status & 0xF0) == 0xC0) program = e.d1;
                if ((e.status & 0xF0) == 0x90 && e.d2) wrong += program != count++ % 100 + 1;
            }
            CHECK(count == 200 && wrong == 0);
            CHECK(std::is_sorted(s->events.begin(), s->events.end(), [](const Event& a, const Event& b) { return a.time < b.time; }));
        }
    }
    {   // Sample offset 9xx counts on the note that first uses it.
        auto d = tinyMod();
        be16(d, 0);
        d[20 + 22] = 0x01;  // one unlooped sample of 512 bytes, loud only in its second half
        d[20 + 23] = 0x00;
        d[20 + 28] = 0;
        d[20 + 29] = 1;
        d.resize(1084 + 1024);
        for (int i = 0; i < 512; ++i) d.push_back(uint8_t(i < 256 ? 0 : i / 16 % 2 ? 100 : -100));
        d[1084 + 2] = 0x19;
        d[1084 + 3] = 0x01;
        const auto tune = parseModule(d)->open(48000, 0);
        CHECK(listen(*tune, 0.02).first > 0.02);
    }
    {   // The start-up that players may count on: all channels cleared and on.
        auto d = tinyNsf();
        for (size_t i = 0x80; i < d.size(); ++i)  // take out the program's own write to 0x4015
            if (d[i] == 0x8D && d[i + 1] == 0x15) d[i] = 0xAD;
        CHECK(listen(*parseModule(d)->open(48000, 0), 0.5).first > 0.05);
    }
    {   // Stems of a module carry its own channel names.
        std::filesystem::remove_all("stem-test");
        std::filesystem::create_directories("stem-test");
        auto module = parseModule(tinyNsf());
        auto song = std::make_shared<const Song>(trackOf(module, 0, 0.2));
        CHECK(exportStems(song, Synth(8000), "stem-test", "x", "wav") == 5);
        CHECK(std::filesystem::exists("stem-test/x - ch03 Triangle.wav"));
        std::filesystem::remove_all("stem-test");
    }
    {   // Cancelling works while the loudness is measured, and leaves no file.
        Track t;
        t.at(0, {0x90, 69, 100}).at(960 * 60, {0x80, 69, 0});
        Synth source(48000);
        Settings s = source.settings();
        s.normalize = true;
        source.setSettings(s);
        int calls = 0;
        auto cancel = [&](double) { return ++calls < 3; };
        CHECK(!exportAudio(t.song(), source, "cancel-test.wav", cancel) && calls == 3);
        calls = 0;
        CHECK(exportStems(t.song(), source, ".", "cancel-test", "wav", cancel) == 0 && calls == 3);
        CHECK(!std::filesystem::exists("cancel-test.wav"));
        double last = 0;
        bool rising = true;
        Track brief;
        brief.at(0, {0x90, 69, 100}).at(960, {0x80, 69, 0});
        CHECK(exportAudio(brief.song(), source, "cancel-test.wav", [&](double p) { rising &= p >= last && p <= 1; last = p; return true; }));
        CHECK(rising && last > 0.3);  // past the measuring part
        std::filesystem::remove("cancel-test.wav");
    }
    {   // Removing the playing song carries on with the one after it.
        Playlist list;
        for (int i = 0; i < 5; ++i) list.add(std::to_string(i) + ".mid");
        list.select(2);
        list.remove(2);
        CHECK(list.current() == -1 && list.started());
        CHECK(list.next(true) == 2 && list.files()[2] == "3.mid");
        list.remove(2);
        list.remove(0);  // and the gap moves with the list
        CHECK(list.next(true) == 1 && list.files()[1] == "4.mid");
        list.remove(1);
        CHECK(list.next(true) == -1);  // it was the last
        CHECK(list.previous() == 0);
        list.clear();
        for (int i = 0; i < 5; ++i) list.add(std::to_string(i) + ".mid");
        list.select(1);
        list.move(1, 3);
        CHECK(list.current() == 3 && list.files()[3] == "1.mid" && list.files()[1] == "2.mid");
        list.move(4, 0);
        CHECK(list.current() == 4 && list.files()[0] == "4.mid" && list.size() == 5);
    }
#ifdef _WIN32
    {   // A file name that is not valid text is skipped, not a crash.
        std::filesystem::create_directories("odd-test");
        const wchar_t odd[] = {L'o', L'd', L'd', L'-', wchar_t(0xD800), L'.', L'm', L'i', L'd', 0};
        std::ofstream(std::filesystem::path("odd-test") / odd) << "x";
        std::ofstream("odd-test/good.mid") << "x";
        Playlist list;
        CHECK(list.add("odd-test") == 1);
        CHECK(listFiles("odd-test", ".mid").size() == 1);
        std::filesystem::remove_all("odd-test");
    }
#endif
    {   // Files cut short keep what they have; a rest at the end is kept too.
        Track t;
        t.at(0, {0x90, 60, 100}).at(960, {0x80, 60, 0}).at(0, {0x90, 64, 100}).at(960, {0x80, 64, 0});
        std::vector<uint8_t> f = {'M','T','h','d',0,0,0,6,0,0,0,1,0x01,0xE0,'M','T','r','k',0,0,1,0};
        f.insert(f.end(), t.bytes.begin(), t.bytes.end());
        for (size_t n = f.size(); n > f.size() - 9; --n) {
            const Song song = parseMidi({f.begin(), f.begin() + std::ptrdiff_t(n)});
            CHECK(!song.events.empty() && song.duration >= 1);
        }
        bool refused = false;
        try { parseMidi({f.begin(), f.begin() + 23}); } catch (const std::runtime_error&) { refused = true; }
        CHECK(refused);

        Track rest;
        rest.at(0, {0x90, 60, 100}).at(480, {0x80, 60, 0}).at(1440, {0xFF, 0x01, 0});
        rest.at(0, {0xFF, 0x2F, 0});
        CHECK(std::abs(rest.song()->duration - 2) < 1e-9);
        Track far;  // an end mark minutes away is a mistake, not a rest
        far.at(0, {0x90, 60, 100}).at(480, {0x80, 60, 0}).at(960 * 300, {0xFF, 0x2F, 0});
        CHECK(std::abs(far.song()->duration - 0.5) < 1e-9);
    }
}

static void listsAndSettings() {
    std::filesystem::remove_all("m3u-test");
    std::filesystem::create_directories("m3u-test/sub");
    std::ofstream("m3u-test/a.mid") << "x";
    std::ofstream("m3u-test/list.m3u8", std::ios::binary) << "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:1,A\r\na.mid\r\nsub\\b.xm\r\nnotes.txt\r\n";
    Playlist list;
    CHECK(list.add("m3u-test/list.m3u8") == 2);
    CHECK(list.size() == 2 && std::filesystem::exists(list.files()[0]));
    CHECK(writeM3u(list.files(), "m3u-test/out.m3u8"));
    std::ifstream in("m3u-test/out.m3u8");
    std::string line;
    std::getline(in, line);
    CHECK(line == "#EXTM3U");
    CHECK(list.add("m3u-test/missing.m3u") == 0);
    in.close();

    CHECK(replaceFile("m3u-test/x.txt", "one") && replaceFile("m3u-test/x.txt", "two"));
    const auto text = readFile("m3u-test/x.txt");
    CHECK(std::string(text.begin(), text.end()) == "two" && !std::filesystem::exists("m3u-test/x.txt.new"));
    CHECK(!replaceFile("m3u-test/none/x.txt", "x"));

    Config c;
    c.ripSeconds = 200;
    c.allTracks = false;
    c.trackLengths = {"90|3|x.nsf"};
    c.metronome = true;
    c.recordBpm = 96;
    c.recordSnap = 2;
    c.videoFps = 60;
    c.videoLyrics = false;
    CHECK(saveConfig(c, "m3u-test/c.ini"));
    const Config d = loadConfig("m3u-test/c.ini");
    CHECK(d.ripSeconds == 200 && !d.allTracks && d.trackLengths == c.trackLengths && d.metronome && d.recordBpm == 96);
    CHECK(d.recordSnap == 2 && d.videoFps == 60 && !d.videoLyrics);
    std::filesystem::remove_all("m3u-test");
}

static void timeAndCurves() {
    Track t;  // 120, then 60 beats a minute after two beats
    t.at(0, {0xC0, 5}).at(960, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(1920, {0x90, 60, 1}).at(1, {0x80, 60, 0});
    const auto song = t.song();
    CHECK(std::abs(beatsAt(*song, 1) - 2) < 1e-9 && std::abs(beatsAt(*song, 3) - 4) < 1e-9);
    for (double beat : {0.5, 2.0, 3.25, 5.0}) CHECK(std::abs(beatsAt(*song, secondsAt(*song, beat)) - beat) < 1e-9);

    std::vector<Note> notes = {{0.52f, 0.6f, 0, 60, 9}, {2.1f, 2.5f, 0, 60, 9, true}};
    quantize(notes, *song, 0.5, true);
    CHECK(notes[0].start == 0.52f && std::abs(notes[1].start - 2.0f) < 1e-5f && std::abs(notes[1].end - 2.4f) < 1e-5f);
    quantize(notes, *song, 0.5);
    CHECK(std::abs(notes[0].start - 0.5f) < 1e-5f);

    // The click: one on each beat and none between.
    Metronome clicks;
    std::vector<float> sound(48000 * 2);
    clicks.mix(sound.data(), 24000, *song, 0, 1, 48000);  // in two parts, as it plays
    clicks.mix(sound.data() + 48000, 24000, *song, 0.5, 1, 48000);
    auto level = [&](double at) {
        float peak = 0;
        for (size_t i = size_t(at * 48000); i < size_t((at + 0.02) * 48000); ++i) peak = std::max(peak, std::abs(sound[i * 2]));
        return peak;
    };
    CHECK(level(0) > 0.1f && level(0.5) > 0.1f && level(0.3) < 0.001f && level(0.9) < 0.001f);

    for (Curve curve : {Curve::Volume, Curve::Expression, Curve::Pan, Curve::Modulation, Curve::Bend}) {
        const int high = curveMost(curve);
        Song s = withCurve(newSong(120, 2), 17, curve, 0, 4, {{0.5, 0}, {1.0, high}, {2.0, high / 2}});
        s = withCurve(s, 17, curve, 0.9, 1.1, {{1.05, high / 4}});
        const auto p = curvePoints(parseMidi(writeMidi(s)), 17, curve);
        CHECK(p.size() == 3 && p[0].value == 0 && p[1].value == high / 4 && p[2].value == high / 2);
        CHECK(p.size() == 3 && std::abs(p[1].time - 1.05) < 0.002 && curvePoints(s, 1, curve).empty());
        CHECK(std::abs(s.duration - 4) < 1e-9);
    }
}

static void singing() {
    Song song = newSong(120, 4);
    song.lyrics = {{0, "@Ttitle"}, {1, "/Hel"}, {1.5, "lo "}, {2, "world"}, {3, "\\Bye"}, {3.2, " now"}, {4, ""}};
    const auto lines = lyricLines(song);
    CHECK(lines.size() == 2 && lines[0].text == "Hello world" && lines[1].text == "Bye now");
    CHECK(lines.size() == 2 && lines[0].sung.size() == 3 && lines[0].sung[2].second == 6);
    CHECK(lineAt(lines, -1) == -1 && lineAt(lines, 1) == 0 && lineAt(lines, 3) == 1 && lineAt(lines, 60) == -1);
    // Letters ten pixels wide: the wipe follows the syllables.
    const TextDrawer draw = [](const std::string& text) {
        const int width = int(text.size()) * 10;
        return Image{width, 8, std::vector<uint32_t>(size_t(width) * 8, 0xFFFFFFFF)};
    };
    const SungLine line = layOut(lines[0], draw), next = layOut(lines[1], draw);
    CHECK(line.reached(0.5) == 0 && std::abs(line.reached(1.25) - 15) <= 1 && line.reached(2) == 60 && line.reached(9) == 110);
    Scene scene;
    scene.duration = 8;
    scene.time = 2;
    scene.lyric = &line;
    scene.nextLyric = &next;
    std::vector<uint32_t> pixels;
    std::vector<float> bars;
    const Theme& theme = builtinTheme(0);
    for (auto [w, h] : {std::pair{320, 180}, {60, 100}, {16, 16}}) drawScene(pixels, w, h, scene, theme, bars);
    drawScene(pixels, 320, 180, scene, theme, bars);
    CHECK(std::count(pixels.begin(), pixels.end(), theme.meter) == 60 * 8 && std::count(pixels.begin(), pixels.end(), theme.text) >= 50 * 8);
}

// A song saved as XM and read back has its notes at the right pitch and time.
static void moduleExport() {
    Song song = withProgram(newSong(120, 4), 0, 80);
    song = withNotes(song, {{0.0f, 1.0f, 0, 69, 100}, {1.5f, 2.0f, 0, 81, 100}, {2.5f, 3.5f, 0, 69, 50},
                            {4.0f, 4.1f, 9, 38, 120}, {5.0f, 5.5f, 1, 57, 100}});
    Event bend;
    bend.time = 2.51;
    bend.status = 0xE0;
    bend.d2 = 127;  // two semitones up
    bend.d1 = 127;
    song.events.insert(std::upper_bound(song.events.begin(), song.events.end(), bend,
                                        [](const Event& a, const Event& b) { return a.time < b.time; }), bend);
    const Synth source(48000);
    const auto data = writeXm(song, source);
    const auto module = parseModule(data);
    CHECK(module && module->format == "XM" && std::abs(module->seconds(0) - song.duration) < 0.2);
    if (!module) return;
    const auto tune = module->open(48000, 0);
    const auto first = listen(*tune, 0.9);
    CHECK(first.first > 0.01 && std::abs(first.second - 440) < 12);
    listen(*tune, 0.35);
    CHECK(listen(*tune, 0.2).first < first.first * 0.1);  // the rest
    listen(*tune, 0.1);
    CHECK(std::abs(listen(*tune, 0.4).second - 880) < 25);
    listen(*tune, 0.95);
    const auto bent = listen(*tune, 0.5);
    CHECK(std::abs(bent.second - 493.9) < 14 && bent.first < first.first);
    listen(*tune, 0.58);
    CHECK(listen(*tune, 0.1).first > 0.005);  // the drum

    bool refused = false;
    try { writeXm(newSong(120, 1), source); } catch (const std::runtime_error&) { refused = true; }
    CHECK(refused);
    CHECK(writeXm(song, source, [](double) { return false; }).empty());

    // Every lane busy, changing tempo, all controllers: still a readable file.
    Track busy;
    busy.at(0, {0xFF, 0x51, 3, 0x07, 0xA1, 0x20});
    for (int i = 0; i < 400; ++i) {
        busy.at(i % 8 ? 0 : 61, {0x90 | (i % 16), 20 + i % 90, 100}).at(0, {0xB0 | (i % 16), i % 3 ? 7 : 10, i % 128});
        if (i % 50 == 0) busy.at(0, {0xFF, 0x51, 3, 0x07, i % 100 ? 0x01 : 0xF1, 0x20});
    }
    const auto dense = parseModule(writeXm(*busy.song(), source));
    CHECK(dense && listen(*dense->open(48000, 0), 1).first > 0.01);
}

static void skinFiles() {
    Skin skin;
    CHECK(parseSkin("\xEF\xBB\xBFname = Mine\r\n; note\r\nbackground=#102030\r\nbase = Ring Visor\r\n"
                    "ornament = terminal\r\nrounding = 99\r\npicture = a.png\r\nnonsense\r\n", skin));
    CHECK(skin.name == "Mine" && skin.picture == "a.png");
    CHECK(skin.colors.background == 0x102030);               // own lines win over the base
    CHECK(skin.colors.accent == builtinSkins()[0].colors.accent);
    CHECK(skin.ornament == Ornament::Terminal && skin.rounding == builtinSkins()[0].rounding);
    CHECK(!parseSkin("banner = no name\naccent = #zz\n", skin));
    CHECK(!parseSkin("", skin) && skin.name == "Mine");
}

// Volume, seeking, the pedal and the rest of what every song relies on.
void playback() {
    // Held C with CC7 100 -> 20 -> 100 (organ program, so the level holds).
    Track cc7;
    cc7.at(0, {0xC0, 16}).at(0, {0xB0, 7, 100}).at(0, {0x90, 60, 72})
       .at(1920, {0xB0, 7, 20}).at(1920, {0xB0, 7, 100}).at(1920, {0x80, 60, 0})
       .at(960, {0x90, 67, 72}).at(960, {0x80, 67, 0});
    const auto volumeSong = cc7.song();
    CHECK(std::abs(volumeSong->duration - 8.0) < 1e-9);
    {
        Player p;
        p.load(volumeSong);
        p.play();
        rms(p, 0.5); const double loud = rms(p, 1.0); rms(p, 1.0);
        const double quiet = rms(p, 1.0); rms(p, 1.0);
        const double again = rms(p, 1.0);
        CHECK(loud > 0.01);
        CHECK(near(quiet, loud * 0.2, 0.05));
        CHECK(near(again, loud, 0.05));

        // Seek into the held note, the gap after it, then the next note.
        p.seek(3.0); CHECK(p.synth.activeVoices() == 1); CHECK(near(rms(p, 0.5), quiet, 0.1));
        p.seek(6.25); CHECK(p.synth.activeVoices() == 0); CHECK(rms(p, 0.5) < 1e-6);
        p.seek(7.2); CHECK(rms(p, 0.3) > 0.01);
        p.seek(0.0); CHECK(rms(p, 0.5) > 0.01);
    }
    {   // Changes on another channel leave the held note alone.
        Track t;
        t.at(0, {0xC0, 16}).at(0, {0x90, 60, 72}).at(960, {0xB1, 7, 0}).at(960, {0x80, 60, 0});
        Player p; p.load(t.song()); p.play();
        rms(p, 0.25); const double a = rms(p, 0.5); rms(p, 0.5); const double b = rms(p, 0.5);
        CHECK(near(b, a, 0.05));
    }
    {   // Sustain pedal survives a seek, and lifting it ends the note.
        Track t;
        t.at(0, {0xC0, 16}).at(0, {0xB0, 64, 127}).at(0, {0x90, 60, 80}).at(480, {0x80, 60, 0})
         .at(2400, {0xB0, 64, 0}).at(960, {0xB0, 7, 100});
        Player p; p.load(t.song());
        p.seek(2.0); CHECK(p.synth.activeVoices() == 1);
        p.seek(3.5); CHECK(p.synth.activeVoices() == 0);
    }
    {   // A tempo change moves later events. 60 BPM after one second.
        Track t;
        t.at(960, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(480, {0x90, 60, 80}).at(480, {0x80, 60, 0});
        const auto s = t.song();
        CHECK(s->events.size() == 2 && std::abs(s->events[0].time - 2.0) < 1e-9);
    }
    {   // Running status and velocity-zero note-off.
        Track t;
        t.at(0, {0x90, 60, 80}).at(0, {64, 80}).at(960, {60, 0}).at(0, {64, 0});
        Player p; p.load(t.song()); p.play();
        rms(p, 0.5); CHECK(p.synth.activeVoices() == 2);
        rms(p, 2.0); CHECK(p.synth.activeVoices() == 0); CHECK(p.finished());
    }
    {   // Mute silences a channel.
        Player p; p.load(volumeSong); p.synth.setMute(0, true); p.play();
        CHECK(rms(p, 1.0) < 1e-6);
    }
    {   // Broken input is rejected, not crashed on.
        bool threw = false;
        try { parseMidi({'M','T','h','d',0,0,0,6,0,0}); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
    }
}

const struct { const char* name; void (*run)(); } kGroups[] = {
    {"regressions", regressions},
    {"listsAndSettings", listsAndSettings},
    {"timeAndCurves", timeAndCurves},
    {"singing", singing},
    {"moduleExport", moduleExport},
    {"cartridgeChips", cartridgeChips},
    {"compressedFiles", compressedFiles},
    {"skinFiles", skinFiles},
    {"modules", modules},
    {"libraryAndFading", libraryAndFading},
    {"instruments", instruments},
    {"composing", composing},
    {"editingAndSaving", editingAndSaving},
    {"mixing", mixing},
    {"updates", updates},
    {"consoleSound", consoleSound},
    {"playlistAndVisuals", playlistAndVisuals},
    {"noteEffects", noteEffects},
    {"chipExport", chipExport},
    {"soundOptions", soundOptions},
    {"hardwareLimits", hardwareLimits},
    {"video", video},
    {"exports", exports},
    {"engines", engines},
    {"soundFonts", soundFonts},
    {"famicomSet", chipSet<3>},
    {"amigaSet", chipSet<4>},
    {"snesSet", chipSet<5>},
    {"genesisSet", chipSet<6>},
    {"gameBoySet", chipSet<7>},
    {"gbaSet", chipSet<8>},
    {"x16Set", chipSet<9>},
    {"triangleSet", chipSet<11>},
    {"commodore64Set", chipSet<13>},
    {"pcEngineSet", chipSet<14>},
    {"masterSystemSet", chipSet<15>},
    {"extraFeatures", extraFeatures},
    {"playback", playback},
};

// Runs every group, or only those named, so that they can be run side by side.
int main(int argc, char** argv) {
    int ran = 0;
    for (const auto& group : kGroups) {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; ++i) wanted = wanted || !std::strcmp(argv[i], group.name);
        if (!wanted) continue;
        try {
            group.run();
        } catch (const std::exception& e) {
            std::printf("%s stopped: %s\n", group.name, e.what());
            ++failures;
        }
        ++ran;
    }
    if (ran < (argc < 2 ? 1 : argc - 1)) {
        std::printf("no such group\n");
        return 1;
    }
    std::printf(failures ? "%d check(s) failed\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
