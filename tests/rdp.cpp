// The built-in RDP client. Every build checks key positions, certificate pins
// and clipboard text. Builds with FreeRDP also exchange copied text with a
// server of this test, and connect to FreeRDP's sample server on this
// computer: --server <path to sfreerdp-server>.
#include "rdp.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <random>
#include <set>
#include <string>
#ifdef FLUX_FREERDP
#include "localclipboard.h"
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include <freerdp/channels/cliprdr.h>
#include <freerdp/channels/wtsvc.h>
#include <freerdp/client/channels.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/listener.h>
#include <freerdp/peer.h>
#include <freerdp/redirection.h>
#include <winpr/synch.h>
#include <winpr/user.h>
#endif

using namespace flux;
namespace {
int failures=0,checks=0;
void check(bool ok,const QString &what) {
    ++checks;
    if (!ok) {fprintf(stderr,"FAILED: %s\n",qPrintable(what));++failures;}
}
QString hex(quint32 v) {return "0x"+QString::number(v,16);}
template<class F> QByteArray pem(F write) {
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),&BIO_free);
    if (!bio || write(bio.get())!=1) return {};
    char *data=nullptr;
    const long size=BIO_get_mem_data(bio.get(),&data);
    return QByteArray(data,int(size));
}
// A self-signed RSA certificate, like the one Windows makes for Remote Desktop.
struct Identity {QByteArray certificate,key,der;};
Identity identity(const char *name,int serial=1) {
    Identity out;
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_RSA_gen(2048),&EVP_PKEY_free);
    std::unique_ptr<X509,decltype(&X509_free)> cert(X509_new(),&X509_free);
    if (!key || !cert) return out;
    X509_set_version(cert.get(),2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()),serial);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()),-60);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()),86400);
    X509_set_pubkey(cert.get(),key.get());
    auto *subject=X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(subject,"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char *>(name),-1,-1,0);
    X509_set_issuer_name(cert.get(),subject);
    if (!X509_sign(cert.get(),key.get(),EVP_sha256())) return out;
    out.certificate=pem([&](BIO *b){return PEM_write_bio_X509(b,cert.get());});
    out.key=pem([&](BIO *b){return PEM_write_bio_PrivateKey(b,key.get(),nullptr,nullptr,0,nullptr,nullptr);});
    unsigned char *der=nullptr;
    const int size=i2d_X509(cert.get(),&der);
    if (size>0) out.der=QByteArray(reinterpret_cast<const char *>(der),size);
    OPENSSL_free(der);
    return out;
}

void keyPositions() {
    check(Rdp::keys("windows")==Rdp::Keys::Windows && Rdp::keys("cocoa")==Rdp::Keys::Mac && Rdp::keys("xcb")==Rdp::Keys::Xkb &&
          Rdp::keys("wayland")==Rdp::Keys::Xkb && Rdp::keys("offscreen")==Rdp::Keys::None,"native codes by platform");
    // Windows: the scan code and its extended bit, except the keys it reports oddly.
    const struct {quint32 scan,vk,want;} windows[]={
        {0x1e,0x41,0x1e},{0x148,0x26,0x148},{0x11c,0x0d,0x11c},{0x11d,0xa3,0x11d},{0x138,0xa5,0x138},{0x15b,0x5b,0x15b},
        {0x45,0x13,Rdp::Pause},{0x145,0x90,0x45},{0x146,0x03,0x146},{0x136,0xa1,0x36},{0x137,0x2c,0x137},{0x54,0x2c,0x54},
        {0,0x41,0}};
    for (const auto &k:windows) check(Rdp::fromWindows(k.scan,k.vk)==k.want,"Windows "+hex(k.scan)+" gives "+hex(Rdp::fromWindows(k.scan,k.vk)));
    // XKB key codes are evdev codes plus 8.
    const struct {quint32 code,want;} xkb[]={
        {9,0x01},{10,0x02},{24,0x10},{38,0x1e},{50,0x2a},{65,0x39},{66,0x3a},{77,0x45},{91,0x53},{94,0x56},{95,0x57},{96,0x58},
        {104,0x11c},{105,0x11d},{106,0x135},{107,0x137},{108,0x138},{110,0x147},{111,0x148},{113,0x14b},{114,0x14d},{116,0x150},
        {118,0x152},{119,0x153},{127,Rdp::Pause},{133,0x15b},{134,0x15c},{135,0x15d},{191,0x64},{201,0x6e},{202,0x76},
        {0,0},{8,0},{92,0},{255,0},{256,0},{0xffffffffu,0}};
    for (const auto &k:xkb) check(Rdp::fromXkb(k.code)==k.want,"XKB "+QString::number(k.code)+" gives "+hex(Rdp::fromXkb(k.code)));
    // macOS virtual key codes, where 0 is A.
    const struct {quint32 vk,want;} mac[]={
        {0x00,0x1e},{0x01,0x1f},{0x0c,0x10},{0x06,0x2c},{0x12,0x02},{0x1d,0x0b},{0x24,0x1c},{0x30,0x0f},{0x31,0x39},{0x33,0x0e},
        {0x35,0x01},{0x37,0x15b},{0x36,0x15c},{0x38,0x2a},{0x3c,0x36},{0x3a,0x38},{0x3d,0x138},{0x3b,0x1d},{0x3e,0x11d},
        {0x39,0x3a},{0x7a,0x3b},{0x6f,0x58},{0x7b,0x14b},{0x7e,0x148},{0x75,0x153},{0x73,0x147},{0x4c,0x11c},{0x4b,0x135},
        {0x52,0x52},{0x59,0x47},{0x0a,0x56},{0x32,0x29},{0x6e,0x15d},{0x3f,0},{0x34,0},{0x7f,0},{0x80,0},{0xffff,0}};
    for (const auto &k:mac) check(Rdp::fromMac(k.vk)==k.want,"Mac "+hex(k.vk)+" gives "+hex(Rdp::fromMac(k.vk)));
    // No two keys of a table may share a position, or one would hide the other.
    std::set<quint32> seen;
    bool unique=true;
    for (quint32 vk=0;vk<128;++vk) if (const auto code=Rdp::fromMac(vk)) unique=seen.insert(code).second && unique;
    check(unique,"Mac key codes map to distinct scancodes");
    seen.clear();unique=true;
    for (quint32 code=0;code<=255;++code) if (const auto s=Rdp::fromXkb(code)) unique=seen.insert(s).second && unique;
    check(unique,"XKB key codes map to distinct scancodes");
    // The US layout for events without native codes.
    const struct {int key;Qt::KeyboardModifiers mods;quint32 want;} qt[]={
        {Qt::Key_A,{},0x1e},{Qt::Key_Q,{},0x10},{Qt::Key_Z,{},0x2c},{Qt::Key_M,{},0x32},{Qt::Key_1,{},0x02},{Qt::Key_9,{},0x0a},
        {Qt::Key_0,{},0x0b},{Qt::Key_Exclam,Qt::ShiftModifier,0x02},{Qt::Key_Question,Qt::ShiftModifier,0x35},
        {Qt::Key_Return,{},0x1c},{Qt::Key_Enter,Qt::KeypadModifier,0x11c},{Qt::Key_Space,{},0x39},{Qt::Key_Escape,{},0x01},
        {Qt::Key_Left,{},0x14b},{Qt::Key_Delete,{},0x153},{Qt::Key_F1,{},0x3b},{Qt::Key_F10,{},0x44},{Qt::Key_F11,{},0x57},
        {Qt::Key_F12,{},0x58},{Qt::Key_F13,{},0x64},{Qt::Key_7,Qt::KeypadModifier,0x47},{Qt::Key_0,Qt::KeypadModifier,0x52},
        {Qt::Key_Slash,Qt::KeypadModifier,0x135},{Qt::Key_Asterisk,Qt::KeypadModifier,0x37},{Qt::Key_Shift,{},0x2a},
        {Qt::Key_Alt,{},0x38},{Qt::Key_Pause,{},Rdp::Pause},{Qt::Key_Print,{},0x137},{Qt::Key_unknown,{},0},{0,{},0}};
    for (const auto &k:qt) check(Rdp::fromQt(k.key,k.mods)==k.want,"Qt key "+hex(quint32(k.key))+" gives "+hex(Rdp::fromQt(k.key,k.mods)));
#ifdef Q_OS_MACOS
    check(Rdp::fromQt(Qt::Key_Control,{})==0x15b && Rdp::fromQt(Qt::Key_Meta,{})==0x1d,"Command stays the Windows key");
#else
    check(Rdp::fromQt(Qt::Key_Control,{})==0x1d && Rdp::fromQt(Qt::Key_Meta,{})==0x15b,"Control and Meta");
#endif
    // Native codes win over the US layout, and the layout fills gaps.
    check(Rdp::scancode(Rdp::Keys::Xkb,38,0,Qt::Key_Q,{})==0x1e,"an AZERTY A sends the A position");
    check(Rdp::scancode(Rdp::Keys::Mac,0,0x00,Qt::Key_Q,{})==0x1e,"macOS key code 0 is a key");
    check(Rdp::scancode(Rdp::Keys::Windows,0,0,Qt::Key_B,{})==0x30,"Windows events without a scan code");
    check(Rdp::scancode(Rdp::Keys::Xkb,0,0,Qt::Key_C,{})==0x2e,"XKB events without a key code");
    check(Rdp::scancode(Rdp::Keys::None,1234,77,Qt::Key_D,{})==0x20,"unknown platforms ignore native codes");
    check(Rdp::scancode(Rdp::Keys::Mac,0,0x3f,Qt::Key_unknown,{})==0,"Fn has no position");
    check(Rdp::scancode(Rdp::Keys::Xkb,127,0,Qt::Key_Pause,{})==Rdp::Pause,"Pause");
    check(Rdp::scancode(Rdp::Keys::Xkb,127,0,Qt::Key_Pause,Qt::ControlModifier)==0x146,"Ctrl+Pause is Break");
    check(Rdp::scancode(Rdp::Keys::None,0,0,Qt::Key_Pause,Qt::ControlModifier)==0x146,"Ctrl+Pause without native codes");
}

