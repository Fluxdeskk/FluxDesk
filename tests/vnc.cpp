// The built-in VNC viewer against servers scripted in a second thread: every
// sign-in method, VeNCrypt and RSA-AES encryption, every encoding, input, the
// clipboard and hostile servers. Certificates are made for each run.
#include "vnc.h"
#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QMutex>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>
#include <QtEndian>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509v3.h>
#ifdef FLUX_VNC_ZLIB
#include <zlib.h>
#endif
#include <atomic>
#include <cstdio>
#include <functional>
#include <random>

using namespace flux;
namespace {
int failures=0,checks=0;
void check(bool ok,const QString &what) {
    ++checks;
    if (!ok) {fprintf(stderr,"FAILED: %s\n",qPrintable(what));++failures;}
}
bool waitFor(const std::function<bool()> &done,int ms=10000) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        QThread::msleep(1);
    }
    return true;
}
QByteArray be16(int v) {QByteArray b(2,0);qToBigEndian<quint16>(quint16(v),b.data());return b;}
QByteArray be32(quint32 v) {QByteArray b(4,0);qToBigEndian<quint32>(v,b.data());return b;}
// RSA-AES counts frames in a 16-byte little-endian nonce.
QByteArray nonce(quint64 count) {QByteArray b(16,0);qToLittleEndian<quint64>(count,b.data());return b;}
enum Subtype : quint32 { Plain=256, TlsNone=257, TlsVnc=258, TlsPlain=259, X509None=260, X509Vnc=261, X509Plain=262 };
QByteArray sha256(const QByteArray &data) {return QCryptographicHash::hash(data,QCryptographicHash::Sha256);}
// Hands out QSslSocket connections, so that a script can start TLS midway as VeNCrypt does.
class Listener final : public QTcpServer {
protected:
    void incomingConnection(qintptr handle) override {
        auto *socket=new QSslSocket(this);
        if (socket->setSocketDescriptor(handle)) addPendingConnection(socket);
        else delete socket;
    }
};
QByteArray cpixel(QRgb c) {
    QByteArray b(3,0);
    b[0]=char(qBlue(c));b[1]=char(qGreen(c));b[2]=char(qRed(c));
    return b;
}
QByteArray pixel(QRgb c) {return cpixel(c)+char(0);}
QByteArray header(int x,int y,int w,int h,qint32 encoding) {return be16(x)+be16(y)+be16(w)+be16(h)+be32(quint32(encoding));}
QByteArray update(int rects) {return QByteArray(2,0)+be16(rects);}
QRgb color(std::mt19937 &rng) {return 0xff000000u|(rng()&0xffffffu);}
void paint(QImage &image,int x,int y,int w,int h,QRgb c) {
    for (int j=0;j<h;++j) for (int i=0;i<w;++i) image.setPixel(x+i,y+j,c);
}
QImage black(int w,int h) {QImage i(w,h,QImage::Format_RGB32);i.fill(0xff000000u);return i;}

// One scripted server. Blocking sockets keep each script a plain sequence.
class Server final : public QThread {
public:
    explicit Server(std::function<void(Server &)> run) : script(std::move(run)) {}
    ~Server() override {wait();}
    std::atomic<quint16> port{0};
    std::atomic<bool> done{false};
    QMutex lock;
    QStringList problems;
    QList<QImage> stages;
    struct Message {int type=-1;QByteArray body;};
    QList<Message> received;
    QTcpSocket *s=nullptr;
    // RSA-AES keys once a script has agreed them: read() opens frames and write() seals them.
    QByteArray openKey,sealKey,raw,plain;
    quint64 opened=0,sealedFrames=0;
    int frame=3000;
    bool corrupt=false;
    QByteArray read(int n,int ms=10000) {
        QByteArray out;
        while (out.size()<n) {
            if (!plain.isEmpty()) {
                const auto take=std::min<qsizetype>(plain.size(),n-out.size());
                out+=plain.left(take);plain.remove(0,take);
                continue;
            }
            if (!s->bytesAvailable() && !s->waitForReadyRead(ms)) return out;
            if (openKey.isEmpty()) {out+=s->read(n-out.size());continue;}
            raw+=s->readAll();
            while (raw.size()>=2) {
                const int length=qFromBigEndian<quint16>(raw.constData());
                if (raw.size()<2+length+16) break;
                QByteArray message;
                if (!VncSession::eaxOpen(openKey,nonce(opened),raw.left(2),raw.mid(2,length+16),message)) {
                    expect(false,"an intact RSA-AES frame");return out;
                }
                ++opened;plain+=message;raw.remove(0,2+length+16);
            }
        }
        return out;
    }
    void write(const QByteArray &data) {
        QByteArray out;
        if (sealKey.isEmpty()) out=data;
        else for (qsizetype k=0;k<data.size();k+=frame) {
            const auto part=data.mid(k,frame),head=be16(int(part.size()));
            auto sealed=VncSession::eaxSeal(sealKey,nonce(sealedFrames++),head,part);
            if (corrupt) {sealed[0]=char(sealed[0]^1);corrupt=false;}
            out+=head+sealed;
        }
        s->write(out);
        while (s->bytesToWrite() && s->waitForBytesWritten(10000)) {}
    }
    // Continues the connection inside TLS, as the server of a VeNCrypt TLS subtype.
    bool secure(const QSslConfiguration &config) {
        auto *tls=qobject_cast<QSslSocket *>(s);
        if (!tls) return false;
        tls->setSslConfiguration(config);
        tls->startServerEncryption();
        return tls->waitForEncrypted(10000);
    }
    void expect(bool ok,const QString &what) {
        if (ok) return;
        QMutexLocker hold(&lock);
        problems<<what;
    }
    void stage(const QImage &image) {QMutexLocker hold(&lock);stages<<image.copy();}
    Message next(int ms=10000) {
        const auto type=read(1,ms);
        if (type.size()!=1) return {};
        QByteArray body;
        switch (quint8(type[0])) {
        case 0: body=read(19,ms);break;
        case 2: {body=read(3,ms);if (body.size()==3) body+=read(4*qFromBigEndian<quint16>(body.constData()+1),ms);break;}
        case 3: body=read(9,ms);break;
        case 4: body=read(7,ms);break;
        case 5: body=read(5,ms);break;
        case 6: {
            // A negative length starts an extended message.
            body=read(7,ms);
            if (body.size()==7) body+=read(std::abs(qFromBigEndian<qint32>(body.constData()+3)),ms);
            break;
        }
        default: expect(false,QString("unknown client message %1").arg(quint8(type[0])));return {};
        }
        return {quint8(type[0]),body};
    }
    // Waits for the viewer to ask for the next update and checks what it asks for.
    void request(bool incremental,int w,int h) {
        const auto m=next();
        expect(m.type==3 && m.body.size()==9,"an update request");
        if (m.type!=3 || m.body.size()!=9) return;
        expect(bool(m.body[0])==incremental,incremental?"an incremental request":"a full request after a size change");
        expect(qFromBigEndian<quint16>(m.body.constData()+5)==w && qFromBigEndian<quint16>(m.body.constData()+7)==h,"request size");
    }
    // The viewer may have asked with the old size when the change arrived.
    void requestAll(int w,int h) {
        for (int i=0;i<2;++i) {
            const auto m=next();
            expect(m.type==3 && m.body.size()==9,"an update request");
            if (m.type!=3 || m.body.size()!=9) return;
            if (m.body[0] && !i) continue;
            expect(!m.body[0] && qFromBigEndian<quint16>(m.body.constData()+5)==w && qFromBigEndian<quint16>(m.body.constData()+7)==h,
                   "a full request after a size change");
            return;
        }
    }
    void hangUp() {if (s->state()!=QAbstractSocket::UnconnectedState) s->waitForDisconnected(5000);}
protected:
    void run() override {
        Listener listener;
        if (!listener.listen(QHostAddress::LocalHost,0)) {expect(false,"listen");done=true;return;}
        port=listener.serverPort();
        if (!listener.waitForNewConnection(10000)) {expect(false,"the viewer never connected");done=true;return;}
        s=listener.nextPendingConnection();
        script(*this);
        if (s->state()==QAbstractSocket::ConnectedState) {
            s->flush();s->waitForBytesWritten(2000);
            s->disconnectFromHost();
            if (s->state()!=QAbstractSocket::UnconnectedState) s->waitForDisconnected(2000);
        }
        done=true;
    }
private:
    std::function<void(Server &)> script;
};
// Far more than a question may wait for, until the viewer hangs up.
void flood(Server &s) {
    const QByteArray junk(1<<20,'x');
    for (int i=0;i<32 && s.s->state()==QAbstractSocket::ConnectedState;++i) s.write(junk);
}
void version(Server &s,const QByteArray &ours="RFB 003.008\n",const QByteArray &theirs="RFB 003.008\n") {
    s.write(ours);
    s.expect(s.read(12)==theirs,"the viewer's protocol version");
}
void noSignIn(Server &s) {
    version(s);
    s.write(QByteArray(1,1)+QByteArray(1,1));
    s.expect(s.read(1)==QByteArray(1,1),"no sign-in chosen");
    s.write(be32(0));
}
// Sends ServerInit in a different native format, then checks what the viewer asks for.
void init(Server &s,int w,int h,const QByteArray &name="Test desk") {
    s.expect(s.read(1)==QByteArray(1,1),"a shared session");
    static const char native[16]={16,16,1,1,0,31,0,63,0,31,11,5,0,0,0,0};
    s.write(be16(w)+be16(h)+QByteArray(native,16)+be32(quint32(name.size()))+name);
    auto m=s.next();
    s.expect(m.type==0 && m.body.size()==19 && quint8(m.body[3])==32 && m.body[4]==24 && !m.body[5] && m.body[6]==1
             && qFromBigEndian<quint16>(m.body.constData()+7)==255 && m.body[13]==16 && m.body[14]==8 && !m.body[15],
             "32-bit little-endian true color");
    m=s.next();
    QList<qint32> list;
    for (int i=0;m.type==2 && 3+4*i+4<=m.body.size();++i) list<<qint32(qFromBigEndian<quint32>(m.body.constData()+3+4*i));
#ifdef FLUX_VNC_ZLIB
    s.expect(list.value(0)==16,"ZRLE preferred");
#endif
    for (qint32 e:{0,1,2,5,-223,-239}) s.expect(list.contains(e),QString("encoding %1 offered").arg(e));
    s.request(false,w,h);
}
QByteArray rawRect(QImage &expected,int x,int y,int w,int h,std::mt19937 &rng) {
    QByteArray out=header(x,y,w,h,0);
    for (int j=0;j<h;++j) for (int i=0;i<w;++i) {
        const auto c=color(rng);
        out+=pixel(c);expected.setPixel(x+i,y+j,c);
    }
    return out;
}
QByteArray copyRect(QImage &expected,int x,int y,int w,int h,int sx,int sy) {
    const QImage part=expected.copy(sx,sy,w,h);
    for (int j=0;j<h;++j) for (int i=0;i<w;++i) expected.setPixel(x+i,y+j,part.pixel(i,j));
    return header(x,y,w,h,1)+be16(sx)+be16(sy);
}
QByteArray rreRect(QImage &expected,int x,int y,int w,int h,std::mt19937 &rng) {
    const auto bg=color(rng);
    QByteArray out=header(x,y,w,h,2)+be32(5)+pixel(bg);
    paint(expected,x,y,w,h,bg);
    for (int i=0;i<5;++i) {
        const int sw=1+int(rng()%unsigned(w)),sh=1+int(rng()%unsigned(h));
        const int sx=int(rng()%unsigned(w-sw+1)),sy=int(rng()%unsigned(h-sh+1));
        const auto c=color(rng);
        out+=pixel(c)+be16(sx)+be16(sy)+be16(sw)+be16(sh);
        paint(expected,x+sx,y+sy,sw,sh,c);
    }
    return out;
}
// Raw tiles, new and remembered backgrounds, single-color and colored subrectangles.
QByteArray hextileRect(QImage &expected,int x,int y,int w,int h,std::mt19937 &rng) {
    QByteArray out=header(x,y,w,h,5);
    QRgb bg=0,fg=0;
    int n=0;
    for (int ty=0;ty<h;ty+=16) for (int tx=0;tx<w;tx+=16,++n) {
        const int tw=std::min(16,w-tx),th=std::min(16,h-ty),ox=x+tx,oy=y+ty;
        const auto subrect=[&](QRgb c,bool colored){
            const int sw=1+int(rng()%unsigned(tw)),sh=1+int(rng()%unsigned(th));
            const int sx=int(rng()%unsigned(tw-sw+1)),sy=int(rng()%unsigned(th-sh+1));
            if (colored) out+=pixel(c);
            out+=char(sx<<4|sy);out+=char((sw-1)<<4|(sh-1));
            paint(expected,ox+sx,oy+sy,sw,sh,c);
        };
        switch (n%5) {
        case 0:
            out+=char(1);
            for (int j=0;j<th;++j) for (int i=0;i<tw;++i) {const auto c=color(rng);out+=pixel(c);expected.setPixel(ox+i,oy+j,c);}
            break;
        case 1:
            bg=color(rng);out+=char(2)+pixel(bg);paint(expected,ox,oy,tw,th,bg);
            break;
        case 2:
            bg=color(rng);fg=color(rng);
            out+=char(2|4|8)+pixel(bg)+pixel(fg)+char(2);
            paint(expected,ox,oy,tw,th,bg);
            subrect(fg,false);subrect(fg,false);
            break;
        case 3:
            out+=char(8|16);out+=char(3);
            paint(expected,ox,oy,tw,th,bg);
            for (int i=0;i<3;++i) subrect(color(rng),true);
            break;
        default:
            out+=char(0);paint(expected,ox,oy,tw,th,bg);
        }
    }
    return out;
}
#ifdef FLUX_VNC_ZLIB
// Length bytes of ZRLE runs: one less than the length, in steps of 255.
QByteArray runLength(int length) {
    QByteArray out;
    for (int v=length-1;;v-=255) {
        if (v<255) {out+=char(v);break;}
        out+=char(255);
    }
    return out;
}
struct Deflater {
    z_stream z{};
    Deflater() {deflateInit(&z,Z_DEFAULT_COMPRESSION);}
    ~Deflater() {deflateEnd(&z);}
    QByteArray pack(const QByteArray &data) {
        QByteArray out;
        z.next_in=reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
        z.avail_in=uInt(data.size());
        char chunk[16384];
        do {
            z.next_out=reinterpret_cast<Bytef *>(chunk);z.avail_out=sizeof chunk;
            deflate(&z,Z_SYNC_FLUSH);
            out.append(chunk,qsizetype(sizeof chunk-z.avail_out));
        } while (!z.avail_out);
        return out;
    }
};
// Every ZRLE subencoding, drawn into the expected picture as it is written.
QByteArray zrleTile(QImage &expected,int x,int y,int w,int h,int kind,std::mt19937 &rng) {
    QByteArray out(1,char(kind));
    const int area=w*h;
    std::vector<QRgb> px(size_t(area),0u);
    QList<QRgb> palette;
    const auto colors=[&](int count){while (palette.size()<count) {const auto c=color(rng);if (!palette.contains(c)) palette<<c;}};
    if (!kind) {
        for (auto &c:px) {c=color(rng);out+=cpixel(c);}
    } else if (kind==1) {
        const auto c=color(rng);
        std::fill(px.begin(),px.end(),c);out+=cpixel(c);
    } else if (kind<=16) {
        colors(kind);
        for (auto c:palette) out+=cpixel(c);
        const int bits=kind==2?1:kind<=4?2:4,row=(w*bits+7)/8;
        for (int j=0;j<h;++j) {
            QByteArray packed(row,0);
            for (int i=0;i<w;++i) {
                const int index=int(rng()%unsigned(kind)),bit=i*bits;
                packed[bit/8]=char(packed[bit/8]|index<<(8-bits-bit%8));
                px[size_t(j*w+i)]=palette[index];
            }
            out+=packed;
        }
    } else {
        const int count=kind==128?0:kind-128;
        colors(count);
        for (auto c:palette) out+=cpixel(c);
        for (int i=0;i<area;) {
            const int run=std::min(area-i,rng()%3?1+int(rng()%40):256+int(rng()%400));
            const int index=count?int(rng()%unsigned(count)):0;
            const QRgb c=count?palette[index]:color(rng);
            if (!count) out+=cpixel(c)+runLength(run);
            else if (run==1 && rng()%2) out+=char(index);
            else out+=char(index|128)+runLength(run);
            std::fill_n(px.begin()+i,run,c);
            i+=run;
        }
    }
    for (int j=0;j<h;++j) for (int i=0;i<w;++i) expected.setPixel(x+i,y+j,px[size_t(j*w+i)]);
    return out;
}
QByteArray zrleRect(Deflater &zip,QImage &expected,int x,int y,int w,int h,std::mt19937 &rng,int &next) {
    static const int kinds[]={0,1,2,3,4,5,16,128,133};
    QByteArray tiles;
    for (int ty=0;ty<h;ty+=64) for (int tx=0;tx<w;tx+=64)
        tiles+=zrleTile(expected,x+tx,y+ty,std::min(64,w-tx),std::min(64,h-ty),kinds[next++%9],rng);
    const auto packed=zip.pack(tiles);
    return header(x,y,w,h,16)+be32(quint32(packed.size()))+packed;
}
#endif
struct Outcome {
    bool ready=false,closed=false;
    QString reason,name;
    QList<QImage> frames;
    QStringList clipboard;
    QImage cursor;
    QPoint hotspot;
    int bells=0,prompts=0;
    bool askedUser=false;
    // Answers to the viewer's questions about identity and missing encryption.
    // With hold, no question is answered, as when the person has not decided yet.
    bool trustAnswer=true,consentAnswer=true,hold=false;
    int trustPrompts=0,consentPrompts=0;
    QByteArray fingerprint;
    QString details,security;
    VncSession::Protection protection=VncSession::Protection::None;
    bool changed=false;
};
void watch(VncSession &session,Outcome &o,QString user={},QString password={}) {
    QObject::connect(&session,&VncSession::untrusted,&session,[&o,&session](QByteArray fingerprint,QString details){
        ++o.trustPrompts;o.fingerprint=fingerprint;o.details=details;
        if (!o.hold) session.trust(o.trustAnswer);
    });
    QObject::connect(&session,&VncSession::unencrypted,&session,[&o,&session]{
        ++o.consentPrompts;
        if (!o.hold) session.allowUnencrypted(o.consentAnswer);
    });
    QObject::connect(&session,&VncSession::ready,&session,[&o](QSize,QString name){o.ready=true;o.name=name;});
    QObject::connect(&session,&VncSession::closed,&session,[&o](QString why){o.closed=true;o.reason=why;});
    QObject::connect(&session,&VncSession::refreshed,&session,[&o,&session]{o.frames<<session.framebuffer().copy();});
    QObject::connect(&session,&VncSession::clipboard,&session,[&o](QString text){o.clipboard<<text;});
    QObject::connect(&session,&VncSession::bell,&session,[&o]{++o.bells;});
    QObject::connect(&session,&VncSession::cursorChanged,&session,[&o](QImage image,QPoint hot){o.cursor=image;o.hotspot=hot;});
    QObject::connect(&session,&VncSession::needsCredentials,&session,[&o,&session,user,password](bool withUser){
        ++o.prompts;o.askedUser=withUser;
        if (!o.hold) session.authenticate(user,password);
    });
}
bool finished(Server &server) {return waitFor([&]{return server.done.load();},20000);}
void report(Server &server,const QString &name) {
    QMutexLocker hold(&server.lock);
    for (const auto &p:server.problems) check(false,name+": server saw "+p);
}
// Runs one scripted server to its end against a session that setup prepares,
// and checks that every picture the server staged arrived.
Outcome attempt(const QString &name,const std::function<void(Server &)> &script,
                const std::function<void(VncSession &,Outcome &)> &setup={},const QString &user={},const QString &password="secret12") {
    Server server(script);
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncSession session;
    Outcome o;
    if (setup) setup(session,o);
    watch(session,o,user,password);
    session.open("127.0.0.1",server.port);
    check(waitFor([&]{return o.closed;},20000),name+": the session ends");
    o.protection=session.protection();o.security=session.security();o.changed=session.identityChanged();
    check(finished(server),name+": the server finished");
    {
        QMutexLocker hold(&server.lock);
        check(o.frames.size()==server.stages.size(),QString("%1: updates drawn: %2 of %3").arg(name).arg(o.frames.size()).arg(server.stages.size()));
        for (int i=0;i<std::min(o.frames.size(),server.stages.size());++i)
            check(o.frames[i]==server.stages[i],QString("%1: update %2 matches").arg(name).arg(i+1));
    }
    report(server,name);
    return o;
}

