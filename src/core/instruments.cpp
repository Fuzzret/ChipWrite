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
                // 32 levels, as the PC Engine's wave memory has.
                case kPcePiano:   s[i] = h(1) + .55 * h(2) + .35 * h(3) + .2 * h(4) + .2 * h(6) + .1 * h(8); break;
                case kPceBell:    s[i] = h(1) + .55 * h(4) + .3 * h(7) + .2 * h(11); break;
                case kPceOrgan:   s[i] = h(1) + .8 * h(2) + .5 * h(3) + .55 * h(4) + .3 * h(8); break;
                case kPceGuitar:  s[i] = h(1) + .7 * h(2) + .3 * h(3) + .4 * h(4) + .25 * h(5) + .2 * h(7); break;
                case kPceBass:    s[i] = h(1) + .7 * h(2) + .35 * h(3) + .15 * h(5); break;
                case kPceStrings: s[i] = h(1) + .55 * h(2) + .45 * h(3) + .3 * h(4) + .25 * h(5) + .2 * h(6) + .15 * h(8); break;
                case kPceBrass:   s[i] = h(1) + .9 * h(2) + .75 * h(3) + .55 * h(4) + .4 * h(5) + .25 * h(6) + .15 * h(7); break;
                case kPceReed:    s[i] = h(1) + .12 * h(2) + .7 * h(3) + .15 * h(4) + .45 * h(5) + .25 * h(7); break;
                case kPceChoir:   s[i] = h(1) + .4 * h(2) + .25 * h(3) + .08 * h(4); break;
                default:        s[i] = h(1) + 0.3 * h(3) + 0.25 * std::cos(5 * a); break;
            }
        }
        if (id >= kPcePiano) {
            double most = 0;
            for (double v : s) most = std::max(most, std::abs(v));
            for (double& v : s) v = std::round((v / most + 1) * 15.5);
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

// The console sets give in the level that is heard; the envelope runs on its
// square root, since `natural` squares it again.
Instrument natural(Instrument i) {
    i.natural = true;
    i.sustain = std::sqrt(i.sustain);
    if (i.sustain < 0.3f) i.decay *= 1.5f;  // the curve is near silence for much of it
    i.release *= 1.4f;
    return i;
}

// The envelope of the General MIDI family, within what a set's machine could do.
Instrument shaped(int program, float slowest, float longest) {
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.attack = std::min(f.a, slowest);
    i.decay = f.d;
    i.sustain = f.s;
    i.release = std::min(f.r, longest);
    i.vibrato = f.v;
    if (program == 45) i.decay = .30f, i.sustain = 0, i.attack = .002f, i.vibrato = 0;                // pizzicato
    if (program == 46) i.decay = 1.2f, i.sustain = 0, i.attack = .002f, i.vibrato = 0;                // harp
    if (program == 47) i.decay = .70f, i.sustain = 0, i.attack = .002f, i.vibrato = 0;                // timpani
    if (program == 55) i.decay = .45f, i.sustain = .10f, i.attack = .002f, i.vibrato = 0;             // orchestra hit
    if (program == 28) i.decay = .18f;                                                                // muted guitar
    if (program == 29 || program == 30) i.decay = .6f, i.sustain = .6f, i.vibrato = .05f;             // driven guitars
    return i;
}

int widthOf(char c) { return c == '1' ? kPulse12 : c == '2' ? kPulse25 : c == '5' ? kSquare : int(kNesTriangle); }

// Three pulse widths and the stepped triangle; volume moves in 16 steps. Many
// notes begin on another width for a frame or two, as the games' music did.
Instrument famicom(int program) {
    // One letter per program: the width it settles on, and the one it starts with.
    static constexpr const char* kSettled[16] = {
        "22252211", "5t5t1522", "55225555", "22521155", "tttttttt", "22222255", "22255255", "22212222",
        "55221115", "55555tt5", "52t52522", "25525225", "52125252", "12121221", "5t5tttt1", "25t51522"};
    static constexpr const char* kStarts[16] = {
        "55525555", "1t1t2211", "22552222", "55252211", "tttttttt", "11111122", "55522522", "55555555",
        "22555552", "22222tt2", "25t25255", "52252552", "15515121", "25252552", "1t1tttt5", "52t25255"};
    Instrument i = shaped(program, 0.05f, 0.10f);
    i.wave = widthOf(kSettled[program / 8][program % 8]);
    i.strikeWave = widthOf(kStarts[program / 8][program % 8]);
    i.strikeTime = i.strikeWave == i.wave ? 0 : 0.034f;
    i.vibrato = i.vibrato > 0 ? 0.16f : 0;
    i.steps = i.wave == kNesTriangle ? 0 : 15;  // the triangle has no volume steps
    return natural(i);
}

struct Choice { int source; float chorus; };

// Which recording the two sets that play samples use.
Choice recordingFor(int program) {
    static constexpr int kSource[16] = {
        kSmPiano, kSmMallet, kSmOrgan, kSmGuitar, kSmBass, kSmStrings, kSmStrings, kSmBrass,
        kSmReed,  kSmFlute,  kSmLead,  kSmPad,    kSmPad,  kSmGuitar,  kSmMallet,  kSmPad};
    Choice c{kSource[program / 8], 0};
    if (program == 4 || program == 5 || program == 9 || program == 10 || program == 14 || program == 88 ||
        program == 98 || program == 112)
        c.source = kSmBell;
    if (program == 29 || program == 30) c.source = kSmDrive;
    if (program == 45 || program == 46) c.source = kSmGuitar;
    if (program == 47) c.source = kSmMallet;
    if ((program >= 52 && program <= 54) || program == 85 || program == 91 || program == 94) c.source = kSmChoir;
    if (program == 38 || program == 39 || program == 87) c.source = kSmLead;
    if (program == 109 || program == 111) c.source = kSmReed;
    if (program == 110) c.source = kSmStrings;
    if (program / 8 == 6 || program / 8 == 11) c.chorus = 0.09f;
    return c;
}

// Tracker-style 8-bit samples, held from one step to the next, then the
// gentle filter of the machine's output.
Instrument amiga(int program) {
    Instrument i = shaped(program, 0.12f, 0.30f);
    i.osc = Osc::Sampled;
    i.source = recordingFor(program).source;
    i.stepped = true;
    i.cutoff = i.cutoffEnd = 7500;
    i.vibrato = i.vibrato > 0 ? i.vibrato + 0.08f : 0;  // tracker vibrato is obvious
    i.steps = 64;
    return natural(i);
}

// Two pulse channels and a 4-bit wave channel.
Instrument gameboy(int program) {
    static constexpr int kShape[16] = {
        kPulse25, kGbBell, kGbOrgan, kPulse12, kGbBass, kGbSaw,   kGbSaw,   kPulse25,
        kSquare,  kSquare, kPulse25, kGbOrgan, kGbBell, kPulse12, kPulse12, kGbSaw};
    Instrument i = shaped(program, 0.04f, 0.09f);
    i.wave = kShape[program / 8];
    if (program >= 80 && program < 88) i.wave = program % 2 ? kPulse25 : kSquare;
    if (program >= 64 && program < 80 && program % 2) i.wave = kPulse25;
    if (program == 45 || program == 46) i.wave = kPulse25;
    if (program == 47) i.wave = kGbBass;
    if (i.wave < kGbBass) {  // the pulses change width on the way in
        i.strikeWave = i.wave == kSquare ? kPulse25 : kSquare;
        i.strikeTime = 0.03f;
    }
    i.decay *= 0.9f;
    i.vibrato = i.vibrato > 0 ? 0.14f : 0;
    i.steps = 15;
    return natural(i);
}

// The X16 pairs a YM2151 FM chip with a 16-voice pulse/saw/triangle generator.
Instrument x16(int program) {
    struct Sound { Osc osc; float duty, pwm; };
    static constexpr Sound kSounds[16] = {
        {Osc::Fm4, 0, 0},           {Osc::Fm4, 0, 0},          {Osc::Fm4, 0, 0},
        {Osc::PsgPulse, .24f, .06f}, {Osc::Fm4, 0, 0},         {Osc::Fm4, 0, 0},
        {Osc::PsgSaw, 0, 0},        {Osc::Fm4, 0, 0},          {Osc::Fm4, 0, 0},
        {Osc::PsgTriangle, 0, 0},   {Osc::PsgPulse, .40f, .16f}, {Osc::PsgPulse, .35f, .22f},
        {Osc::Fm4, 0, 0},           {Osc::PsgPulse, .15f, .03f}, {Osc::Fm4, 0, 0},
        {Osc::PsgSaw, 0, 0}};
    const Sound& s = kSounds[program / 8];
    Instrument i = shaped(program, 0.15f, 0.40f);
    i.osc = s.osc;
    i.duty = s.duty;
    i.pwm = s.pwm;
    if (program == 29 || program == 30) i.osc = Osc::Fm4;             // driven guitars need FM
    if (program == 81 || program == 84 || program == 86) i.osc = Osc::PsgSaw;
    if (program >= 52 && program <= 54) i.osc = Osc::Fm4;             // voices
    i.source = patchFor(program);
    const int family = program / 8;
    i.chorus = i.osc == Osc::Fm4 ? 0 : family == 6 || family == 10 || family == 11 ? 0.10f : 0;  // a second voice
    i.steps = i.osc == Osc::Fm4 ? 0 : 63;
    return natural(i);
}

// Looped samples with soft attacks; ensembles get a second detuned layer.
Instrument snes(int program) {
    const Choice choice = recordingFor(program);
    Instrument i = shaped(program, 0.12f, 0.40f);
    i.osc = Osc::Sampled;
    i.source = choice.source;
    i.chorus = choice.chorus;
    i.attack = std::max(i.attack, 0.003f);
    i.release = std::max(i.release, 0.1f);
    return natural(i);
}

Instrument genesis(int program) {
    Instrument i = shaped(program, 0.12f, 0.30f);
    i.osc = Osc::Fm4;
    i.source = patchFor(program);
    return natural(i);
}

// Pure triangles. Overtones come from a second one above, and width from one beside it.
Instrument triangle(int program) {
    static constexpr int kAbove[16] = {12, 24, 12, 12, 0, 12, 0, 12, 19, 12, 12, 12, 24, 12, 24, 19};
    static constexpr float kMix[16] = {.22f, .22f, .45f, .20f, 0, .16f, 0, .34f, .24f, .10f, .26f, .20f, .28f, .26f, .20f, .3f};
    const int family = program / 8;
    Instrument i = shaped(program, 0.12f, 0.35f);
    i.osc = Osc::PsgTriangle;
    i.above = kAbove[family];
    i.aboveMix = kMix[family];
    i.chorus = family == 6 || family == 11 ? 0.10f : 0;
    return natural(i);
}

// The C64's SID: pulses whose width sweeps, saws and triangles, through one
// resonant filter that closes (or opens) as the note goes on.
Instrument commodore64(int program) {
    struct Sound { Osc osc; float duty, pwm, rate, from, to, resonance, ring; };
    constexpr Osc P = Osc::PsgPulse, S = Osc::PsgSaw, T = Osc::PsgTriangle;
    static constexpr Sound kSounds[16] = {
        {P, .30f, .10f, 1.4f, 5500, 1500, .30f, 0}, {T, 0, 0, 1, 0, 0, 0, 3.5f},
        {P, .50f, .12f, 1.2f, 5000, 5000, .10f, 0}, {P, .18f, .08f, 1.6f, 5000, 1100, .40f, 0},
        {S, 0, 0, 1, 2200, 420, .50f, 0},           {S, 0, 0, 1, 3800, 3200, .20f, 0},
        {P, .50f, .30f, .7f, 4200, 3600, .15f, 0},  {S, 0, 0, 1, 1300, 4200, .30f, 0},
        {P, .22f, .05f, 2, 4200, 3400, .25f, 0},    {T, 0, 0, 1, 0, 0, 0, 0},
        {P, .40f, .28f, 2.4f, 9000, 6500, .25f, 0}, {P, .50f, .36f, .45f, 1400, 3600, .45f, 0},
        {T, 0, 0, 1, 0, 0, 0, 1.5f},                {P, .12f, .04f, 2, 6000, 2200, .40f, 0},
        {T, 0, 0, 1, 0, 0, 0, 2.7f},                {S, 0, 0, 1, 5000, 700, .70f, 0}};
    Instrument i = shaped(program, 0.15f, 0.40f);
    const Sound& s = kSounds[program / 8];
    i.osc = s.osc;
    i.duty = s.duty + (s.osc == P ? (program % 4) * 0.02f : 0);
    i.pwm = s.pwm;
    i.pwmRate = s.rate;
    i.cutoff = s.from;
    i.cutoffEnd = s.to;
    i.resonance = s.resonance;
    i.ring = s.ring;
    if (program == 81 || program == 84 || program == 87) i.osc = S;
    if (program == 38 || program == 39) i.osc = P, i.duty = .35f, i.pwm = .2f;
    if (program == 29 || program == 30) i.osc = S, i.cutoff = 6500, i.cutoffEnd = 3500, i.resonance = .55f;
    if (program == 45 || program == 46) i.osc = P, i.duty = .25f, i.cutoffEnd = 1300;
    if (program == 47) i.osc = T, i.cutoff = 0;
    if (i.vibrato > 0) i.vibrato = 0.18f;
    return natural(i);
}

// The PC Engine: 32-step waves of 5 bits, volume in 1.5 dB steps, and two
// channels a little apart for anything wide.
Instrument pcEngine(int program) {
    static constexpr int kShape[16] = {kPcePiano, kPceBell,  kPceOrgan, kPceGuitar, kPceBass,  kPceStrings, kPceStrings, kPceBrass,
                                       kPceReed,  kPceChoir, kSquare,   kPceChoir,  kPceBell,  kPceGuitar,  kPceBell,    kPceStrings};
    Instrument i = shaped(program, 0.10f, 0.20f);
    const int family = program / 8;
    i.wave = kShape[family];
    if (program == 4 || program == 5 || program == 7) i.wave = kPceBell;
    if (program == 28 || program == 37) i.wave = kPulse25;
    if (program == 29 || program == 30) i.wave = kPceBrass;
    if (program == 38 || program == 39 || program == 81 || program == 87) i.wave = kSaw;
    if (program == 45 || program == 46) i.wave = kPcePiano;
    if (program == 47) i.wave = kPceBass;
    if (program >= 52 && program <= 54) i.wave = kPceChoir;
    if (family == 0 || family == 3 || family == 4) i.strikeWave = kPceBrass, i.strikeTime = 0.025f;  // a brighter start
    i.chorus = family == 6 || family == 11 ? 0.12f : family == 10 ? 0.06f : 0;
    if (i.vibrato > 0) i.vibrato = 0.16f;
    i.steps = 31;
    i.stepDb = 1.5f;
    return natural(i);
}

// The Master System: nothing but squares in 2 dB steps. Its music got variety from
// the shape of the notes, and from a second channel an octave up or slightly off.
Instrument masterSystem(int program) {
    static constexpr int kAbove[16] = {12, 24, 12, 0, 0, 0, 0, 12, 0, 0, 0, 7, 19, 12, 24, 7};
    static constexpr float kMix[16] = {.18f, .30f, .45f, 0, 0, 0, 0, .25f, 0, 0, 0, .25f, .30f, .20f, .25f, .4f};
    static constexpr float kApart[16] = {0, 0, 0, 0, 0, 0, .10f, 0, 0, 0, .07f, .12f, 0, 0, 0, .15f};
    Instrument i = shaped(program, 0.05f, 0.12f);
    const int family = program / 8;
    i.osc = Osc::PsgPulse;
    i.above = kAbove[family];
    i.aboveMix = kMix[family];
    i.chorus = kApart[family];
    if (i.vibrato > 0) i.vibrato = 0.15f;
    i.steps = 15;
    i.stepDb = 2;
    return natural(i);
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
    if (set == InstrumentSet::X16) return x16(program);
    if (set == InstrumentSet::Snes || set == InstrumentSet::Gba) return snes(program);
    if (set == InstrumentSet::Genesis) return genesis(program);
    if (set == InstrumentSet::Triangle) return triangle(program);
    if (set == InstrumentSet::Commodore64) return commodore64(program);
    if (set == InstrumentSet::PcEngine) return pcEngine(program);
    if (set == InstrumentSet::MasterSystem) return masterSystem(program);
    const Family& f = kFamilies[program / 8];
    Instrument i;
    i.wave = kVariants[program / 8][program % 8];
    i.attack = f.a;
    i.decay = f.d;
    i.sustain = f.s;
    i.release = f.r;
    i.vibrato = f.v;
    if (program == 47) i = {kTriangle, .001f, .6f, 0, .1f};           // timpani
    if (program == 45) i = {kPulse25, .001f, .35f, 0, .05f};          // pizzicato
    if (program == 119) i = {kBright, 1.2f, .05f, 0, .05f};           // reverse cymbal
    if (set == InstrumentSet::Pulse) {
        if (program / 8 == 4) i.wave = kTriangle;
        else if (i.wave != kPulse25 && i.wave != kPulse12) i.wave = program % 2 ? kPulse25 : kSquare;
    } else if (set == InstrumentSet::Chip) {
        i = {program / 8 == 4 ? kTriangle : kSquare, .001f, .01f, 1, .01f};
    }
    return i;
}

DrumSet matchingDrums(InstrumentSet set) {
    if (set >= InstrumentSet::Famicom && set <= InstrumentSet::X16)
        return DrumSet(int(set) - int(InstrumentSet::Famicom) + int(DrumSet::Famicom));
    if (set >= InstrumentSet::Commodore64) return DrumSet(int(set) - int(InstrumentSet::Commodore64) + int(DrumSet::Commodore64));
    return DrumSet::Standard;
}

Hardware hardware(InstrumentSet set) {
    switch (set) {
        case InstrumentSet::Famicom: return {2, 1, 2, false};  // pulses and triangle; noise and samples
        case InstrumentSet::GameBoy: return {2, 1, 1, false};  // pulses and wave; noise
        case InstrumentSet::MasterSystem: return {3, 0, 1, false};
        case InstrumentSet::Genesis: return {6, 0, 2, false};  // FM; samples and noise
        case InstrumentSet::X16: return {16, 8, 4, false};     // PSG and FM
        case InstrumentSet::Commodore64: return {3, 0, 1, true};
        case InstrumentSet::Amiga: return {4, 0, 2, true};
        case InstrumentSet::PcEngine: return {6, 0, 2, true};
        case InstrumentSet::Snes: case InstrumentSet::Gba: return {8, 0, 3, true};
        default: return {};
    }
}

bool usesSecond(InstrumentSet set, const Instrument& in) {
    if (set == InstrumentSet::Famicom) return in.wave == kNesTriangle;
    if (set == InstrumentSet::GameBoy) return in.wave >= kGbBass && in.wave <= kGbSaw;
    if (set == InstrumentSet::X16) return in.osc == Osc::Fm4;
    return false;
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
        const bool snare = key == 38 || key == 40;
        const bool kickOrTom = key == 35 || key == 36 || key == 41 || key == 43 || key == 45 ||
                               key == 47 || key == 48 || key == 50;
        if (kickOrTom) {
            i.wave = kNesTriangle;
            i.noise = 0;
            i.steps = 0;
            i.pitch *= 1.5f;
            i.click = 0.006f;  // the noise channel joins in for a moment
        } else if (snare) {    // noise, with the triangle knocking underneath
            i.wave = kNesTriangle;
            i.pitch = key == 38 ? 260.f : 330.f;
            i.pitchEnd = 120;
            i.noise = 0.72f;
            i.noiseHz = 13983;
        } else {
            i.noiseHz = i.noiseHz > 0 ? i.noiseHz : std::max(4000.f, i.pitch * 10);
            i.noise = 1;
            i.pitch = i.pitchEnd = 0;
            i.shortNoise = key == 37 || key == 51 || key == 53 || key == 56 || key >= 75;
            // The nearest of the rates the noise channel has.
            float best = 0;
            for (int period : {8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068})
                if (const float hz = 1789773.f / float(period); std::abs(hz - i.noiseHz) < std::abs(best - i.noiseHz)) best = hz;
            i.noiseHz = best;
        }
    } else if (set == DrumSet::Amiga) {  // short 8-bit samples at tracker rates
        i.hold = i.pitch > 0 ? 8287.f : 16574.f;
        i.steps = 64;
        if (i.pitch > 0) i.click = 0.01f;
    } else if (set == DrumSet::GameBoy) {  // noise channel, pulse sweeps
        i.lfsr = true;
        i.steps = 15;
        if (i.pitch > 0) {
            const bool snare = key == 38 || key == 40, low = i.pitch < 300 && !snare;
            i.wave = low ? int(kNesTriangle) : int(kSquare);  // kicks and toms on the wave channel
            if (low) i.pitch *= 1.4f, i.click = 0.005f;
            i.noise = snare ? 0.8f : 0;
            i.noiseHz = snare ? 11000.f : 0;
        }
        i.shortNoise = key == 37 || key == 56 || key >= 75;
        i.decay *= 0.8f;
    } else if (set == DrumSet::X16) {  // generator noise, triangle bodies
        i.steps = 63;
        if (i.pitch > 0) {
            i.osc = Osc::PsgTriangle;
            i.click = 0.01f;
        }
    } else if (set == DrumSet::Snes || set == DrumSet::Gba) {  // round, ringing hits
        if (i.pitch > 0) i.click = 0.006f;
        i.decay *= 1.15f;
    } else if (set == DrumSet::Genesis) {  // punchy 8-bit samples, shift-register hats
        if (i.pitch > 0) {
            i.hold = 16000;
            i.steps = 0;
            i.pitch *= 1.3f;
            i.click = 0.008f;
        } else {
            i.lfsr = true;
            i.steps = 15;
        }
    } else if (set == DrumSet::Commodore64) {  // one voice that jumps from noise to a falling wave
        const bool snare = key == 38 || key == 40;
        if (i.pitch > 0) {
            i.osc = i.pitch < 300 ? Osc::PsgTriangle : Osc::PsgPulse;
            i.pitch *= snare ? 1.2f : 1.8f;
            i.click = snare ? 0 : 0.012f;
            i.noise = snare ? 0.7f : 0;
        }
        if (i.noise > 0) i.cutoff = snare ? 9000.f : 14000.f, i.cutoffEnd = snare ? 3500.f : 9000.f, i.resonance = .2f;
    } else if (set == DrumSet::PcEngine) {  // the noise of the last two channels, round waves for the rest
        i.steps = 31;
        i.stepDb = 1.5f;
        if (i.pitch > 0) i.wave = i.pitch < 300 ? int(kSine) : int(kPceBell), i.pitch *= 1.3f, i.click = 0.008f;
    } else if (set == DrumSet::MasterSystem) {  // three noise rates, or a falling square
        i.steps = 15;
        i.stepDb = 2;
        const bool snare = key == 38 || key == 40, ringing = i.noise > 0 && !snare && i.pitch <= 0;
        if (i.pitch > 0) {
            i.osc = Osc::PsgPulse;
            i.duty = .5f;
            i.click = snare ? 0 : 0.008f;
            i.noise = snare ? .8f : 0;
        }
        i.noiseHz = ringing && i.noiseHz > 15000 ? 6991.f * 2 : 6991.f;  // counted twice: the register flips at both edges
    }
    if (set != DrumSet::Standard && set != DrumSet::Noise) {
        i.natural = true;  // sweeps and levels fall away in a curve
        i.decay *= 1.3f;
        i.release *= 1.5f;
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