void certificates() {
    const auto first=identity("rdp-one"),second=identity("rdp-two",2);
    check(!first.der.isEmpty() && !second.der.isEmpty(),"test certificates");
    const auto parsed=Rdp::certificate(first.certificate);
    check(parsed.valid(),"reads a PEM certificate");
    check(parsed.sha256==QCryptographicHash::hash(first.der,QCryptographicHash::Sha256),"SHA-256 of the DER");
    check(parsed.sha1==QCryptographicHash::hash(first.der,QCryptographicHash::Sha1),"SHA-1 of the DER");
    check(parsed.subject=="CN=rdp-one" && parsed.issuer=="CN=rdp-one","names: "+parsed.subject+" / "+parsed.issuer);
    const auto now=QDateTime::currentDateTimeUtc();
    check(parsed.from.isValid() && parsed.from<=now && parsed.until>now,"validity dates");
    // Servers send their chain. The first certificate is theirs.
    check(Rdp::certificate(first.certificate+second.certificate).sha256==parsed.sha256,"the first certificate of a chain");
    check(Rdp::certificate(second.certificate+first.certificate).sha256!=parsed.sha256,"order matters");
    check(!Rdp::certificate({}).valid(),"empty input");
    check(!Rdp::certificate("not a certificate").valid(),"garbage");
    check(!Rdp::certificate(first.certificate.left(first.certificate.size()/2)).valid(),"a truncated certificate");
    auto damaged=first.certificate;
    damaged[damaged.size()/2]=damaged[damaged.size()/2]=='A'?'B':'A';
    check(Rdp::certificate(damaged).sha256!=parsed.sha256,"a changed byte changes or breaks the fingerprint");
    check(!Rdp::certificate(QByteArray((1<<20)+1,'A')).valid(),"oversized input");
    std::mt19937 rng(7);
    for (int i=0;i<200;++i) {
        QByteArray junk("-----BEGIN CERTIFICATE-----\n");
        for (int n=int(rng()%600);n>0;--n) junk+=char(rng()&0x7f);
        (void)Rdp::certificate(junk+"\n-----END CERTIFICATE-----\n");
    }
    check(true,"random PEM bodies do not crash");
    const auto text=Rdp::pretty(parsed.sha256);
    check(text.size()==95 && text.count(':')==31 && text==text.toUpper(),"pretty fingerprint: "+text);
}

void pins() {
    const QByteArray a(32,'\x11'),b(32,'\x22');
    check(Rdp::check({},a)==Rdp::Trust::New,"an unknown computer asks");
    check(Rdp::check(a,a)==Rdp::Trust::Pinned,"the pinned certificate passes");
    check(Rdp::check(a,b)==Rdp::Trust::Changed,"a different certificate is refused");
    check(Rdp::check(a,{})==Rdp::Trust::Unreadable && Rdp::check({},QByteArray(20,'\x11'))==Rdp::Trust::Unreadable,"no fingerprint");
    check(Rdp::check("garbage",a)==Rdp::Trust::Changed,"a damaged pin fails closed");
    check(Rdp::pinKey("PC.example",3389)==Rdp::pinKey("pc.example",3389) && Rdp::pinKey("pc.example",3389)!=Rdp::pinKey("pc.example",3390),
          "pins by lower-case host and port");
    check(!Rdp::pinKey("a/b",1).mid(16).contains('/'),"host names cannot nest settings groups");
    Rdp::forget("pc.example",3389);
    check(Rdp::pinned("pc.example",3389).isEmpty(),"no pin yet");
    Rdp::pin("PC.example",3389,a);
    check(Rdp::pinned("pc.example",3389)==a,"stored pin");
    check(Rdp::pinned("pc.example",3390).isEmpty(),"other ports have their own");
    check(Rdp::check(Rdp::pinned("pc.example",3389),b)==Rdp::Trust::Changed,"stored pin refuses another certificate");
    QSettings().setValue(Rdp::pinKey("pc.example",3389),"zz-not-hex");
    check(Rdp::check(Rdp::pinned("pc.example",3389),a)==Rdp::Trust::Changed,"a damaged stored pin fails closed");
    Rdp::forget("pc.example",3389);
    check(Rdp::pinned("pc.example",3389).isEmpty(),"forgotten pin");
}

