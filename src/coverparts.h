#pragma once
// The pieces that covers on Linux are made of, see linuxcover.h. Which of them
// a computer uses depends on its desktop.
#include "linuxcover.h"
#include "model.h"
#include <QImage>
#include <QStringList>

namespace flux {
bool waylandDesktop(); // linux.cpp
// x11cover.cpp
bool x11HoldPossible(QString *why);
bool x11ShadePossible(QString *why);
std::unique_ptr<Hold> x11Hold();
std::unique_ptr<Shade> x11Shade();
std::unique_ptr<Sign> x11Sign(const QString &who);
bool x11PutBack(const QJsonObject &before);
#ifndef FLUX_X11_ONLY
// gnomecover.cpp
bool gnomeShadePossible(QString *why);
std::unique_ptr<Shade> gnomeShade();
std::unique_ptr<Sign> noteSign(const QString &who);
bool gnomePutBack(const QJsonObject &before);
// waylandcover.cpp
bool wlrShadePossible();
bool layerSignPossible();
std::unique_ptr<Shade> wlrShade();
std::unique_ptr<Sign> layerSign(const QString &who);
#endif
// coverparts.cpp. What the notice says, for all of the displays or a part of one.
QStringList coverLines(const QString &who,bool everything,int countdown);
QImage coverSign(const QStringList &lines,QSize area,bool everything); // As large as `area`, or a part of it that only depends on `area`.
// A second process that looks after what a crash of this one would leave dark.
std::shared_ptr<Keeper> guardLight(const QJsonObject &before);
int guardCover();   // What that process does.
void repairCover(); // At the start of the app: brings back the light that an earlier run took and never gave back.
}
