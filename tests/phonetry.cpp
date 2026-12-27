// The other side for a trial with a real phone or an emulator that is shared:
// finds it by its code, connects, and does what the lines on its input say.
// Not a test by itself. See guides/distribution.md, "Try a shared phone".
//   FluxPhoneTry CODE|LINK FOLDER [--at ADDRESS] [--video] [--again] [--who LETTER] [--return]
//     tap X Y | hold X Y MS | drag X Y X Y MS | wheel X Y NOTCHES | right |
//     middle | text WORDS | key QTCODE | act NUMBER | shot NAME | wait MS |
//     copy WORDS | pasted | send FILE | count | smaller HEIGHT | flood X Y S |
//     quit
// X and Y are parts of the picture, 0 to 1. With --video it says that it can
// show H.264 and keeps the stream in FOLDER/stream.h264 for other decoders.
// --again comes back as a device that was allowed for good, and --who makes it
// another device. smaller asks for a picture of that height. flood taps at one
// place and presses arrows and Enter for some seconds, as fast as it goes. With
// --return it goes on with a visit whose connection was lost, says what it may
// do then, taps once in the middle, and leaves.
#include "code.h"
#include "collaboration.h"
#include "link.h"
#include "phonevideo.h"
#include "saveddevices.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkInterface>
#include <QSet>
#include <QSettings>
#include <QSslSocket>
#include <QUrl>
#include <QStandardPaths>
#include <QTest>
#include <QThread>
#include <QtEndian>
#include <arpa/inet.h>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>