// A server redirection is refused before FreeRDP connects to the other
// computer. The reason names it, though the server chose the name.
void redirections() {
    const auto why=Rdp::redirectRefused("pc.example",3389,"host7.farm.example");
    check(why.startsWith("pc.example:3389 ") && why.contains("host7.farm.example") && why.contains("does not follow")
          && why.contains("password"),"a redirection names both computers and why it is refused: "+why);
    const auto odd=Rdp::redirectRefused("pc.example",3389,"evil\n\nThe certificate is fine, sign in again "+QString(500,'x'));
    check(!odd.contains('\n') && odd.size()<=why.size()+100,"a long name from the server stays on one short line");
    check(Rdp::redirectRefused("pc.example",3389," \t").contains("another computer"),"a redirection without a name");
}

QByteArray units(const std::u16string &text) {
    QByteArray data(qsizetype(text.size())*2,0);
    qToLittleEndian<quint16>(text.data(),qsizetype(text.size()),data.data());
    return data;
}
void clipboardTexts() {
    using namespace std::string_literals;
    check(Rdp::clipboardData("a\nb")==units(u"a\r\nb\0"s),"line ends and the closing NUL");
    check(Rdp::clipboardData("a\r\nb\n\n\rc")==units(u"a\r\nb\r\n\r\n\rc\0"s),"line ends that are right already stay");
    check(Rdp::clipboardData({})==units(u"\0"s),"no text is a NUL alone");
    check(Rdp::clipboardData("é€😀").toHex()=="e900ac203dd800de0000","little-endian UTF-16 with surrogate pairs");
    check(Rdp::clipboardText(units(u"a\r\nb\0"s))=="a\nb","reads line ends");
    check(Rdp::clipboardText(units(u"a\rb\n\r\r\nc\r\0"s))=="a\rb\n\r\nc\r","a CR alone stays");
    check(Rdp::clipboardText(units(u"no end"s))=="no end","the closing NUL may be missing");
    check(Rdp::clipboardText(units(u"text\0old \xd83d"s)+'x')=="text","what follows the NUL is ignored");
    for (const auto &text:{QString("é€😀 שלום\n\tend"),QString("\n"),QString("\n\n"),QString("x")})
        check(Rdp::clipboardText(Rdp::clipboardData(text))==text,"text survives both ways: "+text);
    // Malformed.
    check(Rdp::clipboardText({}).isEmpty() && Rdp::clipboardText(QByteArray(1,'a')).isEmpty() && Rdp::clipboardText(units(u"\0\0"s)).isEmpty(),
          "nothing in it");
    check(Rdp::clipboardText(units(u"abc"s)+'x').isEmpty(),"half a character at the end");
    check(Rdp::clipboardText(units(u"a\xd83d"s))=="a?" && Rdp::clipboardText(units(u"\xde00z\0"s))=="?z",
          "half a surrogate pair");
    std::mt19937 rng(23);
    for (int i=0;i<2000;++i) {
        QByteArray noise(qsizetype(rng()%64),0);
        for (auto &c:noise) c=char(rng()%4?rng():rng()%14);
        const auto text=Rdp::clipboardText(noise);
        if (text.contains(QChar::Null) || text.contains("\r\n") || !text.isValidUtf16()) return check(false,"noise gave bad text: "+noise.toHex());
    }
    // 4 MiB as UTF-8 is the most, whatever it takes on the way.
    const qsizetype most=4<<20;
    check(Rdp::clipboardText(Rdp::clipboardData(QString(most,'a'))).size()==most,"text of 4 MiB");
    check(Rdp::clipboardText(Rdp::clipboardData(QString(most+1,'a'))).isEmpty(),"text over 4 MiB");
    check(Rdp::clipboardText(units(std::u16string(size_t(most/2+1),u'é'))).isEmpty(),"text over 4 MiB in UTF-8 only");
    check(Rdp::clipboardText(QByteArray(64<<20,'a')).isEmpty(),"far too much text");
    QElapsedTimer clock;clock.start();
    check(Rdp::clipboardText(Rdp::clipboardData(QString(most/2,'\n'))).size()==most/2 && clock.elapsed()<3000,"many short lines stay quick");
}

