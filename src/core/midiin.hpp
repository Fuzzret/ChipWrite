// Live input from a MIDI keyboard (Windows only so far).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cw {

class MidiInput {
public:
    // Called on a system thread with a channel message.
    using Handler = std::function<void(uint8_t status, uint8_t d1, uint8_t d2)>;

    static std::vector<std::string> devices();  // UTF-8 names
    MidiInput();
    ~MidiInput();
    bool open(const std::string& name, Handler handler);
    void close();
    const std::string& name() const;  // empty when closed

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace cw