// Certificates made for this run only. Without an issuer one signs itself.
struct Identity {QSslCertificate certificate;QSslKey key;};
QByteArray memory(BIO *bio) {char *data=nullptr;const long n=BIO_get_mem_data(bio,&data);return QByteArray(data,qsizetype(n));}
void extend(X509 *x,X509 *issuer,int nid,const char *value) {
    X509V3_CTX context;
    X509V3_set_ctx_nodb(&context);
    X509V3_set_ctx(&context,issuer,x,nullptr,nullptr,0);
    if (X509_EXTENSION *extension=X509V3_EXT_conf_nid(nullptr,&context,nid,value)) {X509_add_ext(x,extension,-1);X509_EXTENSION_free(extension);}
}
Identity identity(const QByteArray &name,const QByteArray &alternatives,bool authority=false,const Identity *issuer=nullptr) {
    static long serial=1;
    using Cert=std::unique_ptr<X509,decltype(&X509_free)>;
    using Pkey=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
    using Bio=std::unique_ptr<BIO,decltype(&BIO_free)>;
    Pkey key(EVP_PKEY_Q_keygen(nullptr,nullptr,"EC","prime256v1"),&EVP_PKEY_free);
    Cert x(X509_new(),&X509_free),above(nullptr,&X509_free);
    Pkey signer(nullptr,&EVP_PKEY_free);
    if (issuer) {
        const auto cert=issuer->certificate.toPem(),secret=issuer->key.toPem();
        Bio a(BIO_new_mem_buf(cert.constData(),int(cert.size())),&BIO_free),b(BIO_new_mem_buf(secret.constData(),int(secret.size())),&BIO_free);
        above.reset(PEM_read_bio_X509(a.get(),nullptr,nullptr,nullptr));
        signer.reset(PEM_read_bio_PrivateKey(b.get(),nullptr,nullptr,nullptr));
    }
    X509_set_version(x.get(),2);
    ASN1_INTEGER_set(X509_get_serialNumber(x.get()),serial++);
    X509_gmtime_adj(X509_getm_notBefore(x.get()),-3600);
    X509_gmtime_adj(X509_getm_notAfter(x.get()),30L*86400);
    X509_set_pubkey(x.get(),key.get());
    // OpenSSL 4 hands out the subject read-only, so it is built apart.
    std::unique_ptr<X509_NAME,decltype(&X509_NAME_free)> subject(X509_NAME_new(),&X509_NAME_free);
    X509_NAME_add_entry_by_txt(subject.get(),"CN",MBSTRING_ASC,reinterpret_cast<const uchar *>(name.constData()),-1,-1,0);
    X509_set_subject_name(x.get(),subject.get());
    X509 *top=issuer?above.get():x.get();
    X509_set_issuer_name(x.get(),X509_get_subject_name(top));
    extend(x.get(),top,NID_basic_constraints,authority?"critical,CA:TRUE":"critical,CA:FALSE");
    extend(x.get(),top,NID_key_usage,authority?"critical,keyCertSign,cRLSign":"critical,digitalSignature");
    extend(x.get(),top,NID_subject_key_identifier,"hash");
    extend(x.get(),top,NID_authority_key_identifier,"keyid:always");
    if (!authority) extend(x.get(),top,NID_ext_key_usage,"serverAuth");
    if (!alternatives.isEmpty()) extend(x.get(),top,NID_subject_alt_name,alternatives.constData());
    X509_sign(x.get(),issuer?signer.get():key.get(),EVP_sha256());
    Bio c(BIO_new(BIO_s_mem()),&BIO_free),k(BIO_new(BIO_s_mem()),&BIO_free);
    PEM_write_bio_X509(c.get(),x.get());
    PEM_write_bio_PrivateKey(k.get(),key.get(),nullptr,nullptr,0,nullptr,nullptr);
    return {QSslCertificate(memory(c.get())),QSslKey(memory(k.get()),QSsl::Ec)};
}
QSslConfiguration certified(const Identity &id) {
    auto c=QSslConfiguration::defaultConfiguration();
    c.setLocalCertificate(id.certificate);c.setPrivateKey(id.key);
    c.setPeerVerifyMode(QSslSocket::VerifyNone);
    return c;
}
QSslConfiguration anonymous(const QByteArray &ciphers="aNULL:!eNULL:@SECLEVEL=0") {
    auto c=QSslConfiguration::defaultConfiguration();
    c.setPeerVerifyMode(QSslSocket::VerifyNone);
    c.setProtocol(QSsl::TlsV1_2);
    c.setBackendConfigurationOption("CipherString",ciphers);
    return c;
}
// Diffie-Hellman parameters with a given prime and generator 2, as PEM.
QByteArray groupOf(const QByteArray &prime) {
    const auto length=[](qsizetype n){return n<128?QByteArray(1,char(n)):n<256?QByteArray(1,char(0x81))+char(n):QByteArray(1,char(0x82))+be16(int(n));};
    const auto p=(quint8(prime[0])&0x80?QByteArray(1,0):QByteArray())+prime;
    const auto body=char(2)+length(p.size())+p+QByteArray("\x02\x01\x02",3);
    QByteArray pem="-----BEGIN DH PARAMETERS-----\n";
    const auto text=(char(0x30)+length(body.size())+body).toBase64();
    for (qsizetype k=0;k<text.size();k+=64) pem+=text.mid(k,64)+'\n';
    return pem+"-----END DH PARAMETERS-----\n";
}

