#pragma once
#include "model.h"
#include "saveddevices.h"
#include <QDateTime>
#include <QImage>
#include <functional>

// What the home screen shows of a saved computer besides its name: when this
// device last used it, its system, and how its screen looked then. The picture
// is a third as wide as a common screen, too small to read ordinary text. It
// stays in the private storage of the app.
namespace flux::LastSeen {
struct Entry {
    QDateTime used;
    QString system;
    QImage picture;
};
Entry of(const QByteArray &key,bool picture=true);
qint64 stamp(const QByteArray &key); // Another one with each picture, and 0 without one.
void used(const QByteArray &key,KeyboardHost host);
// `take` runs on another thread, as a full picture takes a phone a while.
// `done` runs on the main thread once the picture is there.
void keep(const QByteArray &key,std::function<QImage()> take,std::function<void()> done={});
void forget(const QByteArray &key);
// Drops what belongs to computers that are no longer saved.
void tidy(const QList<Saved::Device> &devices);
bool wanted(); // Off in Settings, no pictures are kept.
void setWanted(bool on);
QString when(const QDateTime &used); // As a person would say it.
}
