#pragma once
#include <QByteArray>
#include <QMetaType>
#include <optional>

// A phone as the host. It has a finger instead of a pointer, and buttons that
// no keyboard has, so its viewers get a menu for them. Both sides state
// PhoneHost first, and earlier versions never hear of it: for them a phone is
// a host whose right mouse button means Back. The phone itself is in
// mobile/hosting.h.
namespace flux {
enum class PhoneAct : quint8 { Back=1, Home, Recents, Notifications, VolumeUp, VolumeDown, Lock };
constexpr int phoneActs=7;
constexpr int phoneBit(PhoneAct act) {return 1<<(int(act)-1);}
// What a viewer learns about the phone.
struct PhoneState {
    int acts=0;         // The buttons that work now, as phoneBit().
    bool locked=false;  // Nobody can control it before its owner turns that on in the system's settings.
    bool operator==(const PhoneState &) const=default;
};
namespace HostWire {
QByteArray phoneState(const PhoneState &state);
std::optional<PhoneState> readPhoneState(const QByteArray &b);
QByteArray phoneAct(PhoneAct act);
std::optional<PhoneAct> readPhoneAct(const QByteArray &b);
}
}
Q_DECLARE_METATYPE(flux::PhoneState)
Q_DECLARE_METATYPE(flux::PhoneAct)
