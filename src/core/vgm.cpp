// VGM and VGZ: a log of what a game wrote to its sound chips. Plays the Genesis
// and Master System chips, and the AY, Game Boy and NES ones.
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "ay8910.hpp"
#include "chiptune.hpp"
#include "gbapu.hpp"
#include "inflate.hpp"
#include "nesapu.hpp"
#include "ym2612.hpp"

namespace cw {
namespace {

struct Log {
    std::vector<uint8_t> data;
    size_t start = 0, loop = 0;  // loop 0: plays once
    double psg = 0, fm = 0, ay = 0, gb = 0, nes = 0;  // clocks, 0 for a chip that is not there
    int version = 0;
    uint8_t u8(size_t at) const { return at < data.size() ? data[at] : 0; }
    int le16(size_t at) const { return u8(at) | u8(at + 1) << 8; }
    uint32_t le32(size_t at) const { return uint32_t(le16(at)) | uint32_t(le16(at + 2)) << 16; }
};

std::vector<std::string> names(const Log& log) {
    std::vector<std::string> out;
    if (log.fm > 0)
        for (int i = 1; i <= 6; ++i) out.push_back("FM " + std::to_string(i));
    if (log.psg > 0) out.insert(out.end(), {"Square 1", "Square 2", "Square 3", "Noise"});
    if (log.ay > 0) out.insert(out.end(), {"AY 1", "AY 2", "AY 3"});
    if (log.gb > 0) out.insert(out.end(), {"GB square 1", "GB square 2", "GB wave", "GB noise"});
    if (log.nes > 0) out.insert(out.end(), {"NES pulse 1", "NES pulse 2", "NES triangle", "NES noise", "NES samples"});
    return out;
}

class VgmTune : public ChipTune {
public:
    VgmTune(std::shared_ptr<const Log> log, int rate)
        : ChipTune(rate, int(names(*log).size()), 60), log_(std::move(log)), names_(names(*log_)), at_(log_->start) {
        gain_ = log_->fm > 0 ? 0.22f : 0.25f;
        fm_.clock = log_->fm;
        psg_.clock = log_->psg;
        nes_.clock = log_->nes;
        if (log_->nes > 0) {
            memory_.assign(65536, 0);
            nes_.memory = [this](uint16_t at) { return memory_[at]; };
        }
    }
    std::string channelName(int c) const override { return names_[size_t(std::clamp(c, 0, int(names_.size()) - 1))]; }

protected:
    void play() override {}
    void chip(float*, float*) override {}

    void sample(double speed, float* value, float* pan) override {
        for (int guard = 0; wait_ <= 0 && !over_ && guard < 20000; ++guard) command();
        if (wait_ > 0) wait_ -= 44100.0 / rate_ * speed;
        if (stream_.on)
            for (stream_.due += stream_.rate / rate_ * speed; stream_.due >= 1; stream_.due -= 1) {
                if (stream_.at >= stream_.end) {
                    if (!stream_.loops) { stream_.on = false; break; }
                    stream_.at = stream_.begin;
                }
                if (stream_.at < pcm_.size()) fm_.write(0, 0x2A, pcm_[stream_.at]);
                stream_.at += size_t(std::max(stream_.step, 1));
            }
        int c = 0;
        if (log_->fm > 0) { fm_.render(value, pan, rate_); c += 6; }
        if (log_->psg > 0) {
            psg_.render(value + c, pan + c, rate_);
            for (int i = 0; i < 4; ++i) value[c + i] *= log_->fm > 0 ? 0.5f : 1.0f;  // quieter beside the FM chip
            c += 4;
        }
        if (log_->ay > 0) { ay_.render(value + c, log_->ay, rate_); c += 3; }
        if (log_->gb > 0) { gb_.render(value + c, pan + c, rate_); c += 4; }
        if (log_->nes > 0) nes_.render(value + c, rate_);
        settle(value);
    }

private:
    void block() {  // 0x67, then 0x66, type, size and data
        const int type = log_->u8(at_ + 1);
        const size_t size = log_->le32(at_ + 2) & 0x7FFFFFFF, from = std::min(at_ + 6, log_->data.size());
        const size_t have = std::min(size, log_->data.size() - from);
        const uint8_t* bytes = log_->data.data() + from;
        if (type == 0 && !looped_) {
            blocks_.push_back({pcm_.size(), have});
            pcm_.insert(pcm_.end(), bytes, bytes + have);
        }
        if (type == 0xC2 && !memory_.empty())
            for (size_t i = 2; i < have; ++i) memory_[(size_t(log_->le16(from)) + i - 2) & 0xFFFF] = bytes[i];
        at_ = from + have;
    }
    void startStream(size_t from, size_t length, bool loops) {
        stream_.begin = stream_.at = from;
        stream_.end = std::min(from + length, pcm_.size());
        stream_.loops = loops;
        stream_.on = stream_.usable && stream_.end > from;
        stream_.due = 0;
    }

