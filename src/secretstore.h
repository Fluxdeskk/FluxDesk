#pragma once
#include <QByteArray>
#include <QString>

// Small per-user secrets in the operating system's credential store: a generic
// password item in the login keychain on macOS and a DPAPI-sealed value in the
// user's settings on Windows. Linux and other systems keep an owner-only file
// (mode 0600) under the app data folder. That file stops other accounts, not
// programs that run as the same user.
namespace flux::Secrets {
enum class State {Found,Missing,Failed};
struct Item {
    State state=State::Missing;
    QByteArray value;
};
// The service separates applications and tests. It defaults to the application name.
void setService(const QString &name);
// Tests on macOS and Linux keep their secrets in this folder instead.
void setFolder(const QString &path);
// Where secrets are kept, for messages.
QString location();
Item load(const QString &account);
bool save(const QString &account,const QByteArray &value);
// True when the secret is gone, including when there was none.
bool remove(const QString &account);
// macOS lets only the very build that wrote an item read it, unless the app has
// a Developer ID. So before an update the old version writes its secrets to a
// private file, and the next one, or the old one if it comes back, stores them
// as its own before anything reads one. The caller deletes the file. Other
// systems have no such tie, and there this does nothing.
void carry(const QString &file);
void takeCarried(const QString &file);
}