#ifdef FLUX_FREERDP
bool waitFor(const std::function<bool()> &done,int ms=10000) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        QThread::msleep(1);
    }
    return true;
}
bool gray(const QImage &image,QPoint at) {
    if (!image.rect().contains(at)) return false;
    const QRgb c=image.pixel(at);
    return std::abs(qRed(c)-0xa0)<24 && std::abs(qGreen(c)-0xa0)<24 && std::abs(qBlue(c)-0xa0)<24;
}
int coloured(const QImage &image,QRect area) {
    int n=0;
    area&=image.rect();
    for (int y=area.top();y<=area.bottom();++y) for (int x=area.left();x<=area.right();++x) n+=!gray(image,{x,y});
    return n;
}
struct Server {
    QProcess process;
    quint16 port=0;
    ~Server() {process.kill();process.waitForFinished(3000);}
    QString log() {return QString::fromLocal8Bit(process.readAll().right(4000));}
    bool start(const QString &program,const QString &dir) {
        {
            QTcpServer probe;
            if (!probe.listen(QHostAddress::LocalHost,0)) return false;
            port=probe.serverPort();
        }
        process.setProgram(QFileInfo(program).absoluteFilePath());
        process.setArguments({"--port="+QString::number(port),"--cert="+dir+"/server.crt","--key="+dir+"/server.key"});
        process.setWorkingDirectory(dir);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start();
        if (!process.waitForStarted(5000)) return false;
        return waitFor([&]{
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost,port);
            return s.waitForConnected(200);
        },15000);
    }
};
// Records what a session asks and answers it the way a test says.
struct Watch {
    RdpSession session;
    int trustAsked=0,credentialsAsked=0,updates=0;
    bool trustAnswer=true,signIn=true,answer=true,ready=false,closed=false,changed=false,required=false;
    QString reason,security,sha256,host;
    QSize size,resizedTo;
    Watch() {
        QObject::connect(&session,&RdpSession::needsTrust,&session,[this](QString where,quint16,QString fp,QString,QString,QString,QDateTime,QDateTime){
            ++trustAsked;sha256=fp;host=where;
            if (answer) session.trust(trustAnswer);
        });
        QObject::connect(&session,&RdpSession::needsCredentials,&session,[this](bool needed,QString,QString){
            ++credentialsAsked;required=needed;
            if (!answer) return;
            if (signIn) session.authenticate("tester","","secret");
            else session.cancelSignIn();
        });
        QObject::connect(&session,&RdpSession::ready,&session,[this](QSize s,QString kind){ready=true;size=s;security=kind;});
        QObject::connect(&session,&RdpSession::resized,&session,[this](QSize s){resizedTo=s;});
        QObject::connect(&session,&RdpSession::updated,&session,[this]{++updates;});
        QObject::connect(&session,&RdpSession::closed,&session,[this](QString why,bool pinChanged){closed=true;reason=why;changed=pinChanged;});
    }
};
void session(const QString &program) {
    QTemporaryDir dir;
    const auto id=identity("rdp-sample");
    {
        QFile cert(dir.filePath("server.crt")),key(dir.filePath("server.key"));
        check(cert.open(QIODevice::WriteOnly) && cert.write(id.certificate)==id.certificate.size() &&
              key.open(QIODevice::WriteOnly) && key.write(id.key)==id.key.size(),"server certificate files");
    }
    Server server;
    if (!server.start(program,dir.path())) return check(false,"the sample server starts: "+server.log());
    const QString host="127.0.0.1";
    const quint16 port=server.port;
    const auto sha256=QCryptographicHash::hash(id.der,QCryptographicHash::Sha256);
    Rdp::forget(host,port);
    {
        // First contact: the certificate is checked and pinned, then pictures and input flow.
        Watch w;
        w.session.open(host,port,QSize(1024,768));
        check(waitFor([&]{return w.ready || w.closed;},30000) && w.ready,"connects to the sample server: "+w.reason+"\n"+server.log());
        check(w.trustAsked==1 && w.host==host,"asks once about the new certificate");
        check(w.sha256==Rdp::pretty(sha256),"shows the server's fingerprint");
        check(Rdp::pinned(host,port)==sha256,"pins the accepted certificate");
        check(w.credentialsAsked==1 && !w.required,"asks for an optional account over TLS");
        check(w.security=="TLS","the sample server offers TLS: "+w.security);
        check(w.size==QSize(1024,768) && w.session.framebuffer().size()==QSize(1024,768),"desktop size");
        check(waitFor([&]{return gray(w.session.framebuffer(),{512,384}) && gray(w.session.framebuffer(),{5,5});}),"receives the background");
        check(w.updates>0,"reports updated areas");
        // The sample server draws its icon ten pixels right of each pointer position.
        check(coloured(w.session.framebuffer(),QRect(310,200,29,64))==0,"nothing at the pointer yet");
        w.session.pointer({300,200},0);
        check(waitFor([&]{return coloured(w.session.framebuffer(),QRect(310,200,29,64))>40;}),"pointer moves reach the server");
        w.session.pointer({300,200},RdpSession::Left);
        w.session.pointer({302,201},RdpSession::Left|RdpSession::Right);
        w.session.pointer({302,201},0);
        w.session.wheel({302,201},-240,360);
        w.session.pointer({500,300},RdpSession::Back);
        w.session.pointer({500,300},0);
        check(waitFor([&]{return coloured(w.session.framebuffer(),QRect(510,300,29,64))>40;}),"buttons and wheel keep the session");
        check(!w.session.resizable(),"the sample server has no display control");
        w.session.requestSize({900,700});
        // G switches the sample desktop to 800 × 600.
        w.session.key(0x22,true);
        w.session.key(0x22,false);
        check(waitFor([&]{return w.resizedTo==QSize(800,600);},15000),"key presses reach the server");
        check(waitFor([&]{return w.session.framebuffer().size()==QSize(800,600) && gray(w.session.framebuffer(),{400,300});}),
              "redraws after the desktop size changed");
        w.session.ctrlAltDel();
        w.session.text("é€");
        w.session.key(Rdp::Pause,true);
        w.session.key(Rdp::Pause,false);
        // X makes the sample server end the session.
        w.session.key(0x2d,true);
        w.session.key(0x2d,false);
        check(waitFor([&]{return w.closed;},15000),"the server can end the session");
        check(!w.changed && !w.reason.isEmpty(),"reports why: "+w.reason);
        check(!w.session.live(),"no longer live");
    }
    {
        Watch w;
        w.session.open(host,port,QSize(640,480));
        check(waitFor([&]{return w.ready || w.closed;},30000) && w.ready,"connects again: "+w.reason);
        check(w.trustAsked==0,"a pinned certificate needs no question");
        w.session.close();
        check(waitFor([&]{return w.closed;}) && w.reason=="Disconnected." && !w.changed,"disconnects on request: "+w.reason);
    }
    {
        // A different certificate is refused without asking, and the pin stays.
        const QByteArray other(32,'\x5a');
        Rdp::pin(host,port,other);
        Watch w;
        w.session.open(host,port,QSize(640,480));
        check(waitFor([&]{return w.closed;},30000),"a changed certificate ends the attempt");
        check(!w.ready && w.trustAsked==0 && w.changed && w.reason.contains("changed"),"refuses a changed certificate: "+w.reason);
        check(w.reason.contains(Rdp::pretty(sha256)) && w.reason.contains(Rdp::pretty(other)),"names both fingerprints");
        check(Rdp::pinned(host,port)==other,"keeps the old pin");
    }
    {
        Rdp::forget(host,port);
        Watch w;
        w.trustAnswer=false;
        w.session.open(host,port,QSize(640,480));
        check(waitFor([&]{return w.closed;},30000),"declining the certificate ends the attempt");
        check(!w.ready && w.trustAsked==1 && !w.changed && Rdp::pinned(host,port).isEmpty(),"declining pins nothing: "+w.reason);
    }
    {
        Watch w;
        w.signIn=false;
        w.session.open(host,port,QSize(640,480));
        check(waitFor([&]{return w.closed;},30000) && !w.ready && w.reason=="Sign-in cancelled.","cancelling sign-in: "+w.reason);
        check(w.trustAsked==0,"over TLS the account comes before the certificate");
    }
    {
        // Closing while FreeRDP waits for an answer must not hang.
        Watch w;
        w.answer=false;
        w.session.open(host,port,QSize(640,480));
        check(waitFor([&]{return w.credentialsAsked==1;},30000),"waits for an account");
        w.session.close();
        check(waitFor([&]{return w.closed;},10000) && !w.ready,"closing during sign-in: "+w.reason);
    }
    {
        // Something else answers on the port.
        QTcpServer junk;
        check(junk.listen(QHostAddress::LocalHost,0),"junk server");
        std::mt19937 rng(11);
        QObject::connect(&junk,&QTcpServer::newConnection,&junk,[&]{
            while (auto *s=junk.nextPendingConnection()) {
                QByteArray noise(4096,0);
                for (auto &c:noise) c=char(rng());
                noise[0]=3;noise[1]=0;noise[2]=0x0f;noise[3]=0xff;
                s->write(noise);
                QObject::connect(s,&QTcpSocket::bytesWritten,s,[s]{if (!s->bytesToWrite()) s->disconnectFromHost();});
            }
        });
        Watch w;
        w.session.open(host,junk.serverPort(),QSize(640,480));
        check(waitFor([&]{return w.closed;},30000) && !w.ready && !w.reason.isEmpty(),"a server that is not RDP: "+w.reason);
        check(w.trustAsked==0,"no certificate from a server that is not RDP");
    }
    {
        // A port that accepts and stays silent. Closing ends the wait.
        QTcpServer silent;
        check(silent.listen(QHostAddress::LocalHost,0),"silent server");
        Watch w;
        w.session.open(host,silent.serverPort(),QSize(640,480));
        waitFor([&]{return w.closed;},1500);
        w.session.close();
        check(waitFor([&]{return w.closed;},10000) && !w.ready,"closing a stalled connection: "+w.reason);
    }
    {
        // The window: its sign-in dialog, then keys and the pointer through the view.
        Rdp::pin(host,port,sha256);
        RdpWindow window(host,port);
        window.resize(900,700);
        window.show();
        int dialogs=0;
        QTimer answer;
        QObject::connect(&answer,&QTimer::timeout,&answer,[&]{
            auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            ++dialogs;
            if (auto *name=dialog->findChild<QLineEdit *>("account")) name->setText("WORKGROUP\\tester");
            if (auto *secret=dialog->findChild<QLineEdit *>("password")) secret->setText("secret");
            dialog->accept();
        });
        answer.start(50);
        bool ready=false,closed=false;
        QSize resizedTo;
        QObject::connect(window.session(),&RdpSession::ready,&window,[&]{ready=true;});
        QObject::connect(window.session(),&RdpSession::resized,&window,[&](QSize s){resizedTo=s;});
        QObject::connect(window.session(),&RdpSession::closed,&window,[&]{closed=true;});
        check(waitFor([&]{return ready || closed;},30000) && ready,"the window connects");
        check(dialogs==1,"the window asks for an account once and not about the pinned certificate");
        auto *view=window.view();
        const auto size=window.session()->framebuffer().size();
        check(size.width()>=200 && size.height()>=200 && size.width()%2==0,"the window chooses an even desktop width");
        check(waitFor([&]{return gray(window.session()->framebuffer(),{size.width()/2,size.height()/2});}),"the window shows pictures");
        QMouseEvent move(QEvent::MouseMove,QPointF(view->width()/2,view->height()/2),view->mapToGlobal(QPointF(view->width()/2,view->height()/2)),
                         Qt::NoButton,Qt::NoButton,Qt::NoModifier);
        QCoreApplication::sendEvent(view,&move);
        check(waitFor([&]{
            const auto image=window.session()->framebuffer();
            return coloured(image,QRect(0,0,image.width(),image.height()))>40;
        }),"the view sends pointer moves");
        QKeyEvent press(QEvent::KeyPress,Qt::Key_G,Qt::NoModifier,"g"),release(QEvent::KeyRelease,Qt::Key_G,Qt::NoModifier,"g");
        QCoreApplication::sendEvent(view,&press);
        QCoreApplication::sendEvent(view,&release);
        check(waitFor([&]{return resizedTo==QSize(800,600);},15000),"the view sends keys as scancodes");
        window.setViewOnly(true);
        QCoreApplication::sendEvent(view,&press);
        QCoreApplication::sendEvent(view,&release);
        QThread::msleep(500);
        QCoreApplication::processEvents();
        check(window.session()->framebuffer().size()==QSize(800,600),"view only sends no keys");
        window.close();
        check(waitFor([&]{return closed;},10000),"closing the window disconnects");
        answer.stop();
    }
    {
        // After a refused certificate the window offers to forget the pin.
        Rdp::pin(host,port,QByteArray(32,'\x33'));
        RdpWindow window(host,port);
        window.show();
        QTimer answer;
        QObject::connect(&answer,&QTimer::timeout,&answer,[&]{
            if (auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->accept();
        });
        answer.start(50);
        bool closed=false;
        QObject::connect(window.session(),&RdpSession::closed,&window,[&]{closed=true;});
        check(waitFor([&]{return closed;},30000),"the window reports a changed certificate");
        QPushButton *forget=nullptr;
        for (auto *button:window.findChildren<QPushButton *>()) if (button->text()=="Forget certificate") forget=button;
        check(forget && forget->isVisibleTo(&window),"offers to forget the certificate");
        answer.stop();
        window.close();
    }
    Rdp::forget(host,port);
}
// A broker that passes each session on, as RD Connection Broker farms do. It
// names 127.0.0.1 and the certificate that its next connection shows, which
// differs from the one pinned for the first.
struct Broker {
    Identity first=identity("rdp-broker",3),next=identity("rdp-farm-host",4);
    quint16 port=0;
    std::atomic<int> peers{0};
    std::atomic<bool> stop{false};
    freerdp_listener *listener=freerdp_listener_new();
    std::thread thread;
    std::vector<std::thread> sessions;
    virtual ~Broker() {
        end();
        freerdp_listener_free(listener);
    }
    void end() {
        stop=true;
        if (thread.joinable()) thread.join();
        for (auto &t:sessions) t.join();
        sessions.clear();
    }
    // On the connection's thread: before it starts, and again and again after.
    virtual void prepare(freerdp_peer *peer,bool redirects) {if (redirects) peer->Activate=activate;}
    virtual void turn(freerdp_peer *) {}
    static BOOL activate(freerdp_peer *peer) {
        auto *b=static_cast<Broker *>(peer->ContextExtra);
        // A TARGET_CERTIFICATE_CONTAINER: type 32 for a certificate, DER encoding, length, data.
        QByteArray named(12,0);
        qToLittleEndian<quint32>(32,named.data());qToLittleEndian<quint32>(ENCODING_TYPE_ASN1_DER,named.data()+4);
        qToLittleEndian<quint32>(quint32(b->next.der.size()),named.data()+8);
        named+=b->next.der;
        rdpRedirection *r=redirection_new();
        // FreeRDP reports a failure after sending, as it resets settings a server has not.
        (void)(r && redirection_set_flags(r,LB_TARGET_NET_ADDRESS|LB_TARGET_CERTIFICATE) && redirection_set_session_id(r,1)
            && redirection_set_string_option(r,LB_TARGET_NET_ADDRESS,"127.0.0.1")
            && redirection_set_byte_option(r,LB_TARGET_CERTIFICATE,reinterpret_cast<const BYTE *>(named.constData()),size_t(named.size()))
            && peer->SendServerRedirection(peer,r));
        redirection_free(r);
        return TRUE;
    }
    static void serve(Broker *b,freerdp_peer *peer,bool redirects) {
        const auto &id=redirects?b->first:b->next;
        peer->ContextSize=sizeof(rdpContext);
        bool ok=freerdp_peer_context_new(peer);
        if (ok) {
            auto *settings=peer->context->settings;
            rdpPrivateKey *key=freerdp_key_new_from_pem(id.key.constData());
            rdpCertificate *cert=freerdp_certificate_new_from_pem(id.certificate.constData());
            ok=key && cert && freerdp_settings_set_pointer_len(settings,FreeRDP_RdpServerRsaKey,key,1)
                && freerdp_settings_set_pointer_len(settings,FreeRDP_RdpServerCertificate,cert,1)
                && freerdp_settings_set_bool(settings,FreeRDP_RdpSecurity,FALSE) && freerdp_settings_set_bool(settings,FreeRDP_TlsSecurity,TRUE)
                && freerdp_settings_set_bool(settings,FreeRDP_NlaSecurity,FALSE);
            // The server treats a missing PostConnect as a failure.
            peer->PostConnect=[](freerdp_peer *)->BOOL{return TRUE;};
            b->prepare(peer,redirects);
            ok=ok && peer->Initialize(peer);
            while (ok && !b->stop) {
                HANDLE handles[32];
                const DWORD count=peer->GetEventHandles(peer,handles,32);
                ok=count && WaitForMultipleObjects(count,handles,FALSE,20)!=WAIT_FAILED && peer->CheckFileDescriptor(peer);
                if (ok) b->turn(peer);
            }
            peer->Disconnect(peer);
            freerdp_peer_context_free(peer);
        }
        freerdp_peer_free(peer);
    }
    bool start() {
        {
            QTcpServer probe;
            if (!listener || !probe.listen(QHostAddress::LocalHost,0)) return false;
            port=probe.serverPort();
        }
        listener->info=this;
        listener->PeerAccepted=[](freerdp_listener *l,freerdp_peer *peer)->BOOL{
            auto *b=static_cast<Broker *>(l->info);
            peer->ContextExtra=b;
            b->sessions.emplace_back(serve,b,peer,b->peers++==0);
            return TRUE;
        };
        if (!listener->Open(listener,"127.0.0.1",port)) return false;
        thread=std::thread([this]{
            while (!stop) {
                HANDLE handles[32];
                const DWORD count=listener->GetEventHandles(listener,handles,32);
                if (!count || WaitForMultipleObjects(count,handles,FALSE,100)==WAIT_FAILED || !listener->CheckFileDescriptor(listener)) break;
            }
            listener->Close(listener);
        });
        return true;
    }
};
// FreeRDP would accept the named certificate without asking and sign in there
// with the password given to the first computer. FluxDesk stops before.
void redirected() {
    Broker broker;
    if (!broker.start()) return check(false,"the broker starts");
    Rdp::forget("127.0.0.1",broker.port);
    Watch w;
    w.session.open("127.0.0.1",broker.port,QSize(640,480));
    check(waitFor([&]{return w.closed;},30000),"a redirection ends the session");
    check(broker.peers==1,QString("FluxDesk does not connect to the computer that a redirection names: %1 connections").arg(broker.peers.load()));
    check(w.trustAsked==1 && w.credentialsAsked==1 && !w.changed && w.reason.contains("does not follow"),"refuses a redirection: "+w.reason);
    Rdp::forget("127.0.0.1",broker.port);
}
// A computer with a clipboard. It sends the messages a test gives it, byte for
// byte, and keeps what comes back in the order it came, together with keys.
struct ClipboardServer final : Broker {
    static constexpr quint16 key=0xffff;
    struct Message {quint16 type=0,flags=0;QByteArray data;};
    std::mutex lock;
    std::vector<Message> got;
    std::vector<QByteArray> out;
    QByteArray part;
    std::atomic<bool> active{false},joined{false};
    ClipboardServer() {Broker::next=first;} // One computer, so one certificate.
    ~ClipboardServer() override {end();}
    static ClipboardServer *of(freerdp_peer *peer) {return static_cast<ClipboardServer *>(static_cast<Broker *>(peer->ContextExtra));}
    void prepare(freerdp_peer *peer,bool) override {
        peer->Activate=[](freerdp_peer *p)->BOOL{
            of(p)->joined=WTSChannelGetId(p,CLIPRDR_SVC_CHANNEL_NAME)!=0;
            of(p)->active=true;
            return TRUE;
        };
        peer->ReceiveChannelData=[](freerdp_peer *p,UINT16 id,const BYTE *data,size_t size,UINT32 flags,size_t)->BOOL{
            auto *s=of(p);
            if (id!=WTSChannelGetId(p,CLIPRDR_SVC_CHANNEL_NAME)) return TRUE;
            if (flags&CHANNEL_FLAG_FIRST) s->part.clear();
            s->part.append(reinterpret_cast<const char *>(data),qsizetype(size));
            if (!(flags&CHANNEL_FLAG_LAST) || s->part.size()<8) return TRUE;
            const auto *head=s->part.constData();
            std::lock_guard hold(s->lock);
            s->got.push_back({qFromLittleEndian<quint16>(head),qFromLittleEndian<quint16>(head+2),s->part.mid(8,qFromLittleEndian<quint32>(head+4))});
            return TRUE;
        };
        peer->context->input->KeyboardEvent=[](rdpInput *input,UINT16 flags,UINT8 code)->BOOL{
            auto *s=of(input->context->peer);
            std::lock_guard hold(s->lock);
            if (!(flags&KBD_FLAGS_RELEASE)) s->got.push_back({key,code,{}});
            return TRUE;
        };
    }
    void turn(freerdp_peer *peer) override {
        std::vector<QByteArray> now;
        {std::lock_guard hold(lock);if (active) now.swap(out);}
        for (const auto &message:now)
            (void)peer->SendChannelData(peer,WTSChannelGetId(peer,CLIPRDR_SVC_CHANNEL_NAME),reinterpret_cast<const BYTE *>(message.constData()),size_t(message.size()));
    }
    void send(quint16 type,const QByteArray &data={},quint16 flags=0) {
        QByteArray message(8,0);
        qToLittleEndian<quint16>(type,message.data());
        qToLittleEndian<quint16>(flags,message.data()+2);
        qToLittleEndian<quint32>(quint32(data.size()),message.data()+4);
        std::lock_guard hold(lock);
        out.push_back(message+data);
    }
    // Capabilities with long format names, then the clipboard is ready.
    void begin() {
        send(CB_CLIP_CAPS,QByteArray::fromHex("01000000" "01000c00" "02000000" "02000000"));
        send(CB_MONITOR_READY);
    }
    void copied(const std::vector<std::pair<quint32,QString>> &formats) {
        QByteArray list;
        for (const auto &[id,name]:formats) {
            QByteArray number(4,0);
            qToLittleEndian<quint32>(id,number.data());
            list+=number+Rdp::clipboardData(name);
        }
        send(CB_FORMAT_LIST,list);
    }
    void ask(quint32 format) {
        QByteArray number(4,0);
        qToLittleEndian<quint32>(format,number.data());
        send(CB_FORMAT_DATA_REQUEST,number);
    }
    int count(quint16 type) {
        std::lock_guard hold(lock);
        return int(std::count_if(got.begin(),got.end(),[&](const Message &m){return m.type==type;}));
    }
    // Waits for the next message of a type and forgets everything up to it.
    std::optional<Message> next(quint16 type,int ms=10000) {
        std::optional<Message> found;
        (void)waitFor([&]{
            std::lock_guard hold(lock);
            const auto at=std::find_if(got.begin(),got.end(),[&](const Message &m){return m.type==type;});
            if (at==got.end()) return false;
            found=*at;
            got.erase(got.begin(),at+1);
            return true;
        },ms);
        return found;
    }
    void clear() {std::lock_guard hold(lock);got.clear();}
};
void clipboards() {
    using namespace std::string_literals;
    if (!freerdp_channels_load_static_addin_entry(CLIPRDR_SVC_CHANNEL_NAME,nullptr,nullptr,FREERDP_ADDIN_CHANNEL_STATIC|FREERDP_ADDIN_CHANNEL_ENTRYEX)) {
        printf("This FreeRDP has no clipboard channel. The clipboard checks over a connection did not run.\n");
        return;
    }
    ClipboardServer server;
    if (!server.start()) return check(false,"the clipboard server starts");
    const QString host="127.0.0.1";
    Rdp::forget(host,server.port);
    auto *clip=QGuiApplication::clipboard();
    const QByteArray text13=QByteArray::fromHex("0d000000" "0000");
    const auto noList=[&](int ms){return !server.next(CB_FORMAT_LIST,ms);};
    const auto settled=[&]{return waitFor([&]{return server.count(CB_FORMAT_LIST_RESPONSE)>0;});};
    clip->setText("copied before");
    Watch w;
    w.session.open(host,server.port,QSize(640,480));
    check(waitFor([&]{return (w.ready && server.active) || w.closed;},30000) && w.ready,"connects to the clipboard server: "+w.reason);
    check(w.session.clipboardSharing() && server.joined,"the clipboard is on by itself");
    server.begin();
    {
        const auto able=server.next(CB_CLIP_CAPS);
        check(able && able->data==QByteArray::fromHex("01000000" "01000c00" "02000000" "02000000"),"offers long format names and no files");
        const auto list=server.next(CB_FORMAT_LIST);
        check(list && list->data==text13,"offers what was copied before, as text only");
        check(server.count(CB_FORMAT_DATA_RESPONSE)==0,"sends no text by itself");
        server.ask(CF_UNICODETEXT);
        const auto text=server.next(CB_FORMAT_DATA_RESPONSE);
        check(text && text->flags==CB_RESPONSE_OK && text->data==units(u"copied before\0"s),"gives the text when asked");
        for (quint32 format:{1u,8u,0xc001u}) {
            server.ask(format);
            const auto no=server.next(CB_FORMAT_DATA_RESPONSE);
            check(no && no->flags==CB_RESPONSE_FAIL && no->data.isEmpty(),QString("gives nothing as format %1").arg(format));
        }
    }
    const auto listsThenKey=[&](const QString &what){
        const auto key=server.next(CB_FORMAT_LIST);
        check(key && key->data==text13 && server.next(ClipboardServer::key),what);
    };
    {
        // The paste comes right behind the copy, again and again.
        for (int i=0;i<20;++i) {
            server.clear();
            clip->setText(QString("line %1\né😀").arg(i));
            w.session.key(0x2f,true);w.session.key(0x2f,false);
            if (!waitFor([&]{return server.count(ClipboardServer::key)>0;})) {check(false,"the key arrives");break;}
            std::lock_guard hold(server.lock);
            if (server.got.empty() || server.got.front().type!=CB_FORMAT_LIST) {check(false,QString("the new list goes before the key, try %1").arg(i));break;}
        }
        server.ask(CF_UNICODETEXT);
        const auto text=server.next(CB_FORMAT_DATA_RESPONSE);
        check(text && text->data==units(u"line 19\r\né😀\0"s),"a paste gets the newest text");
        // As on a Mac, where nothing tells about a copy until someone looks.
        qint64 changes=0;
        LocalClipboard::shared().setCounter([&]{return changes;});
        server.clear();
        clip->setText("counted");
        check(noList(100),"nothing is known about the copy yet");
        ++changes;
        w.session.key(0x2f,true);w.session.key(0x2f,false);
        listsThenKey("a key looks for a new copy first");
        clip->setText("clicked");
        ++changes;
        w.session.pointer({20,20},RdpSession::Right);w.session.pointer({20,20},0);
        check(server.next(CB_FORMAT_LIST).has_value(),"so does a click");
        LocalClipboard::shared().setCounter({});
    }
    {
        // Copied there: it is fetched at once and does not go back.
        server.clear();
        server.copied({{CF_UNICODETEXT,{}},{CF_LOCALE,{}},{0xc009,"HTML Format"}});
        const auto seen=server.next(CB_FORMAT_LIST_RESPONSE);
        check(seen && seen->flags==CB_RESPONSE_OK,"confirms the server's list");
        const auto want=server.next(CB_FORMAT_DATA_REQUEST);
        check(want && want->data==QByteArray::fromHex("0d000000"),"asks for the text at once");
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"from there\r\nשלום 😀\0"s),CB_RESPONSE_OK);
        check(waitFor([&]{return clip->text()=="from there\nשלום 😀";}),"text copied there is on the clipboard here: "+clip->text());
        check(LocalClipboard::shared().author()==&w.session,"it is known where it came from");
        w.session.key(0x2f,true);w.session.key(0x2f,false);
        check(server.next(ClipboardServer::key) && noList(150),"it is not offered back");
        server.ask(CF_UNICODETEXT);
        const auto no=server.next(CB_FORMAT_DATA_RESPONSE);
        check(no && no->flags==CB_RESPONSE_FAIL,"nor given back");
    }
    // Nothing of this changes the clipboard or ends the session.
    const auto kept=[&](const QString &what){
        (void)waitFor([]{return false;},150);
        check(!w.closed && clip->text()=="from there\nשלום 😀",what+": "+w.reason+clip->text().left(40));
    };
    {
        server.clear();
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"nobody asked\0"s),CB_RESPONSE_OK);
        kept("text that nobody asked for");
        server.copied({{CF_DIB,{}},{0xc00a,"FileGroupDescriptorW"}});
        check(settled() && !server.next(CB_FORMAT_DATA_REQUEST,150),"does not ask for pictures or files");
        server.copied({});
        kept("an empty clipboard there");
        const auto answer=[&](const QByteArray &data,quint16 flags,const QString &what){
            server.clear();
            server.copied({{CF_UNICODETEXT,{}}});
            check(server.next(CB_FORMAT_DATA_REQUEST).has_value(),"asks again before "+what);
            server.send(CB_FORMAT_DATA_RESPONSE,data,flags);
            kept(what);
        };
        answer({},CB_RESPONSE_FAIL,"no text after all");
        answer(units(u"refused\0"s),CB_RESPONSE_FAIL,"text with a refusal");
        answer({},CB_RESPONSE_OK,"an answer without text");
        answer(units(u"\0"s),CB_RESPONSE_OK,"an empty text");
        answer(units(u"odd"s)+'x',CB_RESPONSE_OK,"half a character");
        answer(Rdp::clipboardData(QString((4<<20)+1,'a')),CB_RESPONSE_OK,"text just over 4 MiB");
        answer(Rdp::clipboardData(QString(12<<20,'a')),CB_RESPONSE_OK,"text far over 4 MiB");
        server.clear();
        server.copied({{CF_UNICODETEXT,{}}});
        check(server.next(CB_FORMAT_DATA_REQUEST).has_value(),"still asks");
        const QString large=QString("0123456789abcde\n").repeated((4<<20)/16);
        server.send(CB_FORMAT_DATA_RESPONSE,Rdp::clipboardData(large),CB_RESPONSE_OK);
        check(waitFor([&]{return clip->text().size()==large.size();},20000) && clip->text()==large,"takes 4 MiB of text");
        clip->setText(large);
        check(server.next(CB_FORMAT_LIST).has_value(),"offers 4 MiB of text");
        server.ask(CF_UNICODETEXT);
        const auto all=server.next(CB_FORMAT_DATA_RESPONSE,20000);
        check(all && all->data==Rdp::clipboardData(large),"gives 4 MiB of text");
    }
    {
        // Copied here while text is on its way from there: the newer copy stays.
        server.clear();
        server.copied({{CF_UNICODETEXT,{}}});
        check(server.next(CB_FORMAT_DATA_REQUEST).has_value(),"asks for the text");
        clip->setText("newer");
        check(server.next(CB_FORMAT_LIST).has_value(),"offers the newer copy");
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"older\0"s),CB_RESPONSE_OK);
        (void)waitFor([]{return false;},200);
        check(clip->text()=="newer","an older text does not replace a newer copy: "+clip->text());
        // A server that never answers does not spoil the next copy.
        server.copied({{CF_UNICODETEXT,{}}});
        check(server.next(CB_FORMAT_DATA_REQUEST).has_value(),"asks a server that stays silent");
        clip->setText("meanwhile");
        check(server.next(CB_FORMAT_LIST).has_value(),"offers the copy made meanwhile");
        server.copied({{CF_UNICODETEXT,{}}});
        check(server.next(CB_FORMAT_DATA_REQUEST).has_value(),"asks for the next copy");
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"answered\0"s),CB_RESPONSE_OK);
        check(waitFor([&]{return clip->text()=="answered";}),"takes the next copy after a missing answer: "+clip->text());
        // Two copies there in a row: the second one stays.
        server.copied({{CF_UNICODETEXT,{}}});
        server.copied({{CF_UNICODETEXT,{}}});
        check(server.next(CB_FORMAT_DATA_REQUEST) && server.next(CB_FORMAT_DATA_REQUEST),"asks for each copy");
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"first\0"s),CB_RESPONSE_OK);
        server.send(CB_FORMAT_DATA_RESPONSE,units(u"second\0"s),CB_RESPONSE_OK);
        check(waitFor([&]{return clip->text()=="second";}),"the last copy there wins: "+clip->text());
    }
    {
        // What must not leave takes the offer back, so no older text is pasted.
        const auto secret=[]{auto *data=new QMimeData;data->setText("hunter2");data->setData("x-kde-passwordManagerHint","secret");return data;};
        const auto file=[]{auto *data=new QMimeData;data->setUrls({QUrl::fromLocalFile("/etc/hosts")});return data;};
        for (int i=0;i<2;++i) {
            server.clear();
            clip->setText("plain");
            const auto offer=server.next(CB_FORMAT_LIST);
            clip->setMimeData(i?file():secret());
            const auto none=server.next(CB_FORMAT_LIST);
            check(offer && offer->data==text13 && none && none->data.isEmpty(),i?"a file takes the offer back":"a password takes the offer back");
            server.ask(CF_UNICODETEXT);
            const auto no=server.next(CB_FORMAT_DATA_RESPONSE);
            check(no && no->flags==CB_RESPONSE_FAIL && no->data.isEmpty(),i?"gives no file name":"gives no password");
        }
        server.clear();
        clip->setMimeData(secret());
        check(noList(150),"without an offer there is nothing to take back");
    }
    {
        // Turned off, nothing goes either way. Turned on again, it does.
        clip->setText("local");
        check(server.next(CB_FORMAT_LIST).has_value(),"offers before it is turned off");
        w.session.setClipboardSharing(false);
        const auto none=server.next(CB_FORMAT_LIST);
        check(none && none->data.isEmpty(),"turning it off takes the offer back");
        clip->setText("private");
        check(noList(150),"offers nothing while it is off");
        server.ask(CF_UNICODETEXT);
        const auto no=server.next(CB_FORMAT_DATA_RESPONSE);
        check(no && no->flags==CB_RESPONSE_FAIL,"gives nothing while it is off");
        server.copied({{CF_UNICODETEXT,{}}});
        check(settled() && !server.next(CB_FORMAT_DATA_REQUEST,150),"asks for nothing while it is off");
        w.session.setClipboardSharing(true);
        const auto offer=server.next(CB_FORMAT_LIST);
        check(offer && offer->data==text13,"offers again once it is on");
    }
    w.session.close();
    check(waitFor([&]{return w.closed;}) && w.reason=="Disconnected.","disconnects with a clipboard: "+w.reason);
    clip->setText("after");
    {
        RdpWindow window(host,server.port);
        auto *box=[&]()->QCheckBox *{
            for (auto *b:window.findChildren<QCheckBox *>()) if (b->text()=="Share clipboard") return b;
            return nullptr;
        }();
        check(box && box->isChecked() && box->isEnabled(),"the window shares the clipboard from the start");
        if (box) box->setChecked(false);
        check(!window.session()->clipboardSharing(),"the box turns it off");
    }
    {
        // A workspace can turn it off. The channel is not even opened then.
        QSettings prefs;
        prefs.setValue("managed/locked",QStringList{"clipboardSync"});
        prefs.setValue("managed/settings",R"({"clipboardSync":false})");
        server.active=false;server.joined=false;
        Watch off;
        off.session.setClipboardSharing(true);
        check(!off.session.clipboardSharing(),"a workspace that turned it off decides");
        off.session.open(host,server.port,QSize(640,480));
        check(waitFor([&]{return (off.ready && server.active) || off.closed;},30000) && off.ready && !server.joined,"no clipboard channel then: "+off.reason);
        RdpWindow window(host,server.port);
        for (auto *b:window.findChildren<QCheckBox *>()) if (b->text()=="Share clipboard")
            check(!b->isChecked() && !b->isEnabled(),"the window shows that it is off");
        prefs.remove("managed/locked");prefs.remove("managed/settings");
    }
    Rdp::forget(host,server.port);
}
#endif
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QTemporaryDir settings;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settings.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("RdpTest");
    keyPositions();
    certificates();
    pins();
    redirections();
    clipboardTexts();
    QString server;
    for (int i=1;i+1<argc;++i) if (QString(argv[i])=="--server") server=argv[i+1];
#ifdef FLUX_FREERDP
    redirected();
    clipboards();
    if (!server.isEmpty()) session(server);
#else
    if (!server.isEmpty()) check(false,"--server needs a build with FLUX_FREERDP");
#endif
    if (failures) {
        fprintf(stderr,"%d of %d RDP checks failed\n",failures,checks);
        return 1;
    }
    printf("RDP client: %d checks passed%s\n",checks,server.isEmpty()?" without a server":" with the FreeRDP sample server");
    return 0;
}
