// Behaviour checks for the engine, measured on rendered samples.
#include <cmath>
#include <cstdio>
#include <memory>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

#include "config.hpp"
#include "library.hpp"
#include "pack.hpp"
#include "player.hpp"
#include "tune.hpp"
#include "midiwrite.hpp"
#include "playlist.hpp"
#include "presets.hpp"
#include "skin.hpp"
#include "text.hpp"
#include "update.hpp"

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
static void chipSets() {
    for (int set : {3, 4, 5, 6, 7, 8, 9, 11}) {
        Settings cfg;
        cfg.instruments = InstrumentSet(set);
        cfg.drums = set <= 9 ? DrumSet(set - 1) : DrumSet::Standard;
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
static std::vector<uint8_t> tinyFont() {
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
    Bytes smpl, phdr, pbag, pgen, inst, ibag, igen, shdr;
    for (int i = 0; i < 1046; ++i) u16(smpl, i < 1000 ? int(20000 * std::sin(6.283185307 * i / 100)) : 0);
    name(phdr, "Sine"); words(phdr, {0, 0, 0}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    name(phdr, "EOP");  words(phdr, {0, 0, 1}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    words(pbag, {0, 0, 1, 0});
    words(pgen, {41, 0, 0, 0});
    name(inst, "Sine"); u16(inst, 0); name(inst, "EOI"); u16(inst, 1);
    words(ibag, {0, 0, 2, 0});
    words(igen, {54, 1, 53, 0, 0, 0});
    name(shdr, "s"); u32(shdr, 0); u32(shdr, 1000); u32(shdr, 100); u32(shdr, 900); u32(shdr, 44100);
    shdr.push_back(69); shdr.push_back(0); words(shdr, {0, 1});
    name(shdr, "EOS"); for (int i = 0; i < 26; ++i) shdr.push_back(0);
    Bytes sdta = {'s','d','t','a'}, pdta = {'p','d','t','a'}, file = {'s','f','b','k'}, riff;
    chunk(sdta, "smpl", smpl);
    chunk(pdta, "phdr", phdr); chunk(pdta, "pbag", pbag); chunk(pdta, "pgen", pgen); chunk(pdta, "inst", inst);
    chunk(pdta, "ibag", ibag); chunk(pdta, "igen", igen); chunk(pdta, "shdr", shdr);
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

    // Damaged files are refused; no cut-off point may crash the reader.
    int accepted = 0;
    for (size_t n = 0; n < data.size(); n += 7) {
        try { parseSoundFont(std::vector<uint8_t>(data.begin(), data.begin() + n)); ++accepted; }
        catch (const std::exception&) {}
    }
    CHECK(accepted < 10);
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

static void soundOptions() {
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

static void modules() {
    struct Case { std::vector<uint8_t> data; const char* format; double hz; };
    // MOD: 8287 Hz class clock / 32 samples; XM C-4: 8363 / 32.
    for (const Case& c : {Case{tinyMod(), "MOD", 261.3}, Case{tinyXm(), "XM", 261.3},
                          Case{tinyNsf(), "NSF", 440}, Case{tinyGbs(), "GBS", 440}}) {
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
    for (const auto& data : {tinyMod(), tinyXm(), tinyNsf(), tinyGbs()})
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

int main() {
    skinFiles();
    modules();
    libraryAndFading();
    instruments();
    composing();
    editingAndSaving();
    mixing();
    updates();
    playlistAndVisuals();
    soundOptions();
    video();
    exports();
    engines();
    soundFonts();
    chipSets();
    extraFeatures();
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
    std::printf(failures ? "%d check(s) failed\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