    void command() {
        if (at_ >= log_->data.size()) return end();
        const int op = log_->data[at_++];
        const int a = log_->u8(at_), b = log_->u8(at_ + 1);
        if (op >= 0x70 && op < 0x80) { wait_ += (op & 15) + 1; return; }
        if (op >= 0x80 && op < 0x90) {
            if (seek_ < pcm_.size()) fm_.write(0, 0x2A, pcm_[seek_]);
            ++seek_;
            wait_ += op & 15;
            return;
        }
        switch (op) {
            case 0x4F: psg_.stereo(uint8_t(a)); ++at_; return;
            case 0x50: psg_.write(uint8_t(a)); ++at_; return;
            case 0x52: case 0x53: fm_.write(op & 1, uint8_t(a), uint8_t(b)); at_ += 2; return;
            case 0x61: wait_ += log_->le16(at_); at_ += 2; return;
            case 0x62: wait_ += 735; return;
            case 0x63: wait_ += 882; return;
            case 0x66: return end();
            case 0x67: block(); return;
            case 0x68: at_ += 11; return;
            case 0x90:  // a stream of samples to one register; only the FM chip's is known
                stream_.usable = (log_->u8(at_ + 1) & 127) == 2 && log_->u8(at_ + 3) == 0x2A;
                at_ += 4;
                return;
            case 0x91: stream_.step = log_->u8(at_ + 2); at_ += 4; return;
            case 0x92: stream_.rate = std::min<uint32_t>(log_->le32(at_ + 1), 200000); at_ += 5; return;
            case 0x93: {
                const size_t from = log_->le32(at_ + 1), n = log_->le32(at_ + 6);
                const int mode = log_->u8(at_ + 5);
                const size_t step = size_t(std::max(stream_.step, 1));
                startStream(from == 0xFFFFFFFF ? stream_.at : from,
                            (mode & 3) == 3 ? pcm_.size() : (mode & 3) == 2 ? size_t(stream_.rate * double(n) / 1000) * step : n * step,
                            mode & 128);
                at_ += 10;
                return;
            }
            case 0x94: stream_.on = false; ++at_; return;
            case 0x95: {
                const size_t n = size_t(log_->le16(at_ + 1));
                if (n < blocks_.size()) startStream(blocks_[n].first, blocks_[n].second, log_->u8(at_ + 3) & 1);
                at_ += 4;
                return;
            }
            // The top bit of the register means a second chip.
            case 0xA0: if (!(a & 128)) ay_.write(a, uint8_t(b)); at_ += 2; return;
            case 0xB3: if (a < 0x30) gb_.write(uint8_t(a + 0x10), uint8_t(b)); at_ += 2; return;
            case 0xB4: if (a < 0x18) nes_.write(uint16_t(0x4000 + a), uint8_t(b)); at_ += 2; return;
            case 0xE0: seek_ = log_->le32(at_); at_ += 4; return;
            default: break;
        }
        // Other chips: skipped by the length of their commands.
        if (op >= 0x30 && op < 0x40) at_ += 1;
        else if (op >= 0x40 && op < 0x4F) at_ += log_->version >= 0x160 ? 2 : 1;
        else if ((op >= 0x51 && op < 0x60) || (op >= 0xA0 && op < 0xC0)) at_ += 2;
        else if (op >= 0xC0 && op < 0xE0) at_ += 3;
        else if (op >= 0xE1) at_ += 4;
        else end();
    }
    void end() {
        if (!log_->loop) {
            over_ = true;
            return;
        }
        looped_ = true;
        at_ = log_->loop;
        if (wait_ <= 0) wait_ += 1;  // a loop without waits must not hang
    }

