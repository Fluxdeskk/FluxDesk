#pragma once
// A computer that sleeps cannot be reached. While others may connect to it
// anytime, this one does not fall asleep by itself, as long as it is plugged
// in. The screen may still turn off, and a person can still put it to sleep.
namespace flux::Awake {
bool wanted(); // On until someone turns it off under Settings, Access.
void setWanted(bool on);
// Starts or ends it. Follows the power supply while it is on.
void keep(bool on);
bool active();
bool pluggedIn();
// While one of these is there, the computer stays awake on battery as well.
// For a recording, which nobody has to look after. Only for the main thread.
class Vigil {
public:
    Vigil();
    ~Vigil();
    Vigil(const Vigil &)=delete;
    Vigil &operator=(const Vigil &)=delete;
};
}