// The server's side of VeNCrypt up to the viewer's choice, which it returns.
quint32 vencrypt(Server &s,const QList<quint32> &subtypes,const QByteArray &types=QByteArray(1,19)) {
    version(s);
    s.write(char(types.size())+types);
    s.expect(s.read(1)==QByteArray(1,19),"VeNCrypt chosen");
    s.write(QByteArray("\0\2",2));
    s.expect(s.read(2)==QByteArray("\0\2",2),"VeNCrypt 0.2");
    QByteArray list(1,0);
    list+=char(subtypes.size());
    for (const auto type:subtypes) list+=be32(type);
    s.write(list);
    const auto choice=s.read(4);
    return choice.size()==4?qFromBigEndian<quint32>(choice.constData()):0;
}
// What follows the security handshake in the encrypted tests: the sign-in,
// the result, one picture and the next request.
enum class Auth { None, Vnc, Plain };
void afterSecurity(Server &s,Auth auth,std::mt19937 &rng,int w=40,int h=30) {
    if (auth==Auth::Vnc) {
        QByteArray challenge(16,0);
        for (auto &c:challenge) c=char(rng());
        s.write(challenge);
        s.expect(s.read(16)==VncSession::vncResponse(challenge,"secret12"),"the DES response");
    } else if (auth==Auth::Plain) {
        const auto lengths=s.read(8);
        const bool whole=lengths.size()==8;
        const int user=whole?int(qFromBigEndian<quint32>(lengths.constData())):0,word=whole?int(qFromBigEndian<quint32>(lengths.constData()+4)):0;
        s.expect(user==5 && word==10,"Plain lengths");
        const auto name=s.read(user),secret=s.read(word);
        s.expect(name=="tilak" && secret==QString("pa55 wörd").toUtf8(),"Plain credentials");
    }
    s.write(be32(0));
    init(s,w,h);
    auto expected=black(w,h);
    s.write(update(1)+rawRect(expected,0,0,w,h,rng));
    s.stage(expected);
    s.request(true,w,h);
}

// RSA-AES as a server: the public key as sent, keys from it, and PKCS #1 v1.5.
using Pkey=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
QByteArray rsaBlob(EVP_PKEY *key,int bits) {
    BIGNUM *n=nullptr,*e=nullptr;
    const int size=(bits+7)/8;
    QByteArray out=be32(quint32(bits))+QByteArray(2*size,0);
    EVP_PKEY_get_bn_param(key,OSSL_PKEY_PARAM_RSA_N,&n);EVP_PKEY_get_bn_param(key,OSSL_PKEY_PARAM_RSA_E,&e);
    BN_bn2binpad(n,reinterpret_cast<uchar *>(out.data())+4,size);BN_bn2binpad(e,reinterpret_cast<uchar *>(out.data())+4+size,size);
    BN_free(n);BN_free(e);
    return out;
}
Pkey rsaFromBlob(const QByteArray &blob) {
    const int size=(blob.size()-4)/2;
    const auto *p=reinterpret_cast<const uchar *>(blob.constData())+4;
    BIGNUM *n=BN_bin2bn(p,size,nullptr),*e=BN_bin2bn(p+size,size,nullptr);
    OSSL_PARAM_BLD *build=OSSL_PARAM_BLD_new();
    OSSL_PARAM_BLD_push_BN(build,OSSL_PKEY_PARAM_RSA_N,n);OSSL_PARAM_BLD_push_BN(build,OSSL_PKEY_PARAM_RSA_E,e);
    OSSL_PARAM *params=OSSL_PARAM_BLD_to_param(build);
    EVP_PKEY_CTX *context=EVP_PKEY_CTX_new_from_name(nullptr,"RSA",nullptr);
    EVP_PKEY *key=nullptr;
    if (EVP_PKEY_fromdata_init(context)<=0 || EVP_PKEY_fromdata(context,&key,EVP_PKEY_PUBLIC_KEY,params)<=0) key=nullptr;
    EVP_PKEY_CTX_free(context);OSSL_PARAM_free(params);OSSL_PARAM_BLD_free(build);BN_free(n);BN_free(e);
    return Pkey(key,&EVP_PKEY_free);
}
QByteArray rsaCipher(EVP_PKEY *key,const QByteArray &in,bool encrypt) {
    EVP_PKEY_CTX *context=EVP_PKEY_CTX_new_from_pkey(nullptr,key,nullptr);
    size_t size=4096;
    QByteArray out(4096,0);
    const auto *from=reinterpret_cast<const uchar *>(in.constData());
    auto *to=reinterpret_cast<uchar *>(out.data());
    const bool ok=context && (encrypt?EVP_PKEY_encrypt_init(context):EVP_PKEY_decrypt_init(context))>0
        && EVP_PKEY_CTX_set_rsa_padding(context,RSA_PKCS1_PADDING)>0
        && (encrypt?EVP_PKEY_encrypt(context,to,&size,from,size_t(in.size())):EVP_PKEY_decrypt(context,to,&size,from,size_t(in.size())))>0;
    EVP_PKEY_CTX_free(context);
    return ok?out.left(qsizetype(size)):QByteArray();
}
struct RsaScript {
    // flood keeps sending encrypted data while the viewer asks for the sign-in.
    bool wide=false,whole=true,badHash=false,tamper=false,flood=false;
    int subtype=1,bits=2048;
    QByteArray user="tilak",password=QString("pa55 wörd").toUtf8();
    EVP_PKEY *key=nullptr;   // made for the run when absent
    bool evenModulus=false;
};
// The server's side of RSA-AES after the type was chosen. Returns the public
// key it sent, or nothing when the viewer gave up before the sign-in.
QByteArray rsaServer(Server &s,const RsaScript &r) {
    Pkey own(r.key?nullptr:EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",size_t(r.bits)),&EVP_PKEY_free);
    EVP_PKEY *key=r.key?r.key:own.get();
    auto blob=rsaBlob(key,r.bits);
    if (r.evenModulus) blob[3+(r.bits+7)/8]=char(blob[3+(r.bits+7)/8]&~1);
    s.write(blob);
    const auto head=s.read(4,5000);
    if (head.size()!=4) return {};
    const int bits=int(qFromBigEndian<quint32>(head.constData()));
    s.expect(bits>=2048 && bits<=8192,"the viewer's key length");
    const auto client=head+s.read(2*((bits+7)/8));
    const auto clientKey=rsaFromBlob(client);
    const auto length=s.read(2);
    const auto theirs=rsaCipher(key,s.read(length.size()==2?qFromBigEndian<quint16>(length.constData()):0),false);
    const int size=r.wide?32:16;
    s.expect(theirs.size()==size,"the viewer's random number");
    QByteArray mine(size,0);
    RAND_bytes(reinterpret_cast<uchar *>(mine.data()),size);
    const auto sealed=rsaCipher(clientKey.get(),mine,true);
    s.write(be16(int(sealed.size()))+sealed);
    const auto kind=r.wide?QCryptographicHash::Sha256:QCryptographicHash::Sha1;
    s.openKey=QCryptographicHash::hash(mine+theirs,kind).left(size);
    s.sealKey=QCryptographicHash::hash(theirs+mine,kind).left(size);
    s.expect(s.read(r.wide?32:20)==QCryptographicHash::hash(client+blob,kind),"the viewer's hash of both keys");
    s.corrupt=r.tamper;
    s.write(QCryptographicHash::hash(r.badHash?client+blob:blob+client,kind));
    s.write(QByteArray(1,char(r.subtype)));
    if (r.flood) {flood(s);return {};}
    const auto userLength=s.read(1);
    const auto user=s.read(userLength.size()==1?quint8(userLength[0]):0);
    const auto passwordLength=s.read(1);
    const auto password=s.read(passwordLength.size()==1?quint8(passwordLength[0]):0);
    if (userLength.isEmpty()) return {};
    s.expect(user==(r.subtype==1?r.user:QByteArray()) && password==r.password,"RSA-AES credentials: "+QString::fromUtf8(user));
    // RA2ne encrypts only the sign-in.
    if (!r.whole) {s.openKey.clear();s.sealKey.clear();}
    return blob;
}

void knownAnswers() {
    check(VncSession::des(0x133457799BBCDFF1ull,0x0123456789ABCDEFull)==0x85E813540F0AB405ull,"DES textbook vector");
    QByteArray challenge(16,0);
    for (int i=0;i<16;++i) challenge[i]=char(i);
    // Produced independently with OpenSSL's legacy DES provider.
    check(VncSession::vncResponse(challenge,"secret12").toHex()=="adcd997f8e16fee575e973f93c2b62b4","VNC response for secret12");
    check(VncSession::vncResponse(challenge,"pass").toHex()=="5fb02f4e6ec9fda06c41df1f35015138","VNC response for a short password");
    check(VncSession::vncResponse(challenge,"secret12 and more")==VncSession::vncResponse(challenge,"secret12"),"eight password bytes");
    const auto sym=[](int key,QString text,Qt::KeyboardModifiers m={}){return VncSession::keysym(key,text,m);};
    check(sym(Qt::Key_A,"a")==0x61 && sym(Qt::Key_A,"A",Qt::ShiftModifier)==0x41,"letters");
    check(sym(Qt::Key_C,QString(QChar(3)),Qt::ControlModifier)==0x63,"control shortcuts send the letter");
    check(sym(Qt::Key_C,QString(QChar(3)),Qt::ControlModifier|Qt::ShiftModifier)==0x43,"shifted shortcuts");
    check(sym(Qt::Key_Return,"\r")==0xff0d && sym(Qt::Key_Backspace,"\b")==0xff08 && sym(Qt::Key_Escape,"\x1b")==0xff1b,"editing keys");
    check(sym(Qt::Key_Tab,"\t")==0xff09 && sym(Qt::Key_Backtab,{},Qt::ShiftModifier)==0xff09,"tab");
    check(sym(Qt::Key_F1,{})==0xffbe && sym(Qt::Key_F12,{})==0xffc9,"function keys");
    check(sym(Qt::Key_Left,{})==0xff51 && sym(Qt::Key_PageDown,{})==0xff56 && sym(Qt::Key_Delete,{})==0xffff,"navigation");
    check(sym(Qt::Key_5,"5",Qt::KeypadModifier)==0xffb5 && sym(Qt::Key_Enter,"\r",Qt::KeypadModifier)==0xff8d
          && sym(Qt::Key_Plus,"+",Qt::KeypadModifier)==0xffab,"keypad");
    check(sym(Qt::Key_Shift,{})==0xffe1 && sym(Qt::Key_Alt,{})==0xffe9,"modifiers");
#ifdef Q_OS_MACOS
    check(sym(Qt::Key_Control,{})==0xffeb && sym(Qt::Key_Meta,{})==0xffe3,"Command is the super key, Control stays Control");
#else
    check(sym(Qt::Key_Control,{})==0xffe3 && sym(Qt::Key_Meta,{})==0xffeb,"control and super");
#endif
    check(sym(Qt::Key_E,"é")==0xe9 && sym(0,"€")==0x010020ac && sym(0,"😀")==0x0101f600,"Latin-1 and Unicode text");
    check(sym(Qt::Key_unknown,{})==0,"keys without a symbol");
    // The first vectors of the EAX paper, also confirmed with Nettle.
    const char *vectors[][5]={
        {"","233952DEE4D5ED5F9B9C6D6FF80FF478","62EC67F9C3A4A407FCB2A8C49031A8B3","6BFB914FD07EAE6B","E037830E8389F27B025A2D6527E79D01"},
        {"F7FB","91945D3F4DCBEE0BF45EF52255F095A4","BECAF043B0A23D843194BA972C66DEBD","FA3BFD4806EB53FA","19DD5C4C9331049D0BDAB0277408F67967E5"},
        {"1A47CB4933","01F74AD64077F2E704C0F60ADA3DD523","70C3DB4F0D26368400A10ED05D2BFF5E","234A3463C1264AC6","D851D5BAE03A59F238A23E39199DC9266626C40F80"}};
    for (const auto &v:vectors) {
        const auto key=QByteArray::fromHex(v[1]),iv=QByteArray::fromHex(v[2]),head=QByteArray::fromHex(v[3]),want=QByteArray::fromHex(v[4]);
        const auto sealed=VncSession::eaxSeal(key,iv,head,QByteArray::fromHex(v[0]));
        QByteArray opened;
        check(sealed==want,QString("EAX vector %1").arg(v[4]));
        check(VncSession::eaxOpen(key,iv,head,sealed,opened) && opened==QByteArray::fromHex(v[0]),"EAX opens its vector");
        auto forged=sealed;
        forged[forged.size()-1]=char(forged[forged.size()-1]^1);
        check(!VncSession::eaxOpen(key,iv,head,forged,opened),"EAX rejects a changed tag");
    }
    const QByteArray wide(32,'k'),message(5000,'m');
    QByteArray back;
    check(VncSession::eaxOpen(wide,nonce(7),be16(5000),VncSession::eaxSeal(wide,nonce(7),be16(5000),message),back) && back==message,
          "AES-256-EAX round trip");
    check(!VncSession::eaxOpen(wide,nonce(8),be16(5000),VncSession::eaxSeal(wide,nonce(7),be16(5000),message),back),"EAX rejects a replayed frame");
}

// The full session: VNC password, every encoding, a size change, input and clipboard.
void everything() {
    std::mt19937 rng(42);
    Server server([&rng](Server &s){
        version(s);
        s.write(QByteArray(1,1)+QByteArray(1,2));
        s.expect(s.read(1)==QByteArray(1,2),"VNC password chosen");
        QByteArray challenge(16,0);
        for (auto &c:challenge) c=char(rng());
        s.write(challenge);
        s.expect(s.read(16)==VncSession::vncResponse(challenge,"secret12"),"the DES response");
        s.write(be32(0));
        init(s,200,140);
        auto expected=black(200,140);
        s.write(update(1)+rawRect(expected,0,0,200,140,rng));
        s.stage(expected);
        // Clipboard text is only passed on once the viewer opts in.
        s.write(QByteArray(1,3)+QByteArray(3,0)+be32(6)+"secret");
        s.request(true,200,140);
        QByteArray two=update(5);
        two+=copyRect(expected,30,20,60,40,10,10); // overlapping
        two+=rreRect(expected,120,10,50,40,rng);
        two+=hextileRect(expected,3,60,70,50,rng);
        // A pointer of 10 × 12 with its hotspot at 3, 2.
        QByteArray shape=header(3,2,10,12,-239),mask;
        for (int y=0;y<12;++y) for (int x=0;x<10;++x) shape+=pixel(0xff000000u|quint32(x*20)<<16|quint32(y*20));
        for (int y=0;y<12;++y) for (int b=0;b<2;++b) {
            quint8 bits=0;
            for (int i=0;i<8;++i) if ((b*8+i+y)%3) bits|=quint8(0x80>>i);
            mask+=char(bits);
        }
        two+=shape+mask;
        two+=header(90,100,20,20,2)+be32(0)+pixel(0xff336699u);
        paint(expected,90,100,20,20,0xff336699u);
        s.write(two);
        s.stage(expected);
        s.request(true,200,140);
#ifdef FLUX_VNC_ZLIB
        Deflater zip;
        int kind=0;
        // Both rectangles advance one compression stream. Operands of + can
        // be evaluated right-to-left, so encode in explicit wire order.
        QByteArray three=update(2);
        three+=zrleRect(zip,expected,0,0,200,140,rng,kind);
        three+=zrleRect(zip,expected,130,70,40,40,rng,kind);
        s.write(three);
        s.stage(expected);
        s.request(true,200,140);
        s.write(update(1)+zrleRect(zip,expected,7,9,100,70,rng,kind));
        s.stage(expected);
        s.request(true,200,140);
#endif
        // The next request must not wait until an update has arrived whole.
        const auto slow=update(1)+rawRect(expected,0,0,200,140,rng);
        s.write(slow.first(slow.size()/2));
        s.request(true,200,140);
        s.write(slow.mid(slow.size()/2));
        s.stage(expected);
        s.write(update(1)+header(0,0,240,160,-223));
        expected=black(240,160);
        s.stage(expected);
        s.requestAll(240,160);
        s.write(update(1)+rawRect(expected,0,0,240,160,rng));
        s.stage(expected);
        // Input until the viewer's last clipboard message.
        for (;;) {
            const auto m=s.next();
            if (m.type<0) {s.expect(false,"input ended early");return;}
            if (m.type==3) continue;
            {QMutexLocker hold(&s.lock);s.received<<m;}
            if (m.type==6 && m.body.mid(7)=="done") break;
        }
        s.write(QByteArray(1,3)+QByteArray(3,0)+be32(5)+QByteArray("Gr\xfc\xdf" "e"));
        s.write(QByteArray(1,2));
    });
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o,{},"secret12 and some more");
    session.open("127.0.0.1",server.port);
    const int stages=5
#ifdef FLUX_VNC_ZLIB
        +2
#endif
        ;
    check(waitFor([&]{return o.frames.size()>=stages || o.closed;}),"all updates arrive");
    check(o.ready && o.name=="Test desk" && o.prompts==1 && !o.askedUser,"password sign-in and desktop name");
    {
        QMutexLocker hold(&server.lock);
        check(o.frames.size()==server.stages.size(),QString("updates drawn: %1 of %2").arg(o.frames.size()).arg(server.stages.size()));
        for (int i=0;i<std::min(o.frames.size(),server.stages.size());++i)
            check(o.frames[i]==server.stages[i],QString("update %1 matches pixel for pixel").arg(i+1));
    }
    check(o.cursor.size()==QSize(10,12) && o.hotspot==QPoint(3,2),"pointer shape and hotspot");
    bool shapeOk=!o.cursor.isNull();
    for (int y=0;shapeOk && y<12;++y) for (int x=0;x<10;++x) {
        const QRgb want=(x+y)%3?(0xff000000u|quint32(x*20)<<16|quint32(y*20)):0u;
        if (o.cursor.pixel(x,y)!=want) shapeOk=false;
    }
    check(shapeOk,"pointer pixels and transparency");
    session.setClipboardSharing(true);
    using V=VncSession;
    const QList<std::pair<quint32,bool>> keys{
        {V::keysym(Qt::Key_A,"a",{}),true},{V::keysym(Qt::Key_A,"a",{}),false},
        {V::keysym(Qt::Key_Return,"\r",{}),true},{V::keysym(Qt::Key_F5,{},{}),true},
        {V::keysym(Qt::Key_5,"5",Qt::KeypadModifier),true},{V::keysym(0,"€",{}),true}};
    for (auto [sym,down]:keys) session.key(sym,down);
    session.ctrlAltDel();
    session.pointer({10,20},0);
    session.pointer({10,20},V::Left);
    session.pointer({10,20},0);
    session.pointer({10,20},V::WheelUp);
    session.pointer({5000,5000},V::Right);
    session.pointer({-5,-5},0);
    session.cutText("hello Ω\r\nline");
    session.cutText("done");
    check(finished(server),"the server finished");
    check(waitFor([&]{return o.closed;}),"the session ends when the server hangs up");
    check(o.reason=="The computer closed the VNC connection.","reason for the end: "+o.reason);
    check(o.clipboard==QStringList{"Grüße"},"only shared clipboard text arrives: "+o.clipboard.join("|"));
    check(o.bells==1,"bell");
    report(server,"full session");
    QList<std::pair<quint32,bool>> sent;
    QList<std::tuple<int,int,int>> pointers;
    QStringList texts;
    for (const auto &m:server.received) {
        if (m.type==4) sent<<std::pair{qFromBigEndian<quint32>(m.body.constData()+3),bool(m.body[0])};
        if (m.type==5) pointers<<std::tuple{int(quint8(m.body[0])),int(qFromBigEndian<quint16>(m.body.constData()+1)),
                                            int(qFromBigEndian<quint16>(m.body.constData()+3))};
        if (m.type==6) texts<<QString::fromLatin1(m.body.mid(7));
    }
    const QList<std::pair<quint32,bool>> wantKeys{{0x61,true},{0x61,false},{0xff0d,true},{0xffc2,true},{0xffb5,true},{0x010020ac,true},
        {0xffe3,true},{0xffe9,true},{0xffff,true},{0xffff,false},{0xffe9,false},{0xffe3,false}};
    check(sent==wantKeys,"key events and symbols");
    const QList<std::tuple<int,int,int>> wantPointers{{0,10,20},{1,10,20},{0,10,20},{8,10,20},{4,239,159},{0,0,0}};
    check(pointers==wantPointers,"pointer buttons, wheel and clamped positions");
    check(texts==QStringList{"hello ?\nline","done"},"clipboard text as Latin-1 with line feeds: "+texts.join("|"));
}

