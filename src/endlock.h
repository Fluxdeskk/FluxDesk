#pragma once
#include <functional>

// Locks this computer once the last visitor has left, if one of them was to
// leave it locked. A visitor whose connection broke has a moment to come back.
namespace flux::EndLock {
constexpr int patience=20000; // Milliseconds.
void began(const void *visit);
void ended(const void *visit,bool locks,bool lost);
// Whether it waits for someone to come back before it locks.
bool waiting();
// Locks it now, as the menu of the system does. At a sign-in screen and on a
// phone there is nothing to do. Tests put something else here.
extern std::function<void()> lock;
void lockScreen();
}
