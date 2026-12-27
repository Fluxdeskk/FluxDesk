#pragma once
// On which screen of a Windows PC the service keeps its FluxDesk process. That
// is whatever people see at the computer itself, unless a device that may do
// so chose the session of someone else who is signed in. There are no Windows
// types here, so every platform tests it. See service.cpp.
#include <cstdint>
#include <string>
#include <utility>

namespace fluxservice {
class Place {
public:
    static constexpr uint32_t nowhere=0xffffffff; // Windows is changing what the screen shows.
    // Milliseconds without a visit until it goes back to the computer's own screen.
    static constexpr uint64_t patience=120000;
    // `device` may see that session and wants to. The caller made sure of both.
    // The session of the services has no screen.
    bool choose(uint32_t session,std::wstring device,uint64_t now) {
        if (!session || session==nowhere || device.empty()) return false;
        other=session;who=std::move(device);left=now;
        return true;
    }
    void back() {other=nowhere;who.clear();}
    // Whether someone is connected through the process. A new process says no.
    void visited(bool now,uint64_t at) {
        if (visiting && !now) left=at;
        visiting=now;
    }
    uint32_t chosen() const {return other;}
    const std::wstring &device() const {return who;}
    // The session to serve now. `active`: the chosen one is on someone's screen
    // still. `allowed`: whoever chose it may still see it. It never comes back
    // to a session that it left for one of these reasons.
    uint32_t settle(uint32_t screen,bool active,bool allowed,uint64_t now) {
        if (other==nowhere) return screen;
        const bool over=!visiting && now-left>=patience;
        if (other!=screen && active && allowed && !over) return other;
        back();
        return screen;
    }
private:
    uint32_t other=nowhere;
    std::wstring who;
    uint64_t left=0; // When the last visit ended, or when it was chosen.
    bool visiting=false;
};
}