#ifdef FLUX_VNC_ZLIB
// Text in every script, with servers such as TigerVNC and UltraVNC.
void unicodeClipboard() {
    constexpr quint32 text=1,caps=1u<<24,ask=1u<<25,peek=1u<<26,notify=1u<<27,provide=1u<<28;
    const auto cut=[](quint32 flags,const QByteArray &rest={}){return QByteArray(1,3)+QByteArray(3,0)+be32(0u-quint32(4+rest.size()))+be32(flags)+rest;};
    const auto packed=[](const QByteArray &utf8){return qCompress(be32(quint32(utf8.size()))+utf8).mid(4);};
    const auto flags=[](const Server::Message &m){return m.type==6 && m.body.size()>=11?qFromBigEndian<quint32>(m.body.constData()+7):0u;};
    QByteArray first,second;
    Server server([&](Server &s){
        noSignIn(s);
        init(s,64,48);
        s.write(cut(caps|ask|peek|notify|provide|text,be32(0)));
        s.expect(flags(s.next())==(caps|ask|peek|notify|provide|text),"what the viewer takes");
        s.write(cut(notify|text));
        s.expect(flags(s.next())==(ask|text),"new text is asked for");
        s.write(cut(provide|text,packed(QByteArray("Grüße\r\nпривет あ")+'\0')));
        // The viewer says that it has new text, and gives it when asked.
        s.expect(flags(s.next())==(notify|text),"new text is announced");
        s.write(cut(peek));
        s.expect(flags(s.next())==(notify|text),"what there is");
        s.write(cut(ask|text));
        const auto m=s.next();
        s.expect(flags(m)==(provide|text),"the text when asked");
        first=qUncompress(be32(1000)+m.body.mid(11));
        // A server that takes text unasked has it before the next key.
        s.write(cut(caps|ask|peek|notify|provide|text,be32(100000)));
        s.expect(flags(s.next())==(caps|ask|peek|notify|provide|text),"what the viewer takes, again");
        s.write(cut(provide|text,packed(QByteArray("more")+'\0')));
        const auto direct=s.next();
        s.expect(flags(direct)==(provide|text),"text without a question");
        second=qUncompress(be32(1000)+direct.body.mid(11));
        // Damaged text ends the session, and so does nothing else here.
        s.write(cut(notify|2));
        s.write(cut(provide|text,"not a stream"));
        s.hangUp();
    });
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o,{},{});
    session.setClipboardSharing(true);
    session.open("127.0.0.1",server.port);
    check(waitFor([&]{return !o.clipboard.isEmpty() || o.closed;}),"text from the server");
    check(o.clipboard==QStringList{QString::fromUtf8("Grüße\nпривет あ")} && session.unicodeClipboard(),"text in other scripts: "+o.clipboard.join("|"));
    session.cutText(QString::fromUtf8("zurück ₹\r\nend"));
    check(waitFor([&]{return o.clipboard.size()==2 || o.closed;}),"more text from the server");
    session.cutText("direct");
    check(finished(server) && waitFor([&]{return o.closed;}),"the session with an extended clipboard");
    const auto want=QByteArray("zurück ₹\r\nend")+'\0';
    check(first==be32(quint32(want.size()))+want,"text for the server");
    check(second==be32(7)+QByteArray("direct")+'\0',"text that nobody asked for");
    check(o.reason=="The VNC server sent invalid clipboard text.","damaged text: "+o.reason);
    report(server,"extended clipboard");
}
// The window shares by itself, and a paste carries what was here before.
void windowClipboard() {
    qApp->clipboard()->setText("from before");
    QStringList texts;
    Server server([&](Server &s){
        noSignIn(s);
        init(s,64,48);
        s.write(QByteArray(1,3)+QByteArray(3,0)+be32(5)+"there");
        for (;;) {
            const auto m=s.next();
            if (m.type<0) break;
            if (m.type==6) {QMutexLocker hold(&s.lock);texts<<QString::fromLatin1(m.body.mid(7));}
            if (m.type==4 && m.body[0] && qFromBigEndian<quint32>(m.body.constData()+3)==0x76) {QMutexLocker hold(&s.lock);texts<<"v";if (texts.count("v")==3) break;}
        }
    });
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncWindow window("127.0.0.1",server.port);
    window.show();
    check(waitFor([&]{return qApp->clipboard()->text()=="there";}),"text from the server without asking");
    const auto paste=[&]{QKeyEvent v(QEvent::KeyPress,Qt::Key_V,Qt::ControlModifier,QString(QChar(22))),up(QEvent::KeyRelease,Qt::Key_V,Qt::ControlModifier);
                         QApplication::sendEvent(window.view(),&v);QApplication::sendEvent(window.view(),&up);};
    paste();
    qApp->clipboard()->setText("mine");
    paste();
    auto *password=new QMimeData;password->setText("hunter2");password->setData("x-kde-passwordManagerHint","secret");
    qApp->clipboard()->setMimeData(password);
    paste();
    check(finished(server),"the window's session");
    QMutexLocker hold(&server.lock);
    check(texts==QStringList{"v","mine","v","hunter2","v"},"text before its paste: "+texts.join("|"));
}
#endif
// The 1024-bit group of RFC 2409, as Apple's sign-in uses it and as weak TLS would.
const char *oakley="FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD"
                   "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
                   "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE65381FFFFFFFFFFFFFFFF";
