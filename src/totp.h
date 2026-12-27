#pragma once
#include <QByteArray>
#include <QString>
#include <optional>

// Codes that change every 30 seconds, as authenticator apps make them
// (RFC 6238 with SHA-1 and six digits, which all of those apps know). This
// computer and the app share a key, and both know the time.
namespace flux::Totp {
constexpr int size=20;           // Bytes of a key.
constexpr int seconds=30;
QByteArray create();
QString text(const QByteArray &key);                       // In base 32 and groups, for people.
QByteArray parse(const QString &text);                     // Empty if it is no key.
QString address(const QByteArray &key,const QString &computer); // What a QR code tells the app.
QString code(const QByteArray &key,qint64 step);
// The step a code belongs to, if it is the present one or a neighbor, as
// clocks differ, and later than `last`. So each code works once.
std::optional<qint64> check(const QByteArray &key,const QString &code,qint64 now,qint64 last);
}