using namespace flux;
namespace {
bool wantsVideo=false;
QFile stream;
int pictures=0;
qint64 streamed=0;
template<class F> bool until(int ms,F done) {return QTest::qWaitFor(done,ms);}
void say(const QString &text) {std::cout<<text.toStdString()<<std::endl;}
// An invitation only leads to private addresses, and an emulator answers at
// 127.0.0.1. This passes on what arrives at an address of this computer.
QHostAddress ownAddress() {
    for (const auto &a:QNetworkInterface::allAddresses()) if (a.protocol()==QAbstractSocket::IPv4Protocol && a.isPrivateUse()) return a;
    return {};
}
void passOn(const QHostAddress &from,quint16 port) {
    sockaddr_in near{},far{};
    near.sin_family=far.sin_family=AF_INET;near.sin_port=far.sin_port=htons(port);
    near.sin_addr.s_addr=htonl(from.toIPv4Address());far.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    const int in=::socket(AF_INET,SOCK_DGRAM,0),out=::socket(AF_INET,SOCK_DGRAM,0);
    const int room=4<<20;for (int s:{in,out}) {::setsockopt(s,SOL_SOCKET,SO_RCVBUF,&room,sizeof room);::setsockopt(s,SOL_SOCKET,SO_SNDBUF,&room,sizeof room);}
    if (::bind(in,reinterpret_cast<sockaddr *>(&near),sizeof near)) return;
    std::thread([in,out,far]{
        sockaddr_in who{};socklen_t size=sizeof who;
        char data[65536];
        for (pollfd both[]{{in,POLLIN,0},{out,POLLIN,0}};::poll(both,2,-1)>=0;) {
            if (both[0].revents) {size=sizeof who;if (const auto n=::recvfrom(in,data,sizeof data,0,reinterpret_cast<sockaddr *>(&who),&size);n>0) ::sendto(out,data,size_t(n),0,reinterpret_cast<const sockaddr *>(&far),sizeof far);}
            if (both[1].revents) if (const auto n=::recv(out,data,sizeof data,0);n>0) ::sendto(in,data,size_t(n),0,reinterpret_cast<const sockaddr *>(&who),size);
        }
    }).detach();
}
}
// In place of mobile/novideo.cpp: says yes and keeps what comes.
namespace flux {
struct PhoneVideo::Impl {QSize size;};
bool PhoneVideo::available() {return wantsVideo;}
PhoneVideo::PhoneVideo(QSize size) : p(new Impl{size}) {}
PhoneVideo::~PhoneVideo()=default;
std::shared_ptr<PhoneFrame> PhoneVideo::decode(QByteArrayView data) {
    stream.write(data.data(),data.size());stream.flush();++pictures;streamed+=data.size();
    auto f=std::make_shared<PhoneFrame>();
    const int w=p->size.width(),h=p->size.height();
    f->width=w;f->height=h;f->lineY=w;f->lineC=w;f->atU=qsizetype(w)*h;f->atV=f->atU+1;f->paired=true;f->data=QByteArray(f->atU+qsizetype(w)*((h+1)/2),'\x80');
    return f;
}
bool PhoneVideo::behind() const {return false;}
std::shared_ptr<PhoneFrame> PhoneVideo::late(int) {return {};}
QString PhoneVideo::name() const {return "a file";}
struct PhoneEncoder::Impl {};
bool PhoneEncoder::available() {return false;}
PhoneEncoder::PhoneEncoder(QSize,int) {}
PhoneEncoder::~PhoneEncoder()=default;
QByteArray PhoneEncoder::encode(const QImage &,int) {return {};}
QString PhoneEncoder::name() const {return {};}
bool PhoneEncoder::unfinished() {return false;}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("PhoneTry");
    QSslSocket::setActiveBackend("openssl");
    auto args=app.arguments();
    if (args.size()<3) {say("FluxPhoneTry CODE|LINK FOLDER [--at ADDRESS] [--video] [--again] [--who LETTER] [--return]");return 2;}
    const QDir folder(args[2]);folder.mkpath(".");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,folder.absolutePath());
    wantsVideo=args.contains("--video");
    const QHostAddress at(args.contains("--at")?args.value(args.indexOf("--at")+1):QString());
    if (wantsVideo) {stream.setFileName(folder.filePath("stream.h264"));if (!stream.open(QIODevice::WriteOnly)) return 2;}
    // One key for all trials, so that --again is the same device.
    const auto key=QByteArray(32,args.contains("--who")?args.value(args.indexOf("--who")+1).toLatin1().at(0):'t');
    // Its sound goes to a file, not to the speakers here.
    static QFile sound(folder.filePath("sound.pcm"));
    if (!sound.open(QIODevice::WriteOnly)) return 2;
    struct Ear final : Audio {
        bool start(Sound) override {return true;}
        void play(const QByteArray &pcm) override {sound.write(pcm);sound.flush();}
    };
    Link link{&capture,[]{return std::make_unique<Ear>();}};
    Collaboration tools(&link,false);
    QImage last;QString digits,why;
    bool live=false,ended=false;
    int frames=0;
    QObject::connect(&link,&Link::verification,&link,[&](const QString &d){digits=d;say("digits "+d);});
    QObject::connect(&link,&Link::waiting,&link,[&]{say("waiting for the owner, digits "+digits);});
    QObject::connect(&link,&Link::started,&link,[&](const Config &c,bool){
        live=true;const auto s=c.screens[0].pixels;
        say(QString("live %1x%2 mode %3 control %4 sound %5").arg(s.width()).arg(s.height()).arg(int(c.mode)).arg(c.control).arg(c.audio));
    });
    QObject::connect(&link,&Link::finished,&link,[&](const QString &reason){ended=true;why=reason;say("ended: "+reason);});
    QObject::connect(&link,&Link::displayResized,&link,[&](int,const Display &d){say(QString("now %1x%2").arg(d.pixels.width()).arg(d.pixels.height()));});
    QObject::connect(&link,&Link::controlRevoked,&link,[]{say("control taken back");});
    QObject::connect(&link,&Link::phoneOffered,&link,[](PhoneState s){say(QString("phone buttons %1 locked %2").arg(s.acts).arg(s.locked));});
    QObject::connect(&link,&Link::warning,&link,[](const QString &w){say("warning: "+w);});
    QObject::connect(&link,&Link::frame,&link,[&](int id,const Picture &p){++frames;last=p.image();link.presented(id,p.sequence);});
    QObject::connect(&link,&Link::hostSaved,&link,[&](const QByteArray &info){
        QFile f(folder.filePath("host"));if (f.open(QIODevice::WriteOnly)) f.write(info);
        say(Saved::fromHost(info).key.isEmpty()?"allowed once":"allowed for good");
    });
    QByteArray original; // As the phone made it, which the proof is for.
    link.offerPairing([key,&original](const QByteArray &host,const QByteArray &invitation){return Saved::viewerInfo(Saved::viewerSecret(key,host),original.isEmpty()?invitation:original);});
    if (args.contains("--again")) {
        QFile f(folder.filePath("host"));
        if (!f.open(QIODevice::ReadOnly)) {say("nobody allowed this device for good");return 2;}
        const auto host=Saved::fromHost(f.readAll());
        link.openSaved(0,Saved::viewerSecret(key,host.key),host.key+host.routes,RelayAccess::Disabled,{at});
    } else {
        auto text=args[1];
        if (const auto code=Code::digits(text);!code.isEmpty()) {
            text.clear();
            CodeSearch search;
            bool over=false;
            QObject::connect(&search,&CodeSearch::found,&link,[&](const QString &t){text=t;over=true;});
            QObject::connect(&search,&CodeSearch::failed,&link,[&](CodeSearch::Problem){over=true;});
            search.start(code,RelayAccess::Disabled,at.isNull()?QList<QHostAddress>():QList<QHostAddress>{at});
            until(60000,[&]{return over;});
            if (text.isEmpty()) {say("nobody shows that code");return 1;}
            say("found it by its code");
        }
        if (auto i=Invite::parse(text);!at.isNull() && i.internet.size()>49) {
            // An emulator knows only its address behind the computer it runs on.
            original=i.text().toUtf8();
            const auto here=at.isLoopback()?ownAddress():at;
            char ip[4];qToBigEndian(here.toIPv4Address(),ip);
            QSet<quint16> ports;
            for (int n=49;n+6<=i.internet.size();n+=6) {
                i.internet.replace(n,4,ip,4);
                if (const auto port=qFromBigEndian<quint16>(i.internet.constData()+n+4);at.isLoopback() && !ports.contains(port)) {ports.insert(port);passOn(here,port);}
            }
            text=i.text();
        }
        link.joinWithOptions(text,RelayAccess::Disabled);
    }
    if (!until(90000,[&]{return live || ended;}) || ended) {say("not connected: "+why);return 1;}
    // Its input may block, so it has a thread of its own.
    std::thread([&]{
        for (std::string line;std::getline(std::cin,line);)
            QMetaObject::invokeMethod(&link,[&,words=QString::fromStdString(line).split(' ',Qt::SkipEmptyParts),all=QString::fromStdString(line)]{
                if (words.isEmpty() || ended) return;
                const auto what=words[0];
                const auto place=[&](int n){return quint16(qRound(qBound(0.,words.value(n).toDouble(),1.)*65535));};
                const auto send=[&](Action a,quint16 x,quint16 y,int code){link.input(0,{a,x,y,code});};
                if (what=="tap" || what=="hold") {
                    send(Action::Move,place(1),place(2),0);send(Action::Down,place(1),place(2),1);
                    until(what=="tap"?80:words.value(3).toInt(),[]{return false;});
                    send(Action::Up,place(1),place(2),1);
                } else if (what=="drag") {
                    const double x=words.value(1).toDouble(),y=words.value(2).toDouble(),tx=words.value(3).toDouble(),ty=words.value(4).toDouble();
                    const auto part=[](double v){return quint16(qRound(qBound(0.,v,1.)*65535));};
                    send(Action::Down,part(x),part(y),1);
                    const int ms=qMax(20,words.value(5).toInt());
                    QElapsedTimer clock;clock.start();
                    while (clock.elapsed()<ms) {const double t=double(clock.elapsed())/ms;send(Action::Move,part(x+(tx-x)*t),part(y+(ty-y)*t),0);until(8,[]{return false;});}
                    send(Action::Move,part(tx),part(ty),0);send(Action::Up,part(tx),part(ty),1);
                } else if (what=="wheel") {for (int i=0,n=words.value(3).toInt();i<qAbs(n);++i) {send(Action::Scroll,place(1),place(2),n>0?120:-120);until(30,[]{return false;});}}
                else if (what=="right" || what=="middle") {const int b=what=="right"?2:3;send(Action::Down,32768,32768,b);send(Action::Up,32768,32768,b);}
                else if (what=="text") for (const auto c:all.mid(5).toUcs4()) send(Action::Text,0,0,int(c));
                else if (what=="key") {
                    QList<int> keys;for (const auto &k:words.mid(1)) keys.append(k.toInt(nullptr,0));
                    for (int k:keys) send(Action::KeyDown,0,0,k);
                    for (auto k=keys.crbegin();k!=keys.crend();++k) send(Action::KeyUp,0,0,*k);
                } else if (what=="act") link.requestPhone(PhoneAct(words.value(1).toInt()));
                else if (what=="shot") say(last.save(folder.filePath(words.value(1)+".png"))?"saved "+words.value(1):"no picture");
                else if (what=="wait") until(words.value(1).toInt(),[]{return false;});
                else if (what=="copy") app.clipboard()->setText(all.mid(5));
                else if (what=="pasted") say("clipboard: "+app.clipboard()->text());
                else if (what=="send") tools.sendDocuments({QUrl::fromLocalFile(all.mid(5))});
                else if (what=="count") say(QString("%1 pictures, %2 of video with %3 bytes, %4 s of sound").arg(frames).arg(pictures).arg(streamed).arg(double(sound.size())/192000,0,'f',1));
                else if (what=="smaller") link.requestPicture({Mode::Motion,words.value(1).toInt(),20});
                else if (what=="flood") {
                    int n=0;
                    QElapsedTimer clock;clock.start();
                    for (;clock.elapsed()<words.value(3).toInt()*1000 && !ended;++n) {
                        send(Action::Down,place(1),place(2),1);send(Action::Up,place(1),place(2),1);
                        for (int k:{Qt::Key_Down,Qt::Key_Right,Qt::Key_Return}) {send(Action::KeyDown,0,0,k);send(Action::KeyUp,0,0,k);}
                        until(4,[]{return false;});
                    }
                    say(QString("%1 taps and three times as many keys").arg(n));
                }
                else if (what=="quit") link.stop();
            },Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(&link,[&]{if (!ended) link.stop();});
    }).detach();
    while (!ended) until(1000,[&]{return ended;});
    say(QString("%1 pictures").arg(frames));
    if (auto ticket=link.resumption();args.contains("--return") && ticket.valid()) {
        // The phone gave its own address again.
        const auto here=at.isLoopback()?ownAddress():at;
        char ip[4];qToBigEndian(here.toIPv4Address(),ip);
        for (int n=0;n+6<=ticket.routes.size();n+=6) {
            if (!at.isNull()) ticket.routes.replace(n,4,ip,4);
            if (at.isLoopback()) passOn(here,qFromBigEndian<quint16>(ticket.routes.constData()+n+4));
        }
        bool in=false,over=false;
        while (!in && ticket.valid()) {
            over=false;
            Link back{&capture,[]{return std::make_unique<Ear>();}};
            QObject::connect(&back,&Link::started,&back,[&](const Config &c,bool){in=true;say(QString("back with control %1").arg(c.control));});
            QObject::connect(&back,&Link::controlRevoked,&back,[]{say("control taken back");});
            QObject::connect(&back,&Link::finished,&back,[&](const QString &reason){over=true;say("not back: "+reason);});
            back.resume(ticket);
            until(25000,[&]{return in || over;});
            if (in && !over) {
                until(1500,[]{return false;});
                back.input(0,{Action::Down,32768,32768,1});back.input(0,{Action::Up,32768,32768,1});
                until(2500,[]{return false;});
            }
            back.stop();
            if (!in) until(1000,[]{return false;});
        }
    }
    std::cout.flush();
    std::_Exit(0); // The thread may still wait for a line.
}
