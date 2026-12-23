#pragma once
// Removes what the loudspeaker plays from the microphone, so that the other
// computer does not hear itself. 48 kHz mono 16-bit samples.
#include <cstdint>
#include <memory>
#include <span>

namespace flux {
// Not thread-safe. Call farEnd() and nearEnd() from one thread, or hold one
// lock around both. The two streams are paired by sample count: feed both
// without gaps, with silence while nothing plays, and pass far-end samples
// no later than the microphone samples captured while they played. The delay
// between the two, from buffers and the room, is found automatically up to
// about half a second. Neither call allocates memory, and each 10.7 ms block
// of microphone samples costs the same fixed amount of work.
class EchoCanceller {
public:
    static constexpr int rate=48000;
    // A cleaned microphone sample comes back this many samples later.
    static constexpr int latency=1024;
    // How long the room keeps echoing after the direct sound, 20 to 500 ms.
    explicit EchoCanceller(int tailMs=250);
    ~EchoCanceller();
    EchoCanceller(const EchoCanceller &)=delete;
    EchoCanceller &operator=(const EchoCanceller &)=delete;
    // What the loudspeaker plays, any number of samples at a time.
    void farEnd(std::span<const std::int16_t> pcm);
    // The microphone, replaced in place by its cleaned version from `latency`
    // samples earlier. Any number of samples at a time.
    void nearEnd(std::span<std::int16_t> pcm);
    // How long after farEnd() the loudspeaker plays a sample, 0 to 500 ms, if
    // the audio device reports it. The canceller still looks for the echo itself.
    void setDelay(int ms);
    // Also remove what the filter leaves of the echo, and fill the gaps with
    // noise like the room's. On by default.
    void setSuppression(bool on);
    void reset();
    // How much the echo was reduced recently, in dB. For diagnostics.
    double erleDb() const;
    // Where the echo starts after the far-end signal, in milliseconds, as
    // found so far, or the delay set with setDelay() before that.
    int delayMs() const;
private:
    struct State;
    std::unique_ptr<State> s;
};
}
