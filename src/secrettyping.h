#pragma once
#include <QList>
#include <QString>
class QBoxLayout;
class QDialog;
class QLabel;

namespace flux {
class Team;
class ViewingSession;
// Types a checked-out credential into a remote session as Unicode text input, the way a
// keyboard with the local layout does, and never through the clipboard.
namespace SecretTyping {
constexpr int maxLength=1024;
// The Unicode scalars of a single line that a session can type, or empty when any character cannot be.
QList<qint32> scalars(const QString &text);
// Sends the text to this session only when it allows control and text input. False sends nothing.
bool type(ViewingSession *session,const QString &text);
// Sessions of this application that accept typed text now.
QList<ViewingSession *> sessions();
// Adds "Type into session…" beside a revealed secret. The workspace records each use without
// the value before anything is typed. The secret must outlive the dialog's event loop.
void offer(QDialog *dialog,QBoxLayout *row,Team *team,int checkout,const QString *secret,QLabel *note);
}
}
