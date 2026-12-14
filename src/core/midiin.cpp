#include "midiin.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace cw {

struct MidiInput::State {
    std::string name;
    Handler handler;
#ifdef _WIN32
    HMIDIIN handle = nullptr;

    static void CALLBACK receive(HMIDIIN, UINT message, DWORD_PTR self, DWORD_PTR data, DWORD_PTR) {
        if (message != MIM_DATA) return;
        const auto status = uint8_t(data & 0xFF);
        if (status >= 0x80 && status < 0xF0)
            reinterpret_cast<State*>(self)->handler(status, uint8_t(data >> 8 & 0x7F), uint8_t(data >> 16 & 0x7F));
    }
#endif
};

MidiInput::MidiInput() : state_(std::make_unique<State>()) {}
MidiInput::~MidiInput() { close(); }
const std::string& MidiInput::name() const { return state_->name; }

std::vector<std::string> MidiInput::devices() {
    std::vector<std::string> names;
#ifdef _WIN32
    for (UINT i = 0; i < midiInGetNumDevs(); ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof caps) != MMSYSERR_NOERROR) caps.szPname[0] = 0;
        char text[128] = {};
        WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, text, sizeof text - 1, nullptr, nullptr);
        names.emplace_back(text);
    }
#endif
    return names;
}

bool MidiInput::open(const std::string& name, Handler handler) {
    close();
#ifdef _WIN32
    const auto names = devices();
    for (UINT i = 0; i < names.size(); ++i) {
        if (names[i] != name) continue;
        state_->handler = std::move(handler);
        if (midiInOpen(&state_->handle, i, reinterpret_cast<DWORD_PTR>(&State::receive),
                       reinterpret_cast<DWORD_PTR>(state_.get()), CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
            state_->handle = nullptr;
            return false;
        }
        midiInStart(state_->handle);
        state_->name = name;
        return true;
    }
#else
    (void)name;
    (void)handler;
#endif
    return false;
}

void MidiInput::close() {
#ifdef _WIN32
    if (state_->handle) {
        midiInStop(state_->handle);
        midiInReset(state_->handle);
        midiInClose(state_->handle);
        state_->handle = nullptr;
    }
#endif
    state_->name.clear();
}

}  // namespace cw
