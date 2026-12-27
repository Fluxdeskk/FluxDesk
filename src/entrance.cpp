#include "entrance.h"
#include "language.h"
#include "log.h"
#include "managed.h"
#include "places.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <algorithm>

namespace flux::Entrance {
namespace {
constexpr char where[]="reconnect/entrance";
struct Permission {const char *name;bool Settings::*value;};
constexpr Permission permissions[]={{"control",&Settings::control},{"clipboard",&Settings::clipboard},{"files",&Settings::files},
    {"gamepads",&Settings::gamepads},{"privacy",&Settings::privacy},{"displayChanges",&Settings::displayChanges},{"powerControls",&Settings::powerControls},
    {"terminal",&Settings::terminal},{"recording",&Settings::recording},{"lockAfter",&Settings::lockAfter}};
}
Saved::Device Settings::device() const {
    Saved::Device d;
    d.local=true;d.byItself=true;d.everyDisplay=true;
    d.control=control;
    // Without the mouse and keyboard someone may look, and nothing else.
    d.clipboard=control && clipboard;d.files=control && files;d.gamepads=control && gamepads;d.privacy=control && privacy;
    d.displayChanges=control && displayChanges;d.powerControls=control && powerControls;
    d.terminal=control && terminal;d.recording=recording;d.lockAfter=lockAfter;
    return d;
}
QByteArray Settings::pack() const {
    QJsonObject o{{"format",1}};
    if (password.valid()) o.insert("password",QString::fromLatin1(password.pack().toBase64()));
    if (password.valid() && !second.isEmpty()) o.insert("second",QString::fromLatin1(second.toBase64()));
    if (!accounts.isEmpty()) o.insert("accounts",QJsonArray::fromStringList(accounts));
    if (!salt.isEmpty()) o.insert("salt",QString::fromLatin1(salt.toBase64()));
    for (const auto &p:permissions) o.insert(QLatin1String(p.name),this->*p.value);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
Settings Settings::unpack(const QByteArray &data) {
    const auto o=data.size()>16384?QJsonObject():QJsonDocument::fromJson(data).object();
    if (o.value("format").toInt()!=1) return {};
    Settings result;
    result.password=Pake::Record::unpack(QByteArray::fromBase64(o.value("password").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors));
    if (const auto key=o.value("second");!key.isUndefined()) {
        result.second=QByteArray::fromBase64(key.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
        // A key that is damaged must not turn the code off, so then nobody comes in with the password.
        if (result.second.size()<16 || result.second.size()>64) result.password={};
    }
    for (const auto &item:o.value("accounts").toArray())
        if (const auto name=item.toString();account(name) && !result.accounts.contains(name) && result.accounts.size()<mostAccounts) result.accounts.append(name);
    result.salt=QByteArray::fromBase64(o.value("salt").toString().toLatin1()).left(32);
    // What is missing was not allowed.
    for (const auto &p:permissions) result.*p.value=o.value(QLatin1String(p.name)).toBool();
    return result;
}
namespace {
Settings stored() {
    const auto data=Saved::kept(where);
    return data.isEmpty()?Settings():Settings::unpack(data);
}
}
Settings settings() {return Managed::personalAccess()?stored():Settings();}
bool save(const Settings &wanted) {
    const auto before=stored();
    auto now=wanted;
    now.salt=before.salt;
    if (now.salt.size()!=16 || now.pack()!=before.pack()) {
        now.salt=QByteArray(16,Qt::Uninitialized);
        QRandomGenerator::system()->generate(reinterpret_cast<quint32 *>(now.salt.data()),reinterpret_cast<quint32 *>(now.salt.data()+16));
    }
    if (!Saved::keep(where,now.open()?now.pack():QByteArray())) return false;
    const bool holds=before.password.pack()==now.password.pack() &&
        std::all_of(before.accounts.begin(),before.accounts.end(),[&](const QString &name){return now.accounts.contains(name);});
#ifdef FLUX_LOGIN_AGENT
    // The login window looks at what this person allows, and lets nobody in with an old password.
    const auto tell=qScopeGuard([]{LoginWindow::publish(Saved::devices(true));});
#endif
    if (holds) return Saved::permitByItself(now.device(),before.device());
    // Others may have the old password, which can be why it changed.
    const int gone=Saved::removeByItself();
    if (gone>0) qCInfo(lcAccess)<<gone<<"device(s) that came in by themselves have to do so again.";
    return gone>=0;
}
bool account(const QString &name) {
    // Tagged computers belong to nobody, and Tailscale calls all of them the same.
    static const QRegularExpression pattern("\\A[^\\s@,;<>\"]{1,64}@[a-z0-9.-]{1,190}\\z");
    return name==name.toLower() && pattern.match(name).hasMatch();
}
QString weakness(const QString &password) {
    const auto text=password.normalized(QString::NormalizationForm_C);
    if (text.size()<shortest) return tr("Use at least %1 characters.").arg(shortest);
    if (text.size()>128) return tr("Use at most %1 characters.").arg(128);
    if (text.trimmed()!=text) return tr("Leave out the spaces at the beginning and the end.");
    QSet<QChar> kinds;
    int row=1,longest=1;
    for (int i=0;i<text.size();++i) {
        kinds.insert(text[i].toLower());
        const int step=i?text[i].toLower().unicode()-text[i-1].toLower().unicode():0;
        row=i && step>=-1 && step<=1?row+1:1;
        longest=qMax(longest,row);
    }
    // Lists of the most used passwords begin like this.
    static const QRegularExpression common("pass.?w|qwert|asdf|letme|welcome|admin|iloveyou|abc123|football|dragon|monkey|fluxdesk",
                                           QRegularExpression::CaseInsensitiveOption);
    const bool usual=text.size()<14 && common.match(text).hasMatch();
    if (kinds.size()<5 || longest*2>text.size() || usual) return tr("This is easy to guess. Use a few words that don’t belong together.");
    return {};
}
QString suggestion() {
    // Without letters and digits that look alike. Twelve of 31 are as many
    // possibilities as a number with 59 bits has.
    static const QString letters="abcdefghjkmnpqrstuvwxyz23456789";
    QString result;
    for (int i=0;i<12;++i) {
        if (i && i%4==0) result+='-';
        result+=letters[int(QRandomGenerator::system()->bounded(quint32(letters.size())))];
    }
    return weakness(result).isEmpty()?result:suggestion();
}

QString Tries::place(const QHostAddress &from) {
    bool old=false;
    const auto four=from.toIPv4Address(&old);
    if (old) return QHostAddress(four).toString();
    // One computer can have every address of such a network.
    auto six=from;six.setScopeId({});
    auto bytes=six.toIPv6Address();
    for (int i=8;i<16;++i) bytes[i]=0;
    return QHostAddress(bytes).toString();
}
int Tries::wait(const QHostAddress &from,qint64 now) const {
    qint64 until=0;
    if (const auto it=places.constFind(place(from));it!=places.constEnd() && it->wrong>=free) {
        // A minute, then five, a quarter of an hour, and an hour each time.
        static constexpr int pauses[]={60,300,900,3600};
        until=it->last+pauses[qBound(0,it->wrong-free,3)];
    }
    if (const auto &group=all[Places::tailscale(from)];group.size()>=hourly) until=qMax(until,group.first()+3600);
    return int(qBound(qint64(0),until-now,qint64(3600)));
}
void Tries::begin(const QHostAddress &from,qint64 now) {
    auto &group=all[Places::tailscale(from)];
    group.append(now);
    // Older ones no longer count. The list holds what the limit needs.
    while (!group.isEmpty() && (group.first()<=now-3600 || group.size()>hourly)) group.removeFirst();
    if (places.size()>4096) places.removeIf([now](const QHash<QString,Record>::iterator &it){return it->last<=now-3600;});
    auto &one=places[place(from)];
    // Tomorrow is another day.
    if (one.last<=now-86400) one.wrong=0;
    ++one.wrong;one.last=now;
}
void Tries::right(const QHostAddress &from) {
    if (auto &group=all[Places::tailscale(from)];places.remove(place(from)) && !group.isEmpty()) group.removeLast();
}
}
