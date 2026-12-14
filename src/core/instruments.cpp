#include "instruments.hpp"

#include <algorithm>
#include <cmath>

#include "consoles.hpp"

namespace cw {
namespace {

constexpr double kTau = 6.283185307179586;

// Waveforms are built from short formulas and quantised to 8 bits.
std::array<Wave, kWaveCount> buildWaves() {
    std::array<Wave, kWaveCount> out{};
    for (int id = 0; id < kWaveCount; ++id) {
        double s[32];
        for (int i = 0; i < 32; ++i) {
            const double x = i / 32.0, a = kTau * x;
            auto h = [a](int n) { return std::sin(n * a); };
            switch (id) {
                case kSquare:   s[i] = x < 0.5 ? 1 : -1; break;
                case kPulse25:  s[i] = x < 0.25 ? 1 : -1; break;
                case kPulse12:  s[i] = x < 0.125 ? 1 : -1; break;
                case kTriangle: s[i] = x < 0.5 ? 4 * x - 1 : 3 - 4 * x; break;
                case kSaw:      s[i] = 1 - 2 * x; break;
                case kSoftSaw:  s[i] = h(1) + h(2) / 2 + h(3) / 3; break;
                case kSine:     s[i] = h(1); break;
                case kOrgan:    s[i] = h(1) + 0.6 * h(2) + 0.5 * h(4); break;
                case kBright:   s[i] = h(1) + 0.7 * h(3) + 0.5 * h(5) + 0.4 * h(7); break;
                case kHollow:   s[i] = h(1) + h(3) / 3 + h(5) / 5; break;
                case kStrings:  s[i] = h(1) + 0.45 * h(2) + 0.35 * h(3) + 0.25 * h(5); break;
                case kReed:     s[i] = h(1) + 0.2 * h(2) + 0.6 * h(3) + 0.3 * h(6); break;
                case kBell:     s[i] = h(1) + 0.5 * h(4) + 0.3 * h(9); break;
                case kBass:     s[i] = h(1) + 0.55 * h(2) + 0.2 * h(3); break;
                case kBrass:    s[i] = h(1) + 0.75 * h(2) + 0.55 * h(3) + 0.35 * h(4) + 0.2 * h(5); break;
                case kNesTriangle:  // 16 levels, down then up
                    s[i] = i < 16 ? 15 - i : i - 16; break;
                case kGbBass:   s[i] = std::floor((h(1) + 0.5 * h(2)) * 5); break;  // coarse,
                case kGbOrgan:  s[i] = std::floor((h(1) + h(2) + 0.7 * h(4)) * 3); break;  // like
                case kGbBell:   s[i] = std::floor((h(1) + 0.8 * h(5)) * 4); break;  // 4-bit
                case kGbSaw:    s[i] = 15 - i / 2; break;                          // wave RAM
                default:        s[i] = h(1) + 0.3 * h(3) + 0.25 * std::cos(5 * a); break;
            }
        }
        double mean = 0, peak = 0;
        for (double v : s) mean += v / 32;
        for (double v : s) peak = std::max(peak, std::abs(v - mean));
        // Pulses keep their DC-free shape at lower level so they are not louder
        // than the rounder waves.
        const double scale = id <= kPulse12 ? 80 : 127;
        for (int i = 0; i < 32; ++i) out[id][i] = int8_t(std::lround((s[i] - mean) / peak * scale));
    }
    return out;
}

// General MIDI groups of eight: wave, attack, decay, sustain, release, vibrato.
struct Family { int wave; float a, d, s, r, v; };
constexpr Family kFamilies[16] = {
    {kPulse25, .002f, 1.4f, .00f, .12f, 0},     // piano
    {kBell,    .001f, 0.9f, .00f, .20f, 0},     // chromatic percussion
    {kOrgan,   .006f, .10f, .90f, .05f, 0},     // organ
    {kPulse12, .002f, 0.9f, .05f, .10f, 0},     // guitar
    {kBass,    .003f, 0.5f, .45f, .06f, 0},     // bass
    {kStrings, .060f, .30f, .80f, .15f, .10f},  // solo strings
    {kSoftSaw, .100f, .40f, .75f, .25f, .05f},  // ensemble
    {kBrass,   .025f, .20f, .70f, .08f, 0},     // brass
    {kReed,    .015f, .15f, .80f, .07f, .08f},  // reed
    {kSine,    .030f, .15f, .85f, .08f, .12f},  // pipe
    {kSquare,  .002f, .20f, .75f, .06f, 0},     // synth lead
    {kChoir,   .150f, .60f, .70f, .40f, .04f},  // synth pad
    {kHollow,  .020f, .80f, .40f, .30f, .06f},  // synth effects
    {kPulse12, .002f, 0.7f, .10f, .10f, 0},     // ethnic
    {kBell,    .001f, .30f, .00f, .08f, 0},     // percussive
    {kHollow,  .010f, .50f, .30f, .20f, 0},     // sound effects
};

// Per-position variation so neighbouring programs do not sound identical.
constexpr int kVariants[16][8] = {
    {kPulse25, kPulse25, kSoftSaw, kPulse12, kBell, kBell, kPulse12, kPulse12},
    {kBell, kSine, kBell, kSine, kBell, kSine, kBell, kBright},
    {kOrgan, kOrgan, kBright, kOrgan, kHollow, kReed, kReed, kReed},
    {kTriangle, kSoftSaw, kHollow, kPulse25, kPulse12, kBrass, kBright, kSine},
    {kBass, kBass, kPulse25, kTriangle, kPulse12, kPulse12, kSquare, kSaw},
    {kStrings, kStrings, kStrings, kSoftSaw, kStrings, kPulse25, kBell, kTriangle},
    {kSoftSaw, kStrings, kSoftSaw, kChoir, kChoir, kChoir, kChoir, kBrass},
    {kBrass, kBrass, kBrass, kReed, kHollow, kBrass, kSaw, kSaw},
    {kReed, kReed, kReed, kReed, kHollow, kReed, kReed, kHollow},
    {kSine, kSine, kSine, kTriangle, kHollow, kSine, kSine, kSine},
    {kSquare, kSaw, kSine, kHollow, kSaw, kChoir, kSaw, kBass},
    {kChoir, kSoftSaw, kSquare, kChoir, kBell, kStrings, kBright, kSoftSaw},
    {kHollow, kChoir, kBell, kSoftSaw, kBright, kChoir, kHollow, kSaw},
    {kBright, kPulse12, kPulse12, kPulse25, kBell, kReed, kStrings, kReed},
    {kBell, kBell, kSine, kTriangle, kTriangle, kSine, kTriangle, kSquare},
    {kHollow, kHollow, kSine, kBright, kBell, kSquare, kChoir, kSaw},
};

const char* const kNames[128] = {
    "Acoustic Grand", "Bright Piano", "Electric Grand", "Honky-tonk", "E.Piano 1", "E.Piano 2", "Harpsichord", "Clavi",
    "Celesta", "Glockenspiel", "Music Box", "Vibraphone", "Marimba", "Xylophone", "Tubular Bells", "Dulcimer",
    "Drawbar Organ", "Perc. Organ", "Rock Organ", "Church Organ", "Reed Organ", "Accordion", "Harmonica", "Bandoneon",
    "Nylon Guitar", "Steel Guitar", "Jazz Guitar", "Clean Guitar", "Muted Guitar", "Overdrive Gtr", "Distortion Gtr", "Gtr Harmonics",
    "Acoustic Bass", "Finger Bass", "Pick Bass", "Fretless Bass", "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2",
    "Violin", "Viola", "Cello", "Contrabass", "Tremolo Strings", "Pizzicato", "Harp", "Timpani",
    "Strings 1", "Strings 2", "Synth Strings 1", "Synth Strings 2", "Choir Aahs", "Voice Oohs", "Synth Voice", "Orchestra Hit",
    "Trumpet", "Trombone", "Tuba", "Muted Trumpet", "French Horn", "Brass Section", "Synth Brass 1", "Synth Brass 2",
    "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax", "Oboe", "English Horn", "Bassoon", "Clarinet",
    "Piccolo", "Flute", "Recorder", "Pan Flute", "Bottle Blow", "Shakuhachi", "Whistle", "Ocarina",
    "Square Lead", "Saw Lead", "Calliope", "Chiff Lead", "Charang", "Voice Lead", "Fifths Lead", "Bass+Lead",
    "New Age Pad", "Warm Pad", "Polysynth", "Choir Pad", "Bowed Pad", "Metallic Pad", "Halo Pad", "Sweep Pad",
    "Rain", "Soundtrack", "Crystal", "Atmosphere", "Brightness", "Goblins", "Echoes", "Sci-fi",
    "Sitar", "Banjo", "Shamisen", "Koto", "Kalimba", "Bagpipe", "Fiddle", "Shanai",
    "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock", "Taiko", "Melodic Tom", "Synth Drum", "Reverse Cymbal",
    "Fret Noise", "Breath Noise", "Seashore", "Bird Tweet", "Telephone", "Helicopter", "Applause", "Gunshot"};

// Three pulse widths and the stepped triangle; volume moves in 16 steps.
Instrument famicom(int program) {
    const int family = program / 8;
    const Family& f = kFamilies[family];
    static constexpr int kDuty[16] = {
        kPulse25, kPulse12, kSquare,  kPulse12, kNesTriangle, kPulse25, kSquare,  kPulse25,
        kSquare,  kNesTriangle, kSquare, kPulse25, kPulse12, kPulse12, kNesTriangle, kPulse12};
    Instrument i;
    i.wave = kDuty[family];
    if (program >= 80 && program < 88) i.wave = program % 2 ? kPulse25 : kSquare;
    i.attack = std::min(f.a, 0.03f);
    i.decay = f.d;
    i.sustain = f.s;
    i.release = std::min(f.r, 0.08f);
    i.vibrato = f.v > 0 ? 0.18f : 0;
    i.steps = i.wave == kNesTriangle ? 0 : 15;  // the triangle has no volume steps
    return i;
}

// Tracker-style 8-bit samples, replayed without smoothing.
Instrument amiga(int program) {
    static constexpr int kSource[16] = {
        kSmPiano, kSmBell, kSmOrgan, kSmGuitar, kSmBass, kSmStrings, kSmStrings, kSmBrass,
        kSmReed,  kSmFlute, kSmLead, kSmPad,    kSmPad,  kSmGuitar,  kSmMallet,  kSmLead};
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.osc = Osc::Sampled;
    i.source = kSource[program / 8];
    i.stepped = true;
    i.attack = f.a;
    i.decay = f.d * 0.8f;
    i.sustain = f.s;
    i.release = f.r;
    i.vibrato = f.v > 0 ? f.v + 0.12f : 0;  // tracker vibrato is obvious
    i.steps = 64;
    return i;
}

// Two pulse channels and a 4-bit wave channel.
Instrument gameboy(int program) {
    static constexpr int kShape[16] = {
        kPulse25, kGbBell, kGbOrgan, kPulse12, kGbBass, kSquare,  kGbSaw,   kPulse25,
        kSquare,  kSquare, kPulse25, kGbOrgan, kGbBell, kPulse12, kPulse12, kGbSaw};
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.wave = kShape[program / 8];
    if (program >= 80 && program < 88) i.wave = program % 2 ? kPulse25 : kSquare;
    i.attack = std::min(f.a, 0.02f);
    i.decay = f.d * 0.8f;
    i.sustain = f.s;
    i.release = std::min(f.r, 0.06f);
    i.vibrato = f.v > 0 ? 0.15f : 0;
    i.steps = i.wave >= kGbBass ? 8 : 15;
    return i;
}

// Low-rate 8-bit samples mixed in software, with pulse leads beside them.
Instrument gba(int program) {
    Instrument i = amiga(program);
    const Family& f = kFamilies[program / 8];
    i.decay = f.d;
    i.vibrato = f.v;
    i.steps = 0;
    i.stepped = false;
    i.cutoff = i.cutoffEnd = 12000;
    if (program / 8 == 10) {
        i.osc = Osc::Table;
        i.wave = program % 2 ? kPulse25 : kSquare;
    }
    return i;
}

// The X16 pairs a YM2151 FM chip with a 16-voice pulse/saw/triangle generator.
Instrument x16(int program) {
    struct Sound { Osc osc; float duty, pwm; int patch; };
    static constexpr Sound kSounds[16] = {
        {Osc::Fm4, 0, 0, 0},            {Osc::Fm4, 0, 0, 1},            {Osc::Fm4, 0, 0, 2},
        {Osc::PsgPulse, .22f, .06f, 0}, {Osc::PsgTriangle, 0, 0, 0},    {Osc::Fm4, 0, 0, 5},
        {Osc::PsgSaw, 0, 0, 0},         {Osc::Fm4, 0, 0, 7},            {Osc::Fm4, 0, 0, 8},
        {Osc::PsgTriangle, 0, 0, 0},    {Osc::PsgPulse, .50f, .22f, 0}, {Osc::PsgPulse, .35f, .30f, 0},
        {Osc::Fm4, 0, 0, 12},           {Osc::PsgPulse, .12f, 0, 0},    {Osc::Fm4, 0, 0, 14},
        {Osc::PsgSaw, 0, 0, 0}};
    const Family& f = kFamilies[program / 8];
    const Sound& s = kSounds[program / 8];
    Instrument i;
    i.osc = s.osc;
    i.duty = s.duty;
    i.pwm = s.pwm;
    i.source = s.patch;
    i.attack = f.a;
    i.decay = f.d;
    i.sustain = f.s;
    i.release = f.r;
    i.vibrato = f.v;
    i.steps = s.osc == Osc::Fm4 ? 0 : 63;
    return i;
}

// Looped samples with soft attacks; ensembles get a second detuned layer.
Instrument snes(int program) {
    static constexpr int kSource[16] = {
        kSmPiano, kSmMallet, kSmOrgan, kSmGuitar, kSmBass, kSmStrings, kSmStrings, kSmBrass,
        kSmReed,  kSmFlute,  kSmLead,  kSmPad,    kSmPad,  kSmGuitar,  kSmMallet,  kSmBell};
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.osc = Osc::Sampled;
    i.source = kSource[program / 8];
    if (program == 14 || program == 98 || program == 112) i.source = kSmBell;
    i.attack = std::max(f.a, 0.006f);
    i.decay = f.d;
    i.sustain = f.s;
    i.release = std::max(f.r, 0.1f);
    i.vibrato = f.v;
    i.cutoff = i.cutoffEnd = 9000;
    const int family = program / 8;
    i.chorus = family == 5 || family == 6 || family == 11 ? 0.11f : 0;
    return i;
}

Instrument genesis(int program) {
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.osc = Osc::Fm4;
    i.source = program / 8;
    i.attack = f.a;
    i.decay = f.d;
    i.sustain = f.s;
    i.release = f.r;
    i.vibrato = f.v;
    return i;
}

Instrument drum(float decay, float pitch, float pitchEnd, float noise, float noiseHz) {
    Instrument i;
    i.wave = kTriangle;
    i.attack = 0.001f;
    i.decay = decay;
    i.sustain = 0;
    i.release = 0.02f;
    i.pitch = pitch;
    i.pitchEnd = pitchEnd;
    i.noise = noise;
    i.noiseHz = noiseHz;
    return i;
}

}  // namespace

const Wave& wave(int id) {
    static const auto waves = buildWaves();
    return waves[std::clamp(id, 0, int(kWaveCount) - 1)];
}

Instrument melodic(InstrumentSet set, int program) {
    program &= 127;
    if (set == InstrumentSet::Famicom) return famicom(program);
    if (set == InstrumentSet::Amiga) return amiga(program);
    if (set == InstrumentSet::GameBoy) return gameboy(program);
    if (set == InstrumentSet::Gba) return gba(program);
    if (set == InstrumentSet::X16) return x16(program);
    if (set == InstrumentSet::Snes) return snes(program);
    if (set == InstrumentSet::Genesis) return genesis(program);
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.wave = set == InstrumentSet::Triangle ? int(kTriangle) : kVariants[program / 8][program % 8];
    i.attack = f.a;
    i.decay = f.d;
    i.sustain = f.s;
    i.release = f.r;
    i.vibrato = f.v;
    if (program == 47) i = {kTriangle, .001f, .6f, 0, .1f};           // timpani
    if (program == 45) i = {kPulse25, .001f, .35f, 0, .05f};          // pizzicato
    if (program == 119) i = {kBright, 1.2f, .05f, 0, .05f};           // reverse cymbal
    if (set == InstrumentSet::Triangle) i.wave = kTriangle;
    if (set == InstrumentSet::Pulse) {
        if (program / 8 == 4) i.wave = kTriangle;
        else if (i.wave != kPulse25 && i.wave != kPulse12) i.wave = program % 2 ? kPulse25 : kSquare;
    } else if (set == InstrumentSet::Chip) {
        i = {program / 8 == 4 ? kTriangle : kSquare, .001f, .01f, 1, .01f};
    }
    return i;
}

Instrument percussion(DrumSet set, int key) {
    Instrument i;
    switch (key) {
        case 35: case 36: i = drum(.16f, 150, 45, .08f, 3000); break;          // kick
        case 37:          i = drum(.04f, 900, 700, .3f, 9000); break;          // side stick
        case 38: case 40: i = drum(.17f, 220, 150, .75f, 11000); break;        // snare
        case 39:          i = drum(.14f, 0, 0, 1, 7000); break;                // clap
        case 41: case 43: i = drum(.25f, 130, 70, .12f, 4000); break;          // low toms
        case 45: case 47: i = drum(.22f, 190, 110, .12f, 5000); break;         // mid toms
        case 48: case 50: i = drum(.19f, 270, 170, .12f, 6000); break;         // high toms
        case 42: case 44: i = drum(.05f, 0, 0, 1, 24000); break;               // closed hat
        case 46:          i = drum(.30f, 0, 0, 1, 24000); break;               // open hat
        case 49: case 57: case 55: case 52: i = drum(1.1f, 0, 0, 1, 17000); break;  // cymbals
        case 51: case 59: case 53: i = drum(.6f, 1250, 1250, .35f, 20000); break;   // ride
        case 54:          i = drum(.12f, 0, 0, 1, 20000); break;               // tambourine
        case 56:          i = drum(.18f, 800, 780, 0, 0); i.wave = kSquare; break;  // cowbell
        default:
            if (key >= 60 && key <= 68) i = drum(.12f, 500.f - 30 * (key - 60), 350.f - 20 * (key - 60), .05f, 6000);
            else if (key >= 69 && key <= 70) i = drum(.06f, 0, 0, 1, 18000);
            else if (key >= 75 && key <= 77) i = drum(.05f, 1100.f - 120 * (key - 75), 900, 0, 0);
            else if (key >= 80 && key <= 81) i = drum(key == 81 ? .7f : .06f, 2600, 2600, 0, 0);
            else i = drum(.08f, 400, 300, .5f, 9000);
    }
    if (set == DrumSet::Noise) {  // every hit is shaped noise, as on a bare PSG
        i.noiseHz = i.noiseHz > 0 ? i.noiseHz : std::max(2000.f, i.pitch * 8);
        i.noise = 1;
        i.pitch = i.pitchEnd = 0;
    } else if (set == DrumSet::Famicom) {  // triangle kick and toms, register noise
        i.steps = 15;
        i.lfsr = true;
        const bool kickOrTom = key == 35 || key == 36 || key == 41 || key == 43 || key == 45 ||
                               key == 47 || key == 48 || key == 50;
        if (kickOrTom) {
            i.wave = kNesTriangle;
            i.noise = 0;
            i.steps = 0;
        } else {
            i.noiseHz = i.noiseHz > 0 ? i.noiseHz : std::max(4000.f, i.pitch * 10);
            i.noise = 1;
            i.pitch = i.pitchEnd = 0;
            i.shortNoise = key == 37 || key == 51 || key == 53 || key == 56 || key >= 75;
        }
    } else if (set == DrumSet::Amiga) {  // short 8-bit samples at tracker rates
        i.hold = i.pitch > 0 ? 8287.f : 16574.f;
        i.steps = 64;
        if (i.pitch > 0) i.click = 0.01f;
    } else if (set == DrumSet::GameBoy) {  // noise channel, pulse sweeps
        i.lfsr = true;
        i.steps = 15;
        if (i.pitch > 0) {
            i.wave = kSquare;
            i.noise = key == 38 || key == 40 ? 0.8f : 0;
            i.noiseHz = i.noise > 0 ? 9000.f : 0;
        }
        i.shortNoise = key == 37 || key == 56 || key >= 75;
        i.decay *= 0.8f;
    } else if (set == DrumSet::Gba) {
        i.cutoff = i.cutoffEnd = key == 35 || key == 36 ? 3000.f : i.pitch > 0 ? 9000.f : 14000.f;
        if (i.pitch > 0) i.click = 0.005f;
    } else if (set == DrumSet::X16) {  // generator noise, triangle bodies
        i.steps = 63;
        if (i.pitch > 0) {
            i.osc = Osc::PsgTriangle;
            i.click = 0.01f;
        }
    } else if (set == DrumSet::Snes) {  // round, filtered hits at a low sample rate
        i.cutoff = i.cutoffEnd = key == 35 || key == 36 ? 2600.f : i.pitch > 0 ? 7500.f : 12000.f;
        if (i.pitch > 0) i.click = 0.006f;
        i.decay *= 1.15f;
    } else if (set == DrumSet::Genesis) {  // punchy 8-bit samples, shift-register hats
        if (i.pitch > 0) {
            i.hold = 11025;
            i.steps = 0;
            i.pitch *= 1.3f;
            i.click = 0.008f;
        } else {
            i.lfsr = true;
            i.steps = 15;
        }
    }
    return i;
}

Instrument fmMelodic(int program) {
    // ratio, index, index sustain, index decay, feedback, half sine
    struct Tone { float ratio, index, sustain, decay, feedback; bool half; };
    static constexpr Tone kTones[16] = {
        {1, 2.6f, .15f, .6f, 0, false},   {3.5f, 2.2f, .10f, .5f, 0, false},
        {2, 1.1f, 1, .1f, .3f, false},    {3, 2.4f, .20f, .4f, 0, false},
        {1, 2.0f, .30f, .2f, .4f, false}, {1, 1.6f, .70f, .3f, .7f, false},
        {1, 1.3f, .80f, .5f, .5f, false}, {1, 2.8f, .65f, .12f, .5f, false},
        {2, 1.9f, .70f, .2f, .3f, false}, {2, .5f, .60f, .2f, 0, false},
        {1, 3.0f, .80f, .3f, .6f, true},  {2, 1.0f, .60f, .9f, .2f, false},
        {5, 1.4f, .40f, 1.2f, .2f, false},{3, 2.1f, .25f, .3f, .2f, true},
        {1.41f, 3.0f, .05f, .15f, 0, false}, {7, 3.5f, .50f, .8f, .9f, false},
    };
    program &= 127;
    Instrument i = melodic(InstrumentSet::Full, program);
    const Tone& t = kTones[program / 8];
    i.ratio = t.ratio;
    i.index = t.index * (1 + (program % 8 - 3) * 0.07f);
    i.indexSustain = t.sustain;
    i.indexDecay = t.decay;
    i.feedback = t.feedback;
    i.halfSine = t.half;
    if (program == 29 || program == 30) {  // distortion guitar
        i = melodic(InstrumentSet::Full, program);
        i.sustain = 0.7f;
        i.decay = 1.0f;
        i.ratio = 1;
        i.index = 4.2f;
        i.indexSustain = 0.75f;
        i.feedback = 1.3f;
        i.halfSine = true;
    }
    return i;
}

int rhythmGroup(int key) {
    switch (key) {
        case 35: case 36: return 0;                              // bass drum
        case 37: case 38: case 39: case 40: return 1;            // snare
        case 42: case 44: case 46: case 54: return 3;            // hi-hat
        case 49: case 51: case 52: case 53: case 55: case 57: case 59: return 4;  // cymbal
        default: return 2;                                       // tom and the rest
    }
}

const char* programName(int program) { return kNames[program & 127]; }

}  // namespace cw
