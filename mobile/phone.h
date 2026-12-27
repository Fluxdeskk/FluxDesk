#pragma once
#include <QColor>
#include <QImage>
#include <QString>
#include <QUrl>

class QMimeData;
namespace flux {
// What the viewer needs from the phone itself. mobile/androidphone.cpp has it
// for Android, mobile/plainphone.cpp for iOS and the test build on a Mac.
namespace Phone {
// Once, before the first window.
void start();
// A session is on the screen: keep the network awake, and the screen on unless
// the person chose otherwise.
void session(bool on);
// Something here waits for another device, such as a code on the screen or a
// computer that wakes up. The screen stays on, and calls to everyone on the
// network arrive, which phones otherwise leave out to save power.
void waiting(bool on);
// What its owner calls this device. Hosts list it under this name.
QString name();
void toBackground();
// Other apps and whoever sees this screen from elsewhere get nothing of this
// app's window, such as while it shows a code.
void conceal(bool on);
// Text for another app that the person chooses, such as a messenger.
void send(const QString &text);
// The bars of the system above and below the app, in the color of its pages.
void bars(bool dark,const QColor &color);
// A short touch of the vibration motor.
void buzz();
// A file or document that the person chose. `fetch` copies it into a file of
// ours, off the main thread, and returns whether that worked.
QString documentName(const QUrl &document);
bool fetch(const QUrl &document,const QString &path,qint64 limit);
// Moves a received file to where other apps find it. `folder` is below
// Downloads. Returns that place for the person, or nothing if it failed.
QString keep(const QString &path,const QString &folder,const QString &name);
void setDownloads(const QString &folder); // Tests only, so that they never write into a real one.
// An image in the clipboard that Qt only knows as an address.
QImage copiedImage(const QMimeData *data);
bool copyImage(const QImage &image);
// An app marked what is in the clipboard as secret.
bool copiedSecret();
}
}
