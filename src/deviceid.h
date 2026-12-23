#pragma once
#include <QString>

namespace flux::DeviceId {
// The signature binds a stable host identity to an entire, short-lived
// invitation. The transport still verifies its ephemeral key and needs consent.
struct Invitation {
    QString link;
    QString fingerprint;
    bool matches(const QString &expected) const {
        return !fingerprint.isEmpty() && fingerprint==expected;
    }
};
Invitation verify(const QString &text);
QString signIfEnabled(const QString &link);
bool valid(const QString &fingerprint);
#ifdef _WIN32
QString local(bool create=false);
bool enabled();
bool enable(bool on);
bool forget();
#endif
}
