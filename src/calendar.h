#pragma once
#include <QJsonArray>
#include <QUrl>

namespace flux::Calendar {
QByteArray exportBookings(const QUrl &origin,int ticket,const QJsonArray &times);
// Only edited copies of the current ticket's UTC, half-hour events are accepted.
QJsonArray readEdits(const QByteArray &file,const QUrl &origin,int ticket,const QJsonArray &times);
}
