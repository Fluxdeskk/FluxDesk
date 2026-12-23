#pragma once
#include <QCoreApplication>
#include <QList>
#include <QString>

// The language of the interface. Text stands in the code in English, inside
// tr(). The other languages are in src/languages, one line for each line of
// en.txt, and packaging/languages.py keeps them in step. The app holds them
// compressed and reads only the one in use. English reads none.
namespace flux {
// tr() outside of QObject classes. Every context has the same words.
inline QString tr(const char *text) {return QCoreApplication::translate("",text);}
// Fixed text that arrives in English at run time, for example from the other computer.
inline QString translated(const QString &text) {return text.isEmpty()?text:QCoreApplication::translate("",text.toUtf8().constData());}

namespace Language {
struct Choice {QString code,name;};
// Every language the app has, English first, each by its own name.
const QList<Choice> &all();
// What the person chose, empty to follow the system.
QString chosen();
void choose(const QString &code);
// The language in use since the app started.
QString current();
// Its letters join or stack, as in Arabic or Hindi, so nothing may space them out.
bool joined();
// The best match for a list of languages such as {"pt-PT","en-GB"}.
QString match(const QStringList &wanted);
// main() makes the windows again when the app exits with this.
constexpr int changed=0x4c61;
// Call after QApplication and the names of the app, before any window.
void start();
// Changes the language in use. Windows that are already open keep their text.
bool use(const QString &code);
}
}