    std::shared_ptr<const Log> log_;
    std::vector<std::string> names_;
    size_t at_, seek_ = 0;
    double wait_ = 0;  // in samples at 44100 Hz
    bool over_ = false, looped_ = false;
    std::vector<uint8_t> pcm_, memory_;
    std::vector<std::pair<size_t, size_t>> blocks_;
    struct {
        size_t begin = 0, at = 0, end = 0;
        double rate = 8000, due = 0;
        int step = 1;
        bool on = false, loops = false, usable = false;
    } stream_;
    Ym2612 fm_;
    Sn76489 psg_;
    Ay8910 ay_;
    GbApu gb_;
    NesApu nes_;
};

void addUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out += char(c);
        return;
    }
    const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    static constexpr int kLead[4] = {0, 0xC0, 0xE0, 0xF0};
    out += char(kLead[more] | int(c >> (6 * more)));
    for (int i = more - 1; i >= 0; --i) out += char(0x80 | int(c >> (6 * i) & 63));
}

// The tag's strings are UTF-16, each ending in zero.
std::vector<std::string> tags(const Log& log, size_t at) {
    std::vector<std::string> out;
    if (log.le32(at) != 0x20336447) return out;  // "Gd3 "
    const size_t end = std::min(log.data.size(), at + 12 + log.le32(at + 8));
    std::string text;
    for (at += 12; at + 1 < end; at += 2) {
        uint32_t c = uint32_t(log.le16(at));
        if (!c) {
            out.push_back(text);
            text.clear();
            continue;
        }
        if (c >= 0xD800 && c < 0xDC00 && (log.le16(at + 2) & 0xFC00) == 0xDC00) {
            c = 0x10000 + ((c & 0x3FF) << 10) + uint32_t(log.le16(at + 2) & 0x3FF);
            at += 2;
        }
        if (c >= 32 && (c < 0xD800 || c >= 0xE000)) addUtf8(text, c);
    }
    return out;
}

}  // namespace

std::shared_ptr<const Module> parseVgm(const std::vector<uint8_t>& data) {
    const bool packed = data.size() > 2 && data[0] == 0x1F && data[1] == 0x8B;
    auto log = std::make_shared<Log>();
    if (packed) log->data = gunzip(data);
    else if (data.size() >= 0x40 && data[0] == 'V' && data[1] == 'g') log->data = data;
    if (log->data.size() < 0x40 || log->le32(0) != 0x206D6756) {  // "Vgm "
        if (packed) throw std::runtime_error("The compressed file does not hold a VGM log");
        return nullptr;
    }
    log->version = int(log->le32(8) & 0xFFFF);
    log->start = log->version >= 0x150 && log->le32(0x34) ? 0x34 + size_t(log->le32(0x34)) : 0x40;
    auto clock = [&](size_t at) {  // the top bits tell of a second chip, which is not played
        return at + 4 <= log->start ? double(std::min<uint32_t>(log->le32(at) & 0x3FFFFFFF, 50'000'000)) : 0.0;
    };
    log->psg = clock(0x0C);
    log->fm = log->version >= 0x110 ? clock(0x2C) : clock(0x10) > 5e6 ? clock(0x10) : 0;
    if (log->version >= 0x151) log->ay = clock(0x74);
    if (log->version >= 0x161) log->gb = clock(0x80), log->nes = clock(0x84);
    if (names(*log).empty()) throw std::runtime_error("This VGM file uses sound chips that are not supported");
    const uint32_t total = log->le32(0x18), again = log->le32(0x20);
    if (log->le32(0x1C) && again) log->loop = 0x1C + size_t(log->le32(0x1C));
    if (log->loop >= log->data.size() || log->loop < 0x40) log->loop = 0;

    auto m = std::make_shared<Module>();
    m->format = "VGM";
    if (const uint32_t at = log->le32(0x14)) {
        const auto text = tags(*log, 0x14 + size_t(at));
        auto pick = [&](size_t i) {  // English, else the original
            return i < text.size() && !text[i].empty() ? text[i] : i + 1 < text.size() ? text[i + 1] : std::string();
        };
        m->title = pick(0);
        const std::string game = pick(2);
        if (!game.empty()) m->title += m->title.empty() ? game : " - " + game;
        m->author = pick(6);
    }
    // Twice through the part that repeats, then out.
    const double seconds = std::clamp((double(total) + (log->loop ? double(again) : 0.0)) / 44100, 1.0, 3600.0);
    m->fade = log->loop != 0;
    m->seconds = [seconds](int) { return seconds; };
    m->open = [log](int rate, int) { return std::make_unique<VgmTune>(log, rate); };
    return m;
}

}  // namespace cw
