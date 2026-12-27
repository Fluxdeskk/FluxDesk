#pragma once
#include <QList>
#include <QString>
#include <QStringList>

// Colors for code, a line at a time. Every language is a row in a table with
// its words and signs, see syntaxes.cpp. That is enough to read code well, and
// fast enough for files with many thousand lines. No Qt GUI in here.
namespace flux::Syntax {
enum class Look : quint8 { Plain, Keyword, Type, Constant, Number, String, Escape, Comment, Function, Variable, Tag, Attribute, Meta, Heading, Link, Added, Removed };
constexpr int looks=17;
struct Part {int at=0,length=0;Look look=Look::Plain;};
struct Language {
    QString id,name;      // The id is what travels. Plain text has an empty one.
    QStringList endings;  // Of file names, without the dot. The first one is for new files.
    QStringList names;    // Whole file names, in lower case.
    QString line;         // What begins a comment to the end of the line.
    QString open,close;   // Around a comment of several lines.
    bool colon=false;     // A line that ends with a colon indents the next one.
};
// By name, plain text first.
const QList<Language> &all();
// Plain text for an id that nobody knows, for example from a later version.
const Language &find(const QString &id);
// What the name of a document or its text looks like. Empty if unsure.
QString guess(const QString &title,const QString &text);
// Adds the parts of a line that have a color, from left to right. `state` is
// what the line before left open, 0 for the first one. Returns the next state.
int color(const Language &language,QStringView line,int state,QList<Part> &parts);
}