// Apple Remote Desktop sign-in: Diffie-Hellman, MD5 and AES-128 over the credentials.
void appleSignIn() {
    std::mt19937 rng(7);
    Server server([&rng](Server &s){
        version(s,"RFB 003.889\n");
        s.write(QByteArray(1,2)+char(2)+char(30));
        s.expect(s.read(1)==QByteArray(1,30),"Apple sign-in preferred over the VNC password");
        const auto primeBytes=QByteArray::fromHex(oakley);
        BIGNUM *prime=BN_bin2bn(reinterpret_cast<const uchar *>(primeBytes.constData()),128,nullptr);
        BIGNUM *mine=BN_new(),*ours=BN_new(),*base=BN_new(),*theirs=nullptr,*shared=BN_new();
        BN_CTX *context=BN_CTX_new();
        BN_rand(mine,256,0,0);BN_set_word(base,2);
        BN_mod_exp(ours,base,mine,prime,context);
        QByteArray key(128,0);
        BN_bn2binpad(ours,reinterpret_cast<uchar *>(key.data()),128);
        s.write(be16(2)+be16(128)+primeBytes+key);
        const auto answer=s.read(256);
        bool ok=answer.size()==256;
        if (ok) {
            theirs=BN_bin2bn(reinterpret_cast<const uchar *>(answer.constData())+128,128,nullptr);
            BN_mod_exp(shared,theirs,mine,prime,context);
            QByteArray secret(128,0),block(128,0);
            BN_bn2binpad(shared,reinterpret_cast<uchar *>(secret.data()),128);
            const auto aes=QCryptographicHash::hash(secret,QCryptographicHash::Md5);
            auto *cipher=EVP_CIPHER_CTX_new();
            int written=0,last=0;
            ok=EVP_DecryptInit_ex(cipher,EVP_aes_128_ecb(),nullptr,reinterpret_cast<const uchar *>(aes.constData()),nullptr)==1
               && EVP_CIPHER_CTX_set_padding(cipher,0)==1
               && EVP_DecryptUpdate(cipher,reinterpret_cast<uchar *>(block.data()),&written,
                                    reinterpret_cast<const uchar *>(answer.constData()),128)==1
               && EVP_DecryptFinal_ex(cipher,reinterpret_cast<uchar *>(block.data())+written,&last)==1;
            EVP_CIPHER_CTX_free(cipher);
            const QByteArray user(block.constData()),password(block.constData()+64);
            s.expect(ok && user=="tilak" && password==QString("pa55 wörd").toUtf8(),"credentials decrypted: "+QString::fromUtf8(user));
        }
        BN_free(prime);BN_free(mine);BN_free(ours);BN_free(base);BN_free(theirs);BN_free(shared);BN_CTX_free(context);
        s.write(be32(ok?0:1));
        if (!ok) return;
        init(s,32,32);
        auto expected=black(32,32);
        s.write(update(1)+rawRect(expected,0,0,32,32,rng));
        s.stage(expected);
        s.request(true,32,32);
    });
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o,"tilak","pa55 wörd");
    session.open("127.0.0.1",server.port);
    check(waitFor([&]{return !o.frames.isEmpty() || o.closed;}),"Apple sign-in completes");
    check(o.askedUser && o.prompts==1,"Apple sign-in asks for an account");
    check(finished(server),"Apple server finished");
    QMutexLocker hold(&server.lock);
    check(!o.frames.isEmpty() && !server.stages.isEmpty() && o.frames[0]==server.stages[0],"picture after Apple sign-in");
    hold.unlock();
    report(server,"Apple sign-in");
}

// RFB 3.3 and 3.7 have shorter handshakes. A wrong password ends the session.
void olderVersions() {
    std::mt19937 rng(3);
    Server old([&rng](Server &s){
        version(s,"RFB 003.003\n","RFB 003.003\n");
        s.write(be32(1));
        init(s,16,16);
        auto expected=black(16,16);
        s.write(update(1)+rawRect(expected,0,0,16,16,rng));
        s.stage(expected);
        s.request(true,16,16);
    });
    old.start();
    waitFor([&]{return old.port.load()!=0 || old.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o);
    session.open("127.0.0.1",old.port);
    check(waitFor([&]{return !o.frames.isEmpty() || o.closed;}),"RFB 3.3 without sign-in");
    check(finished(old),"RFB 3.3 server finished");
    {
        QMutexLocker hold(&old.lock);
        check(!o.frames.isEmpty() && !old.stages.isEmpty() && o.frames[0]==old.stages[0],"RFB 3.3 picture");
    }
    report(old,"RFB 3.3");
    Server wrong([](Server &s){
        version(s,"RFB 003.007\n","RFB 003.007\n");
        s.write(QByteArray(1,1)+QByteArray(1,2));
        s.expect(s.read(1)==QByteArray(1,2),"3.7 VNC password");
        s.write(QByteArray(16,'c'));
        s.read(16);
        s.write(be32(1));
        s.hangUp();
    });
    wrong.start();
    waitFor([&]{return wrong.port.load()!=0 || wrong.done.load();});
    VncSession denied;
    Outcome d;
    watch(denied,d,{},"wrong");
    denied.open("127.0.0.1",wrong.port);
    check(waitFor([&]{return d.closed;}),"a wrong 3.7 password ends the session");
    check(d.reason=="VNC sign-in failed. Check the password.","3.7 failure: "+d.reason);
    finished(wrong);
    report(wrong,"RFB 3.7 wrong password");
}

// Each hostile or broken server must end the session with a clear reason.
void hostile(const char *name,const std::function<void(Server &)> &script,const QString &reason,int limit=0) {
    Server server(script);
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncSession session;
    if (limit) session.setHandshakeLimit(limit);
    Outcome o;
    watch(session,o,{},"secret12");
    session.open("127.0.0.1",server.port);
    check(waitFor([&]{return o.closed;}),QString("%1: the session ends").arg(name));
    check(o.reason.contains(reason),QString("%1: reason \"%2\"").arg(name,o.reason));
    check(!session.live(),QString("%1: no longer live").arg(name));
    finished(server);
}
void hostileServers() {
    const auto started=[](int w,int h){return [w,h](Server &s){noSignIn(s);init(s,w,h);};};
    hostile("not VNC",[](Server &s){s.write("HTTP/1.1 200");s.hangUp();},"does not answer like a VNC server");
    hostile("silent",[](Server &s){s.hangUp();},"did not finish the VNC handshake",300);
    hostile("refused",[](Server &s){version(s);s.write(QByteArray(1,0)+be32(20)+"Too many connections");s.hangUp();},
            "refused the connection: Too many connections");
    hostile("unsupported types",[](Server &s){version(s);s.write(QByteArray(1,2)+char(16)+char(18));s.hangUp();},"does not support");
    hostile("wrong password",[](Server &s){
        version(s);s.write(QByteArray(1,1)+QByteArray(1,2));s.read(1);s.write(QByteArray(16,'x'));s.read(16);
        s.write(be32(1)+be32(21)+"Authentication failed");s.hangUp();
    },"VNC sign-in failed: Authentication failed");
    hostile("absurd size",[](Server &s){noSignIn(s);s.read(1);s.write(be16(20000)+be16(20000)+QByteArray(16,0)+be32(0));s.hangUp();},
            "unsupported screen size");
    hostile("outside",[&](Server &s){started(64,48)(s);s.write(update(1)+header(60,40,10,10,0));s.hangUp();},"outside the remote screen");
    hostile("copy from outside",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,10,10,1)+be16(60)+be16(40));s.hangUp();},
            "copied from outside");
    hostile("truncated",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,64,48,0)+QByteArray(100,'z'));},
            "closed the VNC connection");
    hostile("huge clipboard",[&](Server &s){started(64,48)(s);s.write(QByteArray(1,3)+QByteArray(3,0)+be32(2*1024*1024));s.hangUp();},
            "more than 1 MiB");
    hostile("unknown message",[&](Server &s){started(64,48)(s);s.write(QByteArray(1,77));s.hangUp();},"unsupported message");
    hostile("unknown encoding",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,8,8,7));s.hangUp();},"did not ask for");
    hostile("RRE count",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,4,4,2)+be32(1000)+pixel(0));s.hangUp();},
            "too many RRE");
    hostile("RRE outside",[&](Server &s){
        started(64,48)(s);s.write(update(1)+header(0,0,4,4,2)+be32(1)+pixel(0)+pixel(0)+be16(3)+be16(0)+be16(2)+be16(1));s.hangUp();
    },"outside its area");
    hostile("Hextile outside",[&](Server &s){
        started(64,48)(s);s.write(update(1)+header(0,0,16,16,5)+char(2|4|8)+pixel(0)+pixel(0)+char(1)+char(0xf0)+char(0x10));s.hangUp();
    },"outside its tile");
    hostile("huge pointer",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,4000,4000,-239));s.hangUp();},"oversized pointer");
#ifdef FLUX_VNC_ZLIB
    hostile("ZRLE bomb",[&](Server &s){
        started(64,48)(s);
        Deflater zip;
        const auto packed=zip.pack(QByteArray(1000000,0));
        s.write(update(1)+header(0,0,8,8,16)+be32(quint32(packed.size()))+packed);s.hangUp();
    },"expands beyond its area");
    hostile("ZRLE palette",[&](Server &s){
        started(64,48)(s);
        Deflater zip;
        const auto packed=zip.pack(QByteArray(1,3)+QByteArray(9,'\x10')+QByteArray(16,'\xff'));
        s.write(update(1)+header(0,0,8,8,16)+be32(quint32(packed.size()))+packed);s.hangUp();
    },"palette");
    hostile("ZRLE garbage",[&](Server &s){started(64,48)(s);s.write(update(1)+header(0,0,8,8,16)+be32(8)+"notzlib!");s.hangUp();},
            "damaged ZRLE data");
#endif
}

// Which security type the viewer picks from what a server offers.
void preferences() {
    const auto picks=[](const QString &name,const QByteArray &types,const QList<quint32> &subtypes,quint32 want){
        attempt(name,[=](Server &s){
            version(s);
            s.write(char(types.size())+types);
            const auto first=s.read(1);
            if (subtypes.isEmpty()) {s.expect(first==QByteArray(1,char(want)),QString("picks %1").arg(want));return;}
            s.expect(first==QByteArray(1,19),"VeNCrypt first");
            s.write(QByteArray("\0\2",2));
            s.read(2);
            QByteArray list=QByteArray(1,0)+char(subtypes.size());
            for (const auto type:subtypes) list+=be32(type);
            s.write(list);
            s.expect(s.read(4)==be32(want),QString("picks %1").arg(want));
        });
    };
    picks("a verified identity first",QByteArray("\x01\x02\x1e\x05\x13",5),{Plain,TlsPlain,TlsVnc,TlsNone,X509Vnc,X509Plain,X509None,1,2,5,129},X509None);
    picks("X509 with an account",QByteArray(1,19),{X509Vnc,TlsNone,X509Plain},X509Plain);
    picks("RSA-AES over anonymous TLS",QByteArray(1,19),{TlsNone,2,129,5},129);
    picks("anonymous TLS keeps account passwords out",QByteArray(1,19),{TlsPlain,TlsVnc,2},TlsVnc);
    picks("no sign-in where none is needed",QByteArray("\x02\x1e\x01",3),{},1);
    picks("an RSA-AES sign-in over the VNC password",QByteArray("\x02\x06",2),{},6);
}

