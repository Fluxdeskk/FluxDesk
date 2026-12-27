// A saved device brings the other devices of its person to a computer that
// allows it, so that nobody has to go there for each of them. The computer
// says that it does, the viewer names the devices with the keys they use there,
// and each gets the permissions of the one that brought it. See circle.h.
#include "hostcontrol.h"
#include "link.h"
#include "log.h"

namespace flux {
namespace W=HostWire;
namespace {
constexpr int mostBrought=16;
}
void Link::letBring(bool on) {
    if (!hosting) return;
    controls->brings=on;
    tellBring();
}
void Link::tellBring() {
    auto &c=*controls;
    if (!hosting || phase!=Phase::Live || !can(Brings) || c.brings==c.bringsTold) return;
    c.bringsTold=c.brings;
    send(Machine,0,QByteArray(1,char(W::MayBring))+char(c.brings));
}
void Link::bring(const QByteArray &key,const QString &name) {
    auto text=name.toUtf8();
    while (text.size()>64) text=QString::fromUtf8(text).chopped(1).toUtf8();
    if (hosting || phase!=Phase::Live || !can(Brings) || key.size()!=32 || text.isEmpty()) return;
    send(Machine,0,QByteArray(1,char(W::BringDevice))+key+text);
}
void Link::answerBrought(const QByteArray &key,bool in) {
    if (hosting && phase==Phase::Live && can(Brings) && key.size()==32) send(Machine,0,QByteArray(1,char(W::Brought))+key+char(in));
}
bool Link::askedToBring(const QByteArray &b) {
    if (b.size()<34 || b.size()>97) return false;
    const auto text=QString::fromUtf8(b.mid(33));
    if (text.contains(QChar::ReplacementCharacter)) return false;
    // It may have been taken away a moment ago.
    if (!can(Brings) || !controls->brings) return true;
    if (++controls->brought>mostBrought) return true;
    qCInfo(lcAccess).noquote()<<tag()<<"brings another device of the same person:"<<Log::fingerprint(b.mid(1,32));
    emit bringRequested(b.mid(1,32),text);
    return true;
}
bool Link::heardBring(const QByteArray &b) {
    if (!can(Brings)) return false;
    if (b[0]==char(W::MayBring)) {
        if (b.size()!=2 || quint8(b[1])>1) return false;
        emit mayBring(b[1]==1);
        return true;
    }
    if (b.size()!=34 || quint8(b[33])>1) return false;
    emit brought(b.mid(1,32),b[33]==1);
    return true;
}
}
