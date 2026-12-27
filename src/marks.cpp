#include "marks.h"
#include "saveddevices.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>

namespace flux {
namespace {
// The names were there first, and older versions read them.
QString nameKey(const QByteArray &id) {return "computerNames/"+QString::fromLatin1(id);}
QString restKey(const QByteArray &id) {return "computerMarks/"+QString::fromLatin1(id);}
bool known(const QByteArray &id) {
    return id.size()==24 && std::all_of(id.begin(),id.end(),[](char c){return (c>='0' && c<='9') || (c>='a' && c<='f');});
}
QJsonObject rest(const Mark &m) {
    QJsonArray when;
    for (const auto at:m.when) when.append(double(at));
    QJsonObject o{{"when",when}};
    if (!m.group.isEmpty()) o["group"]=m.group;
    if (!m.tags.isEmpty()) o["tags"]=QJsonArray::fromStringList(m.tags);
    if (m.favorite) o["favorite"]=true;
    return o;
}
Mark read(const QByteArray &id) {
    const QSettings prefs;
    Mark m;
    if (!known(id)) return m;
    const auto name=prefs.value(nameKey(id)).toString();
    if (!name.trimmed().isEmpty()) m.name=Saved::cleaned(name);
    const auto o=QJsonDocument::fromJson(prefs.value(restKey(id)).toString().toUtf8()).object();
    m.group=Mark::clean(o["group"].toString());
    QStringList tags;
    for (const auto &t:o["tags"].toArray()) tags.append(t.toString());
    m.tags=Mark::tidy(tags);
    m.favorite=o["favorite"].toBool();
    for (int p=0;p<Mark::Parts;++p) if (const auto at=o["when"][p].toDouble();at>0 && at<9e15) m.when[p]=qint64(at);
    return m;
}
void write(const QByteArray &id,const Mark &m) {
    QSettings prefs;
    if (m.name.isEmpty()) prefs.remove(nameKey(id));
    else prefs.setValue(nameKey(id),m.name);
    // An empty one stays, as it says that something was taken away, and when.
    prefs.setValue(restKey(id),QString::fromUtf8(QJsonDocument(rest(m)).toJson(QJsonDocument::Compact)));
}
Mark cleaned(Mark m) {
    m.name=m.name.trimmed().isEmpty()?QString():Saved::cleaned(m.name);
    m.group=Mark::clean(m.group);m.tags=Mark::tidy(m.tags);
    return m;
}
QString text(const Mark &m,int part) {return part==Mark::Name?m.name:part==Mark::Group?m.group:part==Mark::Tags?m.tags.join(','):QString(m.favorite?"1":"");}
void put(Mark &m,int part,const Mark &from) {
    if (part==Mark::Name) m.name=from.name;
    else if (part==Mark::Group) m.group=from.group;
    else if (part==Mark::Tags) m.tags=from.tags;
    else m.favorite=from.favorite;
    m.when[part]=from.when[part];
}
}
QByteArray Mark::id(const QByteArray &key) {return key.left(12).toHex();}
Mark Mark::of(const QByteArray &key) {return key.size()==32?read(id(key)):Mark();}
bool Mark::set(const QByteArray &key,Mark next) {
    if (key.size()!=32) return false;
    const auto before=of(key);
    next=cleaned(next);
    if (next.says(before)) return false;
    // Later than before, even when the clock went back in between.
    for (int p=0;p<Parts;++p) next.when[p]=text(next,p)==text(before,p)?before.when[p]:qMax(QDateTime::currentMSecsSinceEpoch(),before.when[p]+1);
    write(id(key),next);
    return true;
}
bool Mark::take(const QByteArray &id,const Mark &told) {
    if (!known(id)) return false;
    const auto before=read(id),other=cleaned(told);
    auto next=before;
    // Of two from the same moment each device has to choose the same one.
    for (int p=0;p<Parts;++p)
        if (other.when[p]>before.when[p] || (other.when[p]==before.when[p] && text(other,p)>text(before,p))) put(next,p,other);
    if (next.when==before.when && next.says(before)) return false;
    write(id,next);
    return !next.says(before);
}
bool Mark::settle(qint64 now) {
    bool news=false;
    const auto marks=all();
    for (auto it=marks.begin();it!=marks.end();++it) if (it->at()>now) {
        auto m=*it;
        for (auto &at:m.when) at=qMin(at,now);
        write(it.key(),m);news=true;
    }
    return news;
}
void Mark::forget(const QByteArray &key) {
    QSettings prefs;
    prefs.remove(nameKey(id(key)));prefs.remove(restKey(id(key)));
}
QHash<QByteArray,Mark> Mark::all() {
    QSettings prefs;
    QHash<QByteArray,Mark> marks;
    for (const char *group:{"computerNames","computerMarks"}) {
        prefs.beginGroup(group);
        const auto keys=prefs.childKeys();
        prefs.endGroup();
        for (const auto &k:keys) if (const auto id=k.toLatin1();known(id) && !marks.contains(id)) marks.insert(id,read(id));
    }
    return marks;
}
QString Mark::clean(const QString &text) {
    QString line;
    for (const char32_t c:text.left(4*longest).toUcs4()) if (QChar::isPrint(c) && c!=U',') line+=QString::fromUcs4(&c,1);
    line=line.simplified();
    // Never half of a letter at the end.
    while (line.toUcs4().size()>longest) line.chop(line.back().isLowSurrogate()?2:1);
    return line.trimmed();
}
QStringList Mark::tidy(const QStringList &tags) {
    QStringList tidy;
    for (const auto &t:tags) {
        const auto tag=clean(t);
        if (tag.isEmpty() || tidy.contains(tag,Qt::CaseInsensitive)) continue;
        tidy.append(tag);
        if (tidy.size()==mostTags) break;
    }
    return tidy;
}
// With the commas of other scripts, too.
QStringList Mark::tagsIn(const QString &typed) {
    static const QRegularExpression between(QString::fromUtf8("[,;\u060c\u061b\uff0c\u3001\uff1b]"));
    return tidy(typed.split(between,Qt::SkipEmptyParts));
}
}