// Each VeNCrypt TLS subtype through to a picture, with certificates that the
// system vouches for, that the user trusts, and that nobody should.
void encryptedSessions(const Identity &named,const Identity &elsewhere,const Identity &self,const Identity &other) {
    std::mt19937 rng(11);
    using P=VncSession::Protection;
    const auto tls=[&rng](quint32 subtype,const QSslConfiguration &config,Auth auth,int w=40,int h=30){
        return [&rng,subtype,config,auth,w,h](Server &s){
            s.expect(vencrypt(s,{subtype})==subtype,QString("subtype %1 chosen").arg(subtype));
            s.write(QByteArray(1,1));
            if (!s.secure(config)) {s.expect(false,"the TLS handshake");return;}
            afterSecurity(s,auth,rng,w,h);
        };
    };
    const auto print=[](const Identity &id){return id.certificate.digest(QCryptographicHash::Sha256);};
    auto o=attempt("X509None",tls(X509None,certified(named),Auth::None));
    check(o.ready && !o.trustPrompts && o.protection==P::Verified && o.security.endsWith("verified certificate"),
          "X509None with a certificate the system trusts: "+o.security);
    o=attempt("X509Vnc",tls(X509Vnc,certified(self),Auth::Vnc));
    check(o.ready && o.trustPrompts==1 && o.fingerprint==print(self),"X509Vnc asks before trusting a self-signed certificate");
    check(o.details.contains("Self-signed desk") && o.details.contains(QString::fromLatin1(print(self).toHex(':').toUpper().left(47))),
          "the question shows the certificate's name and fingerprint: "+o.details);
    check(o.protection==P::Verified && o.security.endsWith("certificate you trusted"),"a certificate the user trusted: "+o.security);
    o=attempt("X509Plain",tls(X509Plain,certified(self),Auth::Plain),[&](VncSession &v,Outcome &){v.setPinned(print(self));},"tilak","pa55 wörd");
    check(o.ready && !o.trustPrompts && o.askedUser && o.protection==P::Verified,"X509Plain with the pinned certificate asks nothing more");
    o=attempt("certificate for another name",tls(X509None,certified(elsewhere),Auth::None));
    check(o.ready && o.trustPrompts==1 && o.details.contains("host name",Qt::CaseInsensitive),"a certificate for another name: "+o.details);
    o=attempt("TLSNone",tls(TlsNone,anonymous(),Auth::None));
    check(o.ready && !o.trustPrompts && o.protection==P::Encrypted && o.security=="TLS 1.2 · identity not verified","TLSNone: "+o.security);
    o=attempt("TLSVnc",tls(TlsVnc,anonymous(),Auth::Vnc));
    check(o.ready && o.protection==P::Encrypted && o.prompts==1,"TLSVnc");
    o=attempt("TLSPlain",tls(TlsPlain,anonymous("ADH-AES256-GCM-SHA384:@SECLEVEL=0"),Auth::Plain),{},"tilak","pa55 wörd");
    check(o.ready && o.protection==P::Encrypted && o.askedUser,"TLSPlain over 2048-bit Diffie-Hellman");
    // Refused identities: the viewer stops before any sign-in.
    const auto refused=[](quint32 subtype,const QSslConfiguration &config){
        return [subtype,config](Server &s){
            s.expect(vencrypt(s,{subtype})==subtype,"subtype chosen");
            s.write(QByteArray(1,1));
            if (s.secure(config) && subtype==X509Vnc) s.write(QByteArray(16,'c'));
            s.expect(s.read(1,3000).isEmpty(),"nothing after a refused certificate");
        };
    };
    o=attempt("pin mismatch",refused(X509Vnc,certified(other)),[&](VncSession &v,Outcome &){v.setPinned(print(self));});
    check(o.changed && !o.trustPrompts && o.reason.contains("different certificate"),"another certificate than the pinned one: "+o.reason);
    o=attempt("declined certificate",refused(X509None,certified(self)),[](VncSession &,Outcome &o){o.trustAnswer=false;});
    check(o.trustPrompts==1 && !o.changed && o.reason.contains("did not trust"),"declining the certificate: "+o.reason);
    // More than the socket keeps at once arrives in several reads.
    o=attempt("a large picture over TLS",tls(TlsNone,anonymous(),Auth::None,800,600));
    check(o.ready && o.frames.size()==1,"a picture larger than the read buffer, inside TLS");
}

