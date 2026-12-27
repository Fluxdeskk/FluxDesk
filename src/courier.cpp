#include "courier.h"
#include "log.h"
#include <QDataStream>
#include <QtEndian>

namespace flux {
namespace {
constexpr int largest=1024*1024;
QDataStream &operator<<(QDataStream &out,const Display &d) {
    return out<<d.id<<d.name<<d.bounds<<d.pixels<<d.hardwareId<<d.virtualScreen<<d.removed;
}
QDataStream &operator>>(QDataStream &in,Display &d) {
    return in>>d.id>>d.name>>d.bounds>>d.pixels>>d.hardwareId>>d.virtualScreen>>d.removed;
}
}
Courier::Courier(QLocalSocket *s,QObject *parent):QObject(parent),socket(s) {
    socket->setParent(this);
    connect(socket,&QLocalSocket::readyRead,this,&Courier::read);
    connect(socket,&QLocalSocket::disconnected,this,[this]{if (std::exchange(open,false)) emit closed();});
}
void Courier::send(Message kind,const QByteArray &body) {
    if (!open) return;
    char head[5];
    qToLittleEndian(quint32(body.size()),head);head[4]=char(kind);
    socket->write(head,sizeof(head));socket->write(body);
}
void Courier::close() {
    if (!std::exchange(open,false)) return;
    socket->flush();socket->disconnectFromServer();
}
void Courier::read() {
    buffer+=socket->readAll();
    while (open && buffer.size()>=5) {
        const auto size=qFromLittleEndian<quint32>(buffer.constData());
        if (size>largest) {
            qCWarning(lcAccess).noquote()<<QString("Dropped the connection between the agent and its companion: a message of %1 is over the limit of %2.")
                                           .arg(Log::size(size),Log::size(largest));
            return socket->abort();
        }
        if (buffer.size()<qsizetype(5+size)) return;
        const int kind=quint8(buffer[4]);
        const auto body=buffer.mid(5,size);
        buffer.remove(0,5+size);
        emit received(kind,body);
    }
}
QByteArray VisitInfo::pack() const {
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out<<key<<name<<route<<local<<cfg.control<<cfg.gamepads<<cfg.privacy<<quint8(cfg.options.tools&(Files|Clipboard))<<qint32(cfg.screens.size());
    for (const auto &screen:cfg.screens) out<<screen;
    out<<qint32(place);
    return data;
}
VisitInfo VisitInfo::unpack(const QByteArray &data) {
    VisitInfo v;
    QDataStream in(data);
    quint8 tools=0;
    qint32 count=0;
    in>>v.key>>v.name>>v.route>>v.local>>v.cfg.control>>v.cfg.gamepads>>v.cfg.privacy>>tools>>count;
    for (int i=0;i<count && i<maxDisplays && in.status()==QDataStream::Ok;++i) {Display d;in>>d;v.cfg.screens.append(d);}
    qint32 place=0;
    in>>place;v.place=qBound(0,int(place),7);
    v.cfg.options.tools=tools&(Files|Clipboard);
    return v;
}
QByteArray packScreen(int id,const Display &screen) {
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out<<qint32(id)<<screen;
    return data;
}
Display unpackScreen(const QByteArray &data,int &id) {
    QDataStream in(data);
    qint32 number=-1;
    Display d;
    in>>number>>d;
    id=in.status()==QDataStream::Ok?number:-1;
    return d;
}
}
