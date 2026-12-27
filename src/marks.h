#pragma once
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <array>

// What someone noted about a computer in their list: another name, a group,
// tags, and whether it is a favorite. Kept by its key and apart from the access
// to it, so that one can change without the other. Each of the four has a time,
// so that the devices of one person can agree on the latest. See circle.h.
namespace flux {
struct Mark {
    QString name; // Empty for the one that computer gave itself.
    QString group;
    QStringList tags;
    bool favorite=false;
    enum Part {Name,Group,Tags,Favorite,Parts};
    // The last change of each, in milliseconds since 1970. 0 for never.
    std::array<qint64,Parts> when{};
    qint64 at() const {return *std::max_element(when.begin(),when.end());}
    static constexpr int mostTags=12,longest=32;
    bool empty() const {return name.isEmpty() && group.isEmpty() && tags.isEmpty() && !favorite;}
    bool says(const Mark &other) const {return name==other.name && group==other.group && tags==other.tags && favorite==other.favorite;}
    static QByteArray id(const QByteArray &key); // How a computer is called in the lists of marks.
    static Mark of(const QByteArray &key);
    // From here, so it counts from now on. False if it says the same as before.
    static bool set(const QByteArray &key,Mark next);
    // From another device of this person. Only what is later than what is known here.
    static bool take(const QByteArray &id,const Mark &other);
    // The clock here is right, but was ahead when some were noted. Those count from now on.
    static bool settle(qint64 now);
    static void forget(const QByteArray &key); // Here only, the other devices keep theirs.
    static QHash<QByteArray,Mark> all();
    // One short line that can be shown, without commas as those separate tags.
    static QString clean(const QString &text);
    static QStringList tagsIn(const QString &typed); // "linux, Build machine"
    static QStringList tidy(const QStringList &tags); // Clean, once each and not too many.
};
}
