#include "elevation.h"
#include "language.h"
#include <QCoreApplication>
#include <QStringDecoder>
#include <QtEndian>
#include <openssl/crypto.h>
#include <algorithm>
#include <map>
#include <mutex>

namespace flux {
void wipe(QString &text) {
    if (!text.isEmpty()) OPENSSL_cleanse(text.data(),size_t(text.size())*sizeof(QChar));
    text.clear();
}
void wipe(QByteArray &text) {
    if (!text.isEmpty()) OPENSSL_cleanse(text.data(),size_t(text.size()));
    text.clear();
}
AdminAccount::~AdminAccount() {wipe(password);}
bool AdminAccount::split(const QString &name,QString &user,QString &domain) {
    if (name.isEmpty() || name.size()>longest || name!=name.trimmed() ||
        !std::all_of(name.begin(),name.end(),[](QChar c){return c.isPrint() || c.isSurrogate();})) return false;
    // None of these is part of a name in Windows, and some would mean something else there.
    if (std::any_of(name.begin(),name.end(),[](QChar c){return QStringView(u"\"/[]:;|=,*?<>").contains(c);})) return false;
    const auto at=name.indexOf('\\');
    if (at<0) {
        const auto sign=name.lastIndexOf('@');
        if (sign==0 || sign==name.size()-1) return false;
        user=name;domain=sign<0?QString("."):QString();
        return true;
    }
    if (!at || at==name.size()-1 || name.indexOf('\\',at+1)>=0) return false;
    domain=name.left(at);user=name.mid(at+1);
    return true;
}
bool AdminAccount::valid() const {
    QString user,domain;
    return split(name,user,domain) && password.size()<=longest &&
           !std::any_of(password.begin(),password.end(),[](QChar c){return c==QChar(0) || c=='\r' || c=='\n';});
}
Elevation::Event refusal(signin::No why) {
    switch (why) {
    case signin::No::Wrong: return Elevation::Wrong;
    case signin::No::Here: return Elevation::Refused;
    case signin::No::Service: return Elevation::ServiceOff;
    case signin::No::File: case signin::No::Other: break;
    }
    return Elevation::Failed;
}
namespace {
struct Bars {
    std::mutex mutex;
    int held=0;
    quint64 next=0;
    std::map<quint64,std::function<void()>> watches;
};
// Never destroyed, as a bar may still end while this process ends.
Bars &bars() {static auto *one=new Bars;return *one;}
}
ElevationBar::ElevationBar() {
    auto &b=bars();
    std::lock_guard lock(b.mutex);
    ++b.held;
    for (const auto &[id,end]:b.watches) end();
}
ElevationBar::~ElevationBar() {auto &b=bars();std::lock_guard lock(b.mutex);--b.held;}
bool ElevationBar::held() {auto &b=bars();std::lock_guard lock(b.mutex);return b.held>0;}
std::shared_ptr<void> ElevationBar::watch(std::function<void()> end) {
    auto &b=bars();
    std::lock_guard lock(b.mutex);
    const auto id=++b.next;
    b.watches.emplace(id,std::move(end));
    return std::shared_ptr<void>(nullptr,[id](void *){auto &b=bars();std::lock_guard lock(b.mutex);b.watches.erase(id);});
}
}

namespace flux::ElevationWire {
QByteArray ask() {return mark.toByteArray()+char(Ask);}
QByteArray end() {return mark.toByteArray()+char(End);}
QByteArray state(Answer answer) {return mark.toByteArray()+char(State)+char(answer);}
QByteArray askAs(const AdminAccount &account) {
    if (!account.valid()) return {};
    const auto name=account.name.toUtf8();
    auto password=account.password.toUtf8();
    QByteArray b;
    b.reserve(longest); // It never moves, so that no copy of the password stays behind.
    b.append(mark).append(char(AskAs));
    char size[2];
    qToBigEndian(quint16(name.size()),size);
    b.append(size,2).append(name).append(password);
    wipe(password);
    return b;
}
std::optional<Message> read(const QByteArray &b) {
    if (b.size()<5 || !b.startsWith(mark)) return {};
    const auto op=quint8(b[4]);
    if ((op==Ask || op==End) && b.size()==5) return Message{Op(op)};
    if (op==State && b.size()==6 && quint8(b[5])<=Later) return Message{State,Answer(quint8(b[5]))};
    if (op!=AskAs || b.size()<8 || b.size()>longest) return {};
    const int size=qFromBigEndian<quint16>(b.constData()+5);
    if (size<1 || size>b.size()-7) return {};
    QStringDecoder first(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless),second(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless);
    const QString name=first.decode(QByteArrayView(b).sliced(7,size));
    auto account=std::make_shared<const AdminAccount>(name,second.decode(QByteArrayView(b).sliced(7+size)));
    if (first.hasError() || second.hasError() || !account->valid()) return {};
    return Message{AskAs,Off,std::move(account)};
}
QString viewerText(Answer answer) {
    switch (answer) {
    case Asking: return tr("Waiting for the person there to allow administrator access…");
    case Starting: return tr("Waiting for the Windows prompt there. Someone there has to approve it as an administrator.");
    case On: return tr("Administrator access is on. Your keyboard and mouse also reach programs that run as administrator there. "
                    "Windows prompts there stay out of reach.");
    case Declined: return tr("The host did not allow administrator access.");
    case Busy: return tr("The host is answering another request. Try again in a moment.");
    case Unavailable: return tr("Administrator access is not available there now.");
    case Cancelled: return tr("The Windows prompt there was cancelled. Administrator access is off.");
    case Failed: return tr("Administrator access could not start there.");
    case Ended: return tr("The host ended administrator access.");
    case Released: return tr("Administrator access has ended.");
    case Lost: return tr("Administrator access ended there.");
    case Checking: return tr("Windows there checks the account. If it asks once more, someone there has to choose Yes.");
    case Wrong: return tr("That name or password is wrong there. Each wrong one makes the next try wait longer.");
    case NoAdministrator: return tr("That account is not an administrator of that computer.");
    case Refused: return tr("Windows there does not let that account sign in now. It may have no password, be locked, or a policy may keep it out.");
    case ServiceOff: return tr("The Windows service for this is off there. An administrator can start it: Secondary Logon.");
    case Later: return tr("Too many wrong names or passwords. Wait a while before the next one.");
    case Off: break;
    }
    return {};
}
}
