#pragma once
// What a Linux computer plays, for whoever listens from afar: from PulseAudio,
// or from PipeWire in its place, on X11 as on Wayland and in a sandbox.
#include "model.h"
#include <memory>

namespace flux {
class SystemSound {
public:
    static bool possible(); // This system has the library. A server may still be missing.
    // Name for our own streams that nobody needs to hear again, such as the
    // voice of the one who listens. Everything else is recorded one by one while they play.
    static const char *voice();
    explicit SystemSound(Sound send); // 48 kHz, 16 bits, two channels, from a thread of its own.
    ~SystemSound();
    bool start();
private:
    struct State;
    std::unique_ptr<State> s;
};
}