// Broken or hostile VeNCrypt negotiation ends the session before any sign-in.
void hostileVeNCrypt() {
    const auto chosen=[](Server &s){version(s);s.write(QByteArray(1,1)+char(19));s.read(1);};
    const auto agreed=[chosen](Server &s){chosen(s);s.write(QByteArray("\0\2",2));s.read(2);};
    const auto offered=[agreed](Server &s,quint32 subtype){agreed(s);s.write(QByteArray(1,0)+char(1)+be32(subtype));s.read(4);};
    hostile("VeNCrypt 0.1",[&](Server &s){
        chosen(s);s.write(QByteArray("\0\1",2));
        s.expect(s.read(2)==QByteArray(2,0),"version 0.0 for VeNCrypt 0.1");s.hangUp();
    },"old VeNCrypt version");
    hostile("VeNCrypt version refused",[&](Server &s){agreed(s);s.write(QByteArray(1,char(0xff)));s.hangUp();},"did not accept VeNCrypt 0.2");
    hostile("no subtypes",[&](Server &s){agreed(s);s.write(QByteArray(2,0));s.hangUp();},"invalid list of VeNCrypt methods");
    hostile("too many subtypes",[&](Server &s){agreed(s);s.write(QByteArray(1,0)+char(65)+QByteArray(65*4,'\x01'));s.hangUp();},
            "invalid list of VeNCrypt methods");
    hostile("truncated subtypes",[&](Server &s){agreed(s);s.write(QByteArray(1,0)+char(3)+be32(X509Vnc));s.hangUp();},"closed the VNC connection");
    hostile("Plain only",[&](Server &s){agreed(s);s.write(QByteArray(1,0)+char(2)+be32(Plain)+be32(19));s.hangUp();},"without encryption");
    hostile("unknown subtypes",[&](Server &s){agreed(s);s.write(QByteArray(1,0)+char(3)+be32(263)+be32(264)+be32(0xffffffffu));s.hangUp();},
            "does not support");
    hostile("TLS refused",[&](Server &s){offered(s,X509Vnc);s.write(QByteArray(1,0));s.hangUp();},"could not start TLS");
    hostile("odd TLS answer",[&](Server &s){offered(s,X509Vnc);s.write(QByteArray(1,2));s.hangUp();},"invalid answer before TLS");
    hostile("TLS stripped",[&](Server &s){
        offered(s,X509Vnc);
        s.write(QByteArray(1,1));
        s.expect(s.read(1)==QByteArray(1,0x16),"a TLS handshake rather than a sign-in");
        s.write(QByteArray(16,'c')+be32(0));
        s.hangUp();
    },"encrypted VNC connection failed");
    // Data sent with the answer would otherwise pass as part of the encrypted stream.
    Server early([&](Server &s){offered(s,TlsVnc);s.write(QByteArray(1,1)+QByteArray(16,'c'));s.hangUp();});
    early.start();
    waitFor([&]{return early.port.load()!=0 || early.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o,{},"secret12");
    session.open("127.0.0.1",early.port);
    check(waitFor([&]{return o.closed;}),"data before TLS: the session ends");
    check(o.reason.contains("unexpected data before TLS") || o.reason.contains("encrypted VNC connection failed"),"data before TLS: "+o.reason);
    check(!o.prompts,"data before TLS: no sign-in");
    finished(early);
}

// Anonymous TLS with a 1024-bit group is refused. Qt cannot serve such a
// group, so OpenSSL's test server does, behind a scripted VeNCrypt negotiation.
void weakKeyExchange() {
    const auto openssl=QStandardPaths::findExecutable("openssl");
    QProcess probe;
    if (!openssl.isEmpty()) {probe.start(openssl,{"version"});probe.waitForFinished(5000);}
    if (openssl.isEmpty() || !probe.readAllStandardOutput().startsWith("OpenSSL 3")) {
        printf("Skipped the weak key exchange check: no OpenSSL 3 command line tool.\n");
        return;
    }
    QTemporaryDir dir;
    QFile group(dir.filePath("weak.pem"));
    group.open(QIODevice::WriteOnly);
    group.write(groupOf(QByteArray::fromHex(oakley)));
    group.close();
    QTcpServer spare;
    spare.listen(QHostAddress::LocalHost,0);
    const quint16 port=spare.serverPort();
    spare.close();
    QProcess tls;
    // A runner has no interactive console. Use the noninteractive server
    // so the Windows CLI never polls the parent's stdin during the handshake.
    tls.setStandardInputFile(QProcess::nullDevice());
    tls.start(openssl,{"s_server","-accept","127.0.0.1:"+QString::number(port),"-nocert","-tls1_2","-cipher","ADH-AES256-GCM-SHA384:@SECLEVEL=0",
                       "-dhparam",group.fileName(),"-naccept","1","-www","-state"});
    QByteArray said;
    check(waitFor([&]{said+=tls.readAllStandardOutput();return said.contains("ACCEPT");},10000),"OpenSSL's test server starts");
    Server relay([port](Server &s){
        version(s);s.write(QByteArray(1,1)+char(19));s.read(1);
        s.write(QByteArray("\0\2",2));s.read(2);
        s.write(QByteArray(1,0)+char(1)+be32(TlsNone));
        s.expect(s.read(4)==be32(TlsNone),"TLSNone chosen");
        s.write(QByteArray(1,1));
        QTcpSocket up;
        up.connectToHost(QHostAddress::LocalHost,port);
        if (!up.waitForConnected(5000)) {s.expect(false,"a connection to OpenSSL's test server");return;}
        // Service both directions together. Repeated short blocking reads
        // can miss a notification on Windows or stall the opposite direction.
        QEventLoop loop;
        auto forward=[&](QTcpSocket *from,QTcpSocket *to) {
            auto copy=[from,to]{
                if (from->bytesAvailable()) to->write(from->readAll());
            };
            QObject::connect(from,&QTcpSocket::readyRead,&loop,copy);
            QObject::connect(from,&QTcpSocket::disconnected,&loop,&QEventLoop::quit);
            copy();
        };
        forward(s.s,&up);
        forward(&up,s.s);
        QTimer::singleShot(15000,&loop,&QEventLoop::quit);
        loop.exec();
    });
    relay.start();
    waitFor([&]{return relay.port.load()!=0 || relay.done.load();});
    VncSession session;
    Outcome o;
    watch(session,o,{},"secret12");
    session.open("127.0.0.1",relay.port);
    check(waitFor([&]{return o.closed;},20000),"weak key exchange: the session ends");
    if (!o.reason.contains("weak key exchange (1024-bit"))
        fprintf(stderr,"OpenSSL test server (%s): %s\n",qPrintable(openssl),tls.readAllStandardError().constData());
    check(o.reason.contains("weak key exchange (1024-bit"),"weak key exchange: "+o.reason);
    finished(relay);
    report(relay,"weak key exchange");
    tls.kill();tls.waitForFinished(2000);
}

// Against TigerVNC's own server library when FLUX_VNC_TIGER names a small
// server built from it, and skipped otherwise. Plain sign-ins are left out:
// TigerVNC checks them with PAM, which macOS does not have.
void tigervnc(const Identity &named,const Identity &self) {
    const auto harness=qEnvironmentVariable("FLUX_VNC_TIGER");
    if (harness.isEmpty()) return;
    QTemporaryDir dir;
    const auto save=[&dir](const char *name,const QByteArray &data){
        QFile file(dir.filePath(name));
        file.open(QIODevice::WriteOnly);file.write(data);
        return file.fileName();
    };
    Pkey rsa(EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",size_t(2048)),&EVP_PKEY_free);
    std::unique_ptr<BIO,decltype(&BIO_free)> pem(BIO_new(BIO_s_mem()),&BIO_free);
    PEM_write_bio_PrivateKey(pem.get(),rsa.get(),nullptr,nullptr,0,nullptr,nullptr);
    const auto rsaKey="-RSAKey="+save("rsa.pem",memory(pem.get()));
    const QStringList named509{"-X509Cert="+save("named.pem",named.certificate.toPem()),"-X509Key="+save("named.key",named.key.toPem())};
    const QStringList self509{"-X509Cert="+save("self.pem",self.certificate.toPem()),"-X509Key="+save("self.key",self.key.toPem())};
    using P=VncSession::Protection;
    struct Case {QString types;QStringList extra;P want;int trust;QString security;};
    const QList<Case> cases{
        {"TLSVnc,VncAuth",{},P::Encrypted,0,"TLS 1.2 · identity not verified"},{"TLSNone",{},P::Encrypted,0,"TLS 1.2 · identity not verified"},
        {"X509None",named509,P::Verified,0,"TLS 1.3 · verified certificate"},{"X509Vnc",self509,P::Verified,1,"TLS 1.3 · certificate you trusted"},
        {"RA2",{rsaKey},P::Verified,1,"RSA-AES · key you trusted"},{"RA2_256",{rsaKey},P::Verified,1,"RSA-AES-256 · key you trusted"},
        {"RA2ne",{rsaKey},P::None,1,"RSA-AES · only the sign-in is encrypted"},{"VncAuth",{},P::None,0,""}};
    for (const auto &c:cases) {
        QTcpServer spare;
        spare.listen(QHostAddress::LocalHost,0);
        const quint16 port=spare.serverPort();
        spare.close();
        QProcess server;
        server.setProcessChannelMode(QProcess::MergedChannels);
        server.start(harness,QStringList{"-Port="+QString::number(port),"-TestPassword=secret12","-SecurityTypes="+c.types}+c.extra);
        QByteArray log;
        check(waitFor([&]{log+=server.readAll();return log.contains("listening");},10000),"TigerVNC "+c.types+": the server starts");
        VncSession session;
        Outcome o;
        watch(session,o,{},"secret12");
        session.open("127.0.0.1",port);
        check(waitFor([&]{return !o.frames.isEmpty() || o.closed;}),"TigerVNC "+c.types+": a picture or an end");
        // The harness paints red across, green down and an XOR pattern in blue.
        const auto at=[](int x,int y){return qRgb(x*255/319,y*255/199,(x^y)&255);};
        const QImage frame=o.frames.value(0);
        bool same=frame.size()==QSize(320,200);
        for (int y=0;same && y<200;y+=7) for (int x=0;x<320;x+=5) if (frame.pixel(x,y)!=at(x,y)) {same=false;break;}
        check(o.ready && same,"TigerVNC "+c.types+": the picture arrives intact"+(o.closed?": "+o.reason:QString()));
        check(session.protection()==c.want && o.trustPrompts==c.trust && session.security()==c.security,
              "TigerVNC "+c.types+": "+session.security());
        session.close();
        if (!server.waitForFinished(5000)) server.kill();
        log+=server.readAll();
        if (!o.ready) fprintf(stderr,"%s\n",log.constData());
    }
    printf("Checked %lld configurations of TigerVNC's server.\n",qlonglong(cases.size()));
}

// What a computer offered before is the least it may offer now, and nothing
// falls back to plain text without the user's consent.
void downgrades(const Identity &self) {
    std::mt19937 rng(13);
    using P=VncSession::Protection;
    const auto least=[](P level){return [level](VncSession &v,Outcome &){v.setMinimum(level);};};
    auto o=attempt("downgrade to plain text",[](Server &s){
        version(s);s.write(QByteArray(1,2)+char(1)+char(2));
        s.expect(s.read(1,3000).isEmpty(),"no choice is sent");
    },least(P::Encrypted));
    check(o.changed && o.reason.contains("now offers none"),"no fallback once encryption was used: "+o.reason);
    o=attempt("downgrade to anonymous TLS",[](Server &s){s.expect(!vencrypt(s,{TlsVnc,TlsNone,2}),"no subtype is chosen");},least(P::Verified));
    check(o.changed && o.reason.contains("cannot prove"),"no anonymous TLS once an identity was verified: "+o.reason);
    o=attempt("unknown certificate after a verified one",[&self](Server &s){
        s.expect(vencrypt(s,{X509None})==X509None,"X509None chosen");
        s.write(QByteArray(1,1));
        s.secure(certified(self));
        s.expect(s.read(1,3000).isEmpty(),"nothing after the refused certificate");
    },least(P::Verified));
    check(o.changed && !o.trustPrompts && o.reason.contains("valid certificate before"),"no question once a certificate was verified: "+o.reason);
    o=attempt("RFB 3.3 after encryption",[](Server &s){
        version(s,"RFB 003.003\n","RFB 003.003\n");
        s.write(be32(2)+QByteArray(16,'c'));
        s.expect(s.read(16,3000).isEmpty(),"no answer to the challenge");
    },least(P::Encrypted));
    check(o.changed && !o.prompts,"RFB 3.3 cannot meet a recorded encryption: "+o.reason);
    o=attempt("declined plain text",[](Server &s){
        version(s);s.write(QByteArray(1,1)+char(2));
        s.expect(s.read(1,3000).isEmpty(),"nothing is chosen before consent");
    },[](VncSession &v,Outcome &o){v.setConfirmUnencrypted(true);o.consentAnswer=false;});
    check(o.consentPrompts==1 && !o.changed && o.reason.contains("Cancelled"),"declining an unencrypted sign-in: "+o.reason);
    o=attempt("plain text inside VeNCrypt",[&rng](Server &s){
        s.expect(vencrypt(s,{Plain,2})==2,"the VNC password inside VeNCrypt");
        afterSecurity(s,Auth::Vnc,rng);
    },[](VncSession &v,Outcome &){v.setConfirmUnencrypted(true);});
    check(o.consentPrompts==1 && o.ready && o.protection==P::None && o.security.isEmpty(),"an unencrypted sign-in after consent");
    // A server that refuses the chosen subtype gets no second, weaker attempt.
    o=attempt("refused subtype",[](Server &s){
        s.expect(vencrypt(s,{X509Vnc,2},QByteArray("\x13\x02",2))==X509Vnc,"X509Vnc chosen");
        s.write(QByteArray(1,0));
        s.expect(s.read(1,3000).isEmpty(),"no other subtype follows");
    });
    check(o.reason.contains("could not start TLS") && !o.prompts,"a refused subtype ends the session: "+o.reason);
}

// TigerVNC's RSA-AES: trust on first use, a pinned key, the 256-bit variant,
// encryption of the sign-in only, and tampering.
void rsaAes() {
    std::mt19937 rng(17);
    using P=VncSession::Protection;
    const auto offer=[](Server &s,int type){version(s);s.write(QByteArray(1,2)+char(2)+char(type));s.expect(s.read(1)==QByteArray(1,char(type)),"RSA-AES chosen");};
    QByteArray presented;
    auto o=attempt("RA2",[&](Server &s){
        offer(s,5);
        presented=rsaServer(s,{});
        if (presented.isEmpty()) return;
        // A picture of 10 KiB crosses several frames.
        afterSecurity(s,Auth::None,rng,64,40);
    },{},"tilak","pa55 wörd");
    check(o.ready && o.trustPrompts==1 && o.askedUser && o.fingerprint==sha256(presented),"RA2 asks before trusting the server's key");
    check(o.details.contains("2048 bits") && o.protection==P::Verified && o.security=="RSA-AES · key you trusted","RA2: "+o.security);
    Pkey key(EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",size_t(3072)),&EVP_PKEY_free);
    const auto pinned=sha256(rsaBlob(key.get(),3072));
    o=attempt("RA2_256",[&](Server &s){
        offer(s,129);
        RsaScript r;r.wide=true;r.subtype=2;r.key=key.get();r.bits=3072;r.password="secret12";
        if (!rsaServer(s,r).isEmpty()) afterSecurity(s,Auth::None,rng);
    },[&](VncSession &v,Outcome &){v.setPinned(pinned);});
    check(o.ready && !o.trustPrompts && !o.askedUser && o.security=="RSA-AES-256 · key you trusted","RA2_256 with a pinned 3072-bit key: "+o.security);
    o=attempt("RA2ne",[&](Server &s){
        offer(s,6);
        RsaScript r;r.whole=false;
        if (!rsaServer(s,r).isEmpty()) afterSecurity(s,Auth::None,rng);
    },{},"tilak","pa55 wörd");
    check(o.ready && o.trustPrompts==1 && o.protection==P::None && o.security.contains("only the sign-in"),"RA2ne encrypts the sign-in only: "+o.security);
    o=attempt("RA2 key changed",[&](Server &s){offer(s,5);s.expect(rsaServer(s,{}).isEmpty(),"no key exchange after a changed key");},
              [&](VncSession &v,Outcome &){v.setPinned(pinned);});
    check(o.changed && !o.trustPrompts && o.reason.contains("different key"),"another RSA key than the pinned one: "+o.reason);
    o=attempt("RA2 hash",[&](Server &s){offer(s,5);RsaScript r;r.badHash=true;s.expect(rsaServer(s,r).isEmpty(),"no sign-in after a wrong hash");});
    check(o.reason.contains("did not verify") && !o.prompts,"RA2 rejects a wrong hash: "+o.reason);
    o=attempt("RA2 tampered",[&](Server &s){offer(s,5);RsaScript r;r.tamper=true;s.expect(rsaServer(s,r).isEmpty(),"no sign-in after a forged frame");});
    check(o.reason.contains("damaged or forged") && !o.prompts,"RA2 rejects a changed frame: "+o.reason);
    hostile("RA2 short key",[&](Server &s){offer(s,5);RsaScript r;r.bits=1024;rsaServer(s,r);},"1024 bits");
    hostile("RA2 even modulus",[&](Server &s){offer(s,5);RsaScript r;r.evenModulus=true;rsaServer(s,r);},"invalid RSA key");
}

// The server owes nothing while a question waits for the person. One that
// keeps sending is refused at once, before it fills the memory.
void questions() {
    const QString why="should wait for your answer";
    // The server starts once the question is on screen.
    std::atomic<bool> asked{false};
    const auto shown=[&asked](Server &s){
        for (int i=0;i<1000 && !asked;++i) QThread::msleep(10);
        s.expect(asked,"the question is shown");
        flood(s);
    };
    const auto held=[&asked](VncSession &v,Outcome &o){
        asked=false;o.hold=true;
        QObject::connect(&v,&VncSession::unencrypted,&v,[&asked]{asked=true;});
        QObject::connect(&v,&VncSession::needsCredentials,&v,[&asked]{asked=true;});
        QObject::connect(&v,&VncSession::untrusted,&v,[&asked]{asked=true;});
    };
    auto o=attempt("flood during the password question",[&](Server &s){
        version(s);s.write(QByteArray(1,1)+char(2));
        s.expect(s.read(1)==QByteArray(1,2),"the VNC password chosen");
        s.write(QByteArray(16,'c'));
        shown(s);
    },held);
    check(o.prompts==1 && o.reason.contains(why),"a flood during the password question: "+o.reason);
    o=attempt("flood during the question about encryption",[&](Server &s){version(s);s.write(QByteArray(1,1)+char(2));shown(s);},
              [&](VncSession &v,Outcome &o){held(v,o);v.setConfirmUnencrypted(true);});
    check(o.consentPrompts==1 && !o.prompts && o.reason.contains(why),"a flood during the question about encryption: "+o.reason);
    Pkey key(EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",size_t(2048)),&EVP_PKEY_free);
    o=attempt("flood during the question about a key",[&](Server &s){
        version(s);s.write(QByteArray(1,1)+char(5));
        s.expect(s.read(1)==QByteArray(1,5),"RA2 chosen");
        s.write(rsaBlob(key.get(),2048));
        shown(s);
    },held);
    check(o.trustPrompts==1 && !o.prompts && o.reason.contains(why),"a flood during the question about a key: "+o.reason);
    // Encrypted frames count once opened. The flood follows the request for the sign-in at once.
    const auto trusted=sha256(rsaBlob(key.get(),2048));
    o=attempt("flood inside RSA-AES during the sign-in",[&](Server &s){
        version(s);s.write(QByteArray(1,1)+char(5));s.read(1);
        RsaScript r;r.key=key.get();r.flood=true;
        rsaServer(s,r);
    },[&](VncSession &v,Outcome &o){held(v,o);v.setPinned(trusted);});
    check(!o.trustPrompts && o.prompts<=1 && o.reason.contains(why),"a flood inside RSA-AES during the sign-in: "+o.reason);
}

// A few bytes can ask for a great deal of drawing: a copy of the whole screen
// takes 16, an RRE piece 12. One update may draw its screen a few times over,
// and updates that arrive together are drawn one per turn of the event loop.
void drawing() {
    const auto started=[](int w,int h){return [w,h](Server &s){noSignIn(s);init(s,w,h);};};
    const QString why="draws its screen over many times";
    hostile("RRE pieces over the whole screen",[&](Server &s){
        started(512,512)(s);
        QByteArray u=update(1)+header(0,0,512,512,2)+be32(64)+pixel(0);
        for (int i=0;i<64;++i) u+=pixel(0xff000000u|quint32(i))+be16(0)+be16(0)+be16(512)+be16(512);
        s.write(u);s.hangUp();
    },why);
    hostile("copies of the whole screen",[&](Server &s){
        started(512,512)(s);
        QByteArray u=update(64);
        for (int i=0;i<64;++i) u+=header(0,0,512,512,1)+be16(0)+be16(0);
        s.write(u);s.hangUp();
    },why);
    hostile("Hextile pieces over every tile",[&](Server &s){
        started(256,256)(s);
        QByteArray u=update(1)+header(0,0,256,256,5);
        for (int t=0;t<256;++t) {
            u+=QByteArray(1,char(8|16))+char(255);
            for (int i=0;i<255;++i) u+=pixel(0xff00ff00u)+char(0)+char(0xff);
        }
        s.write(u);s.hangUp();
    },why);
    hostile("one size change after another",[&](Server &s){
        started(64,48)(s);
        QByteArray u=update(64);
        for (int i=0;i<64;++i) u+=header(0,0,1024,1024,-223);
        s.write(u);s.hangUp();
    },why);
    hostile("a screen larger than 8K",[](Server &s){noSignIn(s);s.read(1);s.write(be16(8192)+be16(8192)+QByteArray(16,0)+be32(0));s.hangUp();},
            "unsupported screen size");
    int frames=0;
    bool between=true,ran=false;
    auto o=attempt("updates in one piece",[](Server &s){
        noSignIn(s);init(s,64,48);
        auto expected=black(64,48);
        QByteArray burst;
        for (int i=1;i<=3;++i) {
            const QRgb c=0xff000000u|quint32(i*0x302010);
            burst+=update(1)+header(0,0,64,48,2)+be32(0)+pixel(c);
            paint(expected,0,0,64,48,c);
            s.stage(expected);
        }
        s.write(burst);
        for (;;) {
            const auto m=s.next();
            if (m.type<0) {s.expect(false,"the viewer's last message");return;}
            if (m.type==6) break;
        }
    },[&](VncSession &v,Outcome &){
        QObject::connect(&v,&VncSession::refreshed,&v,[&]{
            if (frames++) between=between && ran;
            ran=false;
            QMetaObject::invokeMethod(&v,[&ran]{ran=true;},Qt::QueuedConnection);
            if (frames==3) v.cutText("done");
        });
    });
    check(frames==3 && between,"updates that arrive in one piece are drawn one per turn of the event loop");
    // More than the socket keeps at once arrives in several reads.
    std::mt19937 rng(23);
    o=attempt("a large picture",[&rng](Server &s){
        noSignIn(s);init(s,1024,768);
        auto expected=black(1024,768);
        s.write(update(1)+rawRect(expected,0,0,1024,768,rng));
        s.stage(expected);
        s.request(true,1024,768);
    });
    check(o.ready && o.frames.size()==1,"a picture larger than the read buffer");
}

// Once the user trusted a computer's certificate or key, only security types
// that show one again are accepted. Someone in the middle would offer the
// others, and anonymous TLS or the older sign-ins would hand them the password.
void pinnedDowngrades() {
    const auto trusted=sha256("the key of an RA2ne server");
    const auto pinned=[trusted](VncSession &v,Outcome &){v.setPinned(trusted);v.setConfirmUnencrypted(true);};
    auto o=attempt("anonymous TLS instead of a trusted key",[](Server &s){
        s.expect(!vencrypt(s,{TlsPlain,TlsVnc,TlsNone}),"no subtype is chosen");
    },pinned);
    check(o.changed && !o.prompts && !o.consentPrompts && o.reason.contains("cannot prove"),"no anonymous TLS once a key was trusted: "+o.reason);
    o=attempt("the VNC password instead of a trusted key",[](Server &s){
        version(s);s.write(QByteArray(1,2)+char(1)+char(2));
        s.expect(s.read(1,3000).isEmpty(),"no type is chosen");
    },pinned);
    check(o.changed && !o.prompts && !o.consentPrompts && o.reason.contains("cannot prove"),"no older sign-in once a key was trusted: "+o.reason);
    o=attempt("RFB 3.3 instead of a trusted key",[](Server &s){
        version(s,"RFB 003.003\n","RFB 003.003\n");
        s.write(be32(2)+QByteArray(16,'c'));
        s.expect(s.read(16,3000).isEmpty(),"no answer to the challenge");
    },pinned);
    check(o.changed && !o.prompts && !o.consentPrompts,"RFB 3.3 cannot show a trusted key: "+o.reason);
    // RA2ne shows the key, so it wins over types that would rank higher.
    o=attempt("RA2ne before types that show nothing",[](Server &s){
        version(s);s.write(QByteArray(1,3)+char(1)+char(30)+char(6));
        s.expect(s.read(1)==QByteArray(1,6),"RA2ne chosen");
    },[trusted](VncSession &v,Outcome &){v.setPinned(trusted);});
    check(!o.changed && !o.prompts,"a trusted key picks RA2ne: "+o.reason);
}

// The window: picture, pointer, wheel and keys from Qt events, and watching only.
void window() {
    Server server([](Server &s){
        noSignIn(s);
        init(s,64,48);
        auto expected=black(64,48);
        paint(expected,0,0,32,48,0xffff0000u);paint(expected,32,0,32,48,0xff0000ffu);
        QByteArray raw=header(0,0,64,48,0);
        for (int y=0;y<48;++y) for (int x=0;x<64;++x) raw+=pixel(expected.pixel(x,y));
        s.write(update(1)+raw);
        int encodings=0;
        for (;;) {
            const auto m=s.next();
            if (m.type<0) {s.expect(false,"window input ended early");return;}
            if (m.type==3) continue;
            QMutexLocker hold(&s.lock);
            s.received<<m;
            if (m.type==2 && ++encodings==2) break;
        }
    });
    server.start();
    waitFor([&]{return server.port.load()!=0 || server.done.load();});
    VncWindow window("127.0.0.1",server.port);
    window.resize(420,300);window.show();
    bool drawn=false;
    QObject::connect(window.session(),&VncSession::refreshed,&window,[&]{drawn=true;});
    check(waitFor([&]{return drawn;}),"the window shows the remote screen");
    QApplication::processEvents();
    auto *view=window.view();
    const QImage shot=view->grab().toImage();
    const QPoint center(view->width()/2,view->height()/2);
    check(qRed(shot.pixel(center.x()-view->width()/8,center.y()))>200 && qBlue(shot.pixel(center.x()+view->width()/8,center.y()))>200,
          "the picture fits the window");
    QMouseEvent press(QEvent::MouseButtonPress,center,view->mapToGlobal(center),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,center,view->mapToGlobal(center),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(view,&press);QApplication::sendEvent(view,&release);
    QWheelEvent wheel(center,view->mapToGlobal(center),{},{0,-240},Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(view,&wheel);
    QKeyEvent down(QEvent::KeyPress,Qt::Key_X,Qt::NoModifier,"x"),up(QEvent::KeyRelease,Qt::Key_X,Qt::NoModifier,"x");
    QApplication::sendEvent(view,&down);QApplication::sendEvent(view,&up);
    QKeyEvent tab(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier,"\t");
    QApplication::sendEvent(view,&tab);
    window.setViewOnly(true);
    QApplication::sendEvent(view,&press);QApplication::sendEvent(view,&release);
    window.setViewOnly(false);
    check(finished(server),"window server finished");
    report(server,"window");
    QList<int> types;
    QList<QByteArray> bodies;
    {
        QMutexLocker hold(&server.lock);
        for (const auto &m:server.received) {types<<m.type;bodies<<m.body;}
    }
    // Press, release, two wheel steps down (pressed and released), x, Tab and its
    // release when watching starts, then the encodings without and with the pointer.
    check(types==QList<int>{5,5,5,5,5,5,4,4,4,4,2,2},"window events in order");
    if (types.size()==12) {
        const auto at=[&](int i){return QPoint(qFromBigEndian<quint16>(bodies[i].constData()+1),qFromBigEndian<quint16>(bodies[i].constData()+3));};
        check(quint8(bodies[0][0])==1 && quint8(bodies[1][0])==0 && (at(0)-QPoint(32,24)).manhattanLength()<=2,"a click in the middle");
        check(quint8(bodies[2][0])==16 && quint8(bodies[3][0])==0 && quint8(bodies[4][0])==16,"the wheel scrolls down");
        check(qFromBigEndian<quint32>(bodies[6].constData()+3)==0x78 && qFromBigEndian<quint32>(bodies[8].constData()+3)==0xff09
              && bodies[8][0] && !bodies[9][0],"x, and Tab released when watching starts");
        const auto cursor=[&](int i){
            for (int k=3;k+4<=bodies[i].size();k+=4) if (qint32(qFromBigEndian<quint32>(bodies[i].constData()+k))==-239) return true;
            return false;
        };
        check(!cursor(10) && cursor(11),"watching lets the server draw its pointer");
    }
}

// The window saves a certificate the user trusted, refuses another one for
// the same address, and forgets it only when asked.
void windowTrust(const Identity &self,const Identity &other) {
    std::mt19937 rng(19);
    // Presses a button of the next message box.
    const auto press=[](const QString &label){
        auto *timer=new QTimer;
        QObject::connect(timer,&QTimer::timeout,timer,[timer,label]{
            auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            for (auto *button:box->buttons()) if (button->text().remove('&')==label) {timer->deleteLater();button->click();return;}
        });
        timer->start(20);
    };
    Server first([&](Server &s){
        s.expect(vencrypt(s,{X509None})==X509None,"X509None chosen");
        s.write(QByteArray(1,1));
        s.expect(s.secure(certified(self)),"TLS with the window");
        afterSecurity(s,Auth::None,rng);
    });
    first.start();
    waitFor([&]{return first.port.load()!=0 || first.done.load();});
    const auto place=QString("127.0.0.1:%1").arg(first.port.load());
    press("Trust and connect");
    {
        VncWindow window("127.0.0.1",first.port);
        window.show();
        bool ended=false;
        int level=-1;
        // Saved once signed in, not only when the window closes properly.
        QObject::connect(window.session(),&VncSession::ready,&window,[&]{
            level=QSettings().value("vncSecurity").toMap().value(place).toMap().value("level",-1).toInt();
        });
        QObject::connect(window.session(),&VncSession::closed,&window,[&]{ended=true;});
        check(waitFor([&]{return ended;}),"the window's trusted session runs to its end");
        check(window.session()->protection()==VncSession::Protection::Verified,"the window's session is verified");
        check(level==2,QString("the window saves the protection once signed in: %1").arg(level));
    }
    check(finished(first),"the first window server finished");
    report(first,"window trust");
    const auto entry=QSettings().value("vncSecurity").toMap().value(place).toMap();
    check(entry.value("identity").toString()==QString::fromLatin1(self.certificate.digest(QCryptographicHash::Sha256).toHex())
          && entry.value("level").toInt()==2,"the trusted certificate and the protection are saved");
    Server second([&](Server &s){
        s.expect(vencrypt(s,{X509None})==X509None,"X509None chosen again");
        s.write(QByteArray(1,1));
        s.secure(certified(other));
        s.expect(s.read(1,3000).isEmpty(),"nothing after a changed certificate");
    });
    second.start();
    waitFor([&]{return second.port.load()!=0 || second.done.load();});
    // As if the same computer had been trusted at the second address.
    const auto again=QString("127.0.0.1:%1").arg(second.port.load());
    {
        QSettings prefs;
        auto all=prefs.value("vncSecurity").toMap();
        all.insert(again,entry);
        prefs.setValue("vncSecurity",all);
    }
    {
        VncWindow window("127.0.0.1",second.port);
        window.show();
        QString why;
        bool ended=false;
        QObject::connect(window.session(),&VncSession::closed,&window,[&](QString reason){ended=true;why=reason;});
        check(waitFor([&]{return ended;}),"a changed certificate ends the window's session");
        check(why.contains("different certificate"),"the window says why: "+why);
        QPushButton *forget=nullptr;
        for (auto *button:window.findChildren<QPushButton *>()) if (button->text()=="Forget saved identity") forget=button;
        check(forget && forget->isVisible(),"the window offers to forget the saved identity");
        if (forget) {press("Yes");forget->click();}
        const auto saved=QSettings().value("vncSecurity").toMap();
        check(!saved.contains(again) && saved.contains(place),"forgetting removes only that address");
    }
    check(finished(second),"the second window server finished");
    report(second,"window refusal");
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    if (QSslSocket::activeBackend()!="openssl" || !QSslSocket::supportsSsl()) {
        fprintf(stderr,"The VNC checks need Qt's OpenSSL backend.\n");
        return 1;
    }
    // Saved identities go to a folder of this run.
    QTemporaryDir temp;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("VncCheck");
    // An authority that only this run trusts, certificates from it, and certificates from nobody.
    const auto authority=identity("FluxDesk test authority",{},true);
    const auto named=identity("127.0.0.1","IP:127.0.0.1,DNS:localhost",false,&authority);
    const auto elsewhere=identity("vnc.example","DNS:vnc.example",false,&authority);
    const auto self=identity("Self-signed desk","IP:127.0.0.1"),other=identity("Other desk","IP:127.0.0.1");
    auto tls=QSslConfiguration::defaultConfiguration();
    tls.addCaCertificate(authority.certificate);
    QSslConfiguration::setDefaultConfiguration(tls);
    knownAnswers();
    everything();
#ifdef FLUX_VNC_ZLIB
    unicodeClipboard();windowClipboard();
#endif
    appleSignIn();
    olderVersions();
    hostileServers();
    preferences();
    encryptedSessions(named,elsewhere,self,other);
    hostileVeNCrypt();
    weakKeyExchange();
    downgrades(self);
    rsaAes();
    questions();
    drawing();
    pinnedDowngrades();
    window();
    windowTrust(self,other);
    tigervnc(named,self);
    if (failures) {
        fprintf(stderr,"%d of %d VNC checks failed\n",failures,checks);
        return 1;
    }
    printf("VNC viewer: %d checks passed%s\n",checks,
#ifdef FLUX_VNC_ZLIB
           " including ZRLE"
#else
           " without ZRLE"
#endif
    );
    return 0;
}
