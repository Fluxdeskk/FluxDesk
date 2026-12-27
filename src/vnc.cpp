#include "vnc.h"
#include "language.h"
#include "brandinfo.h"
#include "parts.h"
#include "clipboard.h"
#include "localclipboard.h"
#include "log.h"
#include "managed.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtEndian>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#ifdef FLUX_VNC_ZLIB
#include <zlib.h>
#endif
#include <algorithm>
#include <cstring>
#include <iterator>

namespace flux {
namespace {
// Security types of RFC 6143, Apple's Diffie-Hellman sign-in, TigerVNC's
// RSA-AES and the 32-bit subtypes of VeNCrypt.
enum Security : quint32 { NoAuth=1, VncAuth=2, Ra2=5, Ra2ne=6, VeNCrypt=19, AppleAuth=30, Ra256=129, Ra256ne=130,
                          Plain=256, TlsNone=257, TlsVnc=258, TlsPlain=259, X509None=260, X509Vnc=261, X509Plain=262 };
enum Encoding : qint32 { Raw=0, CopyRect=1, Rre=2, Hextile=5, Zrle=16, DesktopSize=-223, CursorShape=-239,
    ExtendedClipboard=qint32(0xc0a1e5ce) };
// The flags of an extended clipboard message, and the only format used here.
enum Cut : quint32 { CutText=1, CutCaps=1u<<24, CutRequest=1u<<25, CutPeek=1u<<26, CutNotify=1u<<27, CutProvide=1u<<28 };
// The viewer's preference, best last: no sign-in where none is needed, then
// encryption, then an identity that can be checked. Over anonymous TLS a VNC
// password is safer than an account password, which someone in the middle
// would receive as it is. VeNCrypt can hold any of them, so it ranks highest.
int rank(quint32 type) {
    static const quint32 order[]={VncAuth,Ra2ne,Ra256ne,AppleAuth,NoAuth,TlsPlain,TlsVnc,TlsNone,Ra2,Ra256,X509Vnc,X509Plain,X509None,VeNCrypt};
    for (int i=0;i<int(std::size(order));++i) if (order[i]==type) return i+1;
    return 0;
}
VncSession::Protection strength(quint32 type) {
    switch (type) {
    case X509None: case X509Vnc: case X509Plain: case Ra2: case Ra256: return VncSession::Protection::Verified;
    case TlsNone: case TlsVnc: case TlsPlain: return VncSession::Protection::Encrypted;
    default: return VncSession::Protection::None;
    }
}
bool usable(quint32 type) {
    // Anonymous key exchange needs OpenSSL, which FluxDesk requires anyway.
    if (type>=TlsNone && type<=TlsPlain) return QSslSocket::supportsSsl() && QSslSocket::activeBackend()=="openssl";
    if (type>=X509None && type<=X509Plain) return QSslSocket::supportsSsl();
    return rank(type)>0;
}
// Types that present a certificate or key, which can then be compared with
// the one the user trusted. RA2ne protects only the sign-in, but its key
// exchange proves the key all the same. VeNCrypt is judged by its subtypes.
bool provable(quint32 type) {
    return type==VeNCrypt || type==Ra2ne || type==Ra256ne || strength(type)==VncSession::Protection::Verified;
}
// An update draws each area about once, RRE and Hextile a background below
// their pieces, so this many times the screen is plenty.
constexpr int overdraw=4;
// Without a certificate OpenSSL allows anonymous key exchange only at
// security level 0, and TLS 1.3 has none. Forward secrecy and 128-bit
// ciphers stay required, and secured() checks the key exchange.
constexpr char anonymousCiphers[]="AECDH-AES256-SHA:AECDH-AES128-SHA:ADH-AES256-GCM-SHA384:ADH-AES128-GCM-SHA256:"
                                  "ADH-AES256-SHA256:ADH-AES128-SHA256:ADH-AES256-SHA:ADH-AES128-SHA:@SECLEVEL=0";
QString colons(const QByteArray &digest) {
    const auto text=QString::fromLatin1(digest.toHex(':').toUpper());
    return text.size()>48?text.left(47)+'\n'+text.mid(48):text;
}
// Certificate fields come from the server, so they are shortened and kept on one line.
QString field(const QStringList &values) {
    return values.isEmpty()?QString("(none)"):values.first().simplified().left(120);
}
constexpr int maxCursor=1024;
// Pixels arrive as 32-bit little-endian values: blue, green, red and an unused
// byte. ZRLE leaves out the unused byte.
QRgb pixel(const uchar *p) {return 0xff000000u|p[0]|uint(p[1])<<8|uint(p[2])<<16;}
// Single DES, as RFB uses it for its password challenge. OpenSSL 3 keeps DES
// in its legacy provider, which packages need not ship.
const quint8 initial[64]={58,50,42,34,26,18,10,2,60,52,44,36,28,20,12,4,62,54,46,38,30,22,14,6,64,56,48,40,32,24,16,8,
                          57,49,41,33,25,17,9,1,59,51,43,35,27,19,11,3,61,53,45,37,29,21,13,5,63,55,47,39,31,23,15,7};
const quint8 inverse[64]={40,8,48,16,56,24,64,32,39,7,47,15,55,23,63,31,38,6,46,14,54,22,62,30,37,5,45,13,53,21,61,29,
                          36,4,44,12,52,20,60,28,35,3,43,11,51,19,59,27,34,2,42,10,50,18,58,26,33,1,41,9,49,17,57,25};
const quint8 expansion[48]={32,1,2,3,4,5,4,5,6,7,8,9,8,9,10,11,12,13,12,13,14,15,16,17,
                            16,17,18,19,20,21,20,21,22,23,24,25,24,25,26,27,28,29,28,29,30,31,32,1};
const quint8 mixing[32]={16,7,20,21,29,12,28,17,1,15,23,26,5,18,31,10,2,8,24,14,32,27,3,9,19,13,30,6,22,11,4,25};
const quint8 firstChoice[56]={57,49,41,33,25,17,9,1,58,50,42,34,26,18,10,2,59,51,43,35,27,19,11,3,60,52,44,36,
                              63,55,47,39,31,23,15,7,62,54,46,38,30,22,14,6,61,53,45,37,29,21,13,5,28,20,12,4};
const quint8 secondChoice[48]={14,17,11,24,1,5,3,28,15,6,21,10,23,19,12,4,26,8,16,7,27,20,13,2,
                               41,52,31,37,47,55,30,40,51,45,33,48,44,49,39,56,34,53,46,42,50,36,29,32};
const quint8 shifts[16]={1,1,2,2,2,2,2,2,1,2,2,2,2,2,2,1};
const quint8 boxes[8][64]={
    {14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7,0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,
     4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0,15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13},
    {15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10,3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,
     0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15,13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9},
    {10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8,13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,
     13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7,1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12},
    {7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15,13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,
     10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4,3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14},
    {2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9,14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,
     4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14,11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3},
    {12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11,10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,
     9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6,4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13},
    {4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1,13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,
     1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2,6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12},
    {13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7,1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,
     7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8,2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}};
quint64 permute(quint64 in,const quint8 *table,int count,int width) {
    quint64 out=0;
    for (int i=0;i<count;++i) out=out<<1|(in>>(width-table[i])&1);
    return out;
}
using Number=std::unique_ptr<BIGNUM,decltype(&BN_clear_free)>;
Number number(const QByteArray &bytes={}) {
    return Number(bytes.isEmpty()?BN_new():BN_bin2bn(reinterpret_cast<const uchar *>(bytes.constData()),int(bytes.size()),nullptr),
                  &BN_clear_free);
}
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using KeyContext=std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)>;
// An RSA public key from the modulus and exponent that RSA-AES sends.
Key rsaKey(const BIGNUM *modulus,const BIGNUM *exponent) {
    std::unique_ptr<OSSL_PARAM_BLD,decltype(&OSSL_PARAM_BLD_free)> build(OSSL_PARAM_BLD_new(),&OSSL_PARAM_BLD_free);
    KeyContext context(EVP_PKEY_CTX_new_from_name(nullptr,"RSA",nullptr),&EVP_PKEY_CTX_free);
    if (!build || !context || !OSSL_PARAM_BLD_push_BN(build.get(),OSSL_PKEY_PARAM_RSA_N,modulus)
        || !OSSL_PARAM_BLD_push_BN(build.get(),OSSL_PKEY_PARAM_RSA_E,exponent)) return Key(nullptr,&EVP_PKEY_free);
    std::unique_ptr<OSSL_PARAM,decltype(&OSSL_PARAM_free)> params(OSSL_PARAM_BLD_to_param(build.get()),&OSSL_PARAM_free);
    EVP_PKEY *key=nullptr;
    if (!params || EVP_PKEY_fromdata_init(context.get())<=0 || EVP_PKEY_fromdata(context.get(),&key,EVP_PKEY_PUBLIC_KEY,params.get())<=0)
        return Key(nullptr,&EVP_PKEY_free);
    return Key(key,&EVP_PKEY_free);
}
// The public key as RSA-AES sends it: its length in bits, then modulus and
// exponent, each as long as the modulus.
QByteArray rsaPublic(EVP_PKEY *key,int bits) {
    BIGNUM *n=nullptr,*e=nullptr;
    const int size=(bits+7)/8;
    QByteArray out(4+2*size,0);
    qToBigEndian<quint32>(quint32(bits),out.data());
    auto *p=reinterpret_cast<uchar *>(out.data())+4;
    const bool ok=EVP_PKEY_get_bn_param(key,OSSL_PKEY_PARAM_RSA_N,&n)==1 && EVP_PKEY_get_bn_param(key,OSSL_PKEY_PARAM_RSA_E,&e)==1
        && BN_bn2binpad(n,p,size)==size && BN_bn2binpad(e,p+size,size)==size;
    BN_free(n);BN_free(e);
    return ok?out:QByteArray();
}
// RSA with PKCS #1 v1.5 padding, as RSA-AES uses it for the random numbers.
QByteArray rsaCrypt(EVP_PKEY *key,const QByteArray &in,bool encrypt) {
    KeyContext context(EVP_PKEY_CTX_new_from_pkey(nullptr,key,nullptr),&EVP_PKEY_CTX_free);
    const auto *from=reinterpret_cast<const uchar *>(in.constData());
    const auto run=[&](uchar *to,size_t *size){
        return encrypt?EVP_PKEY_encrypt(context.get(),to,size,from,size_t(in.size())):EVP_PKEY_decrypt(context.get(),to,size,from,size_t(in.size()));
    };
    size_t size=0;
    if (!context || (encrypt?EVP_PKEY_encrypt_init(context.get()):EVP_PKEY_decrypt_init(context.get()))<=0
        || EVP_PKEY_CTX_set_rsa_padding(context.get(),RSA_PKCS1_PADDING)<=0 || run(nullptr,&size)<=0) return {};
    QByteArray out(qsizetype(size),0);
    if (run(reinterpret_cast<uchar *>(out.data()),&size)<=0) return {};
    out.truncate(qsizetype(size));
    return out;
}
// AES-EAX (Bellare, Rogaway and Wagner) built from OpenSSL's CMAC and AES-CTR.
class Eax {
public:
    explicit Eax(const QByteArray &key) {
        const bool wide=key.size()==32;
        if (key.size()!=16 && !wide) return;
        EVP_MAC *cmac=EVP_MAC_fetch(nullptr,"CMAC",nullptr);
        mac.reset(cmac?EVP_MAC_CTX_new(cmac):nullptr);
        EVP_MAC_free(cmac);
        char cipher[16];
        qstrncpy(cipher,wide?"AES-256-CBC":"AES-128-CBC",sizeof cipher);
        const OSSL_PARAM params[]={OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER,cipher,0),OSSL_PARAM_construct_end()};
        const auto *k=reinterpret_cast<const uchar *>(key.constData());
        good=mac && ctr && EVP_MAC_init(mac.get(),k,size_t(key.size()),params)==1
            && EVP_EncryptInit_ex(ctr.get(),wide?EVP_aes_256_ctr():EVP_aes_128_ctr(),nullptr,k,nullptr)==1;
    }
    bool ok() const {return good;}
    // Writes the ciphertext and then the 16-byte tag to out.
    bool seal(const uchar *nonce,int nonceSize,const uchar *header,int headerSize,const uchar *data,qsizetype size,uchar *out) {
        uchar n[16],h[16],c[16];
        if (!good || !omac(0,nonce,nonceSize,n) || !omac(1,header,headerSize,h) || !crypt(n,data,size,out) || !omac(2,out,size,c)) return false;
        for (int i=0;i<16;++i) out[size+i]=uchar(n[i]^h[i]^c[i]);
        return true;
    }
    // Checks the tag that follows the ciphertext before decrypting it to out.
    bool open(const uchar *nonce,int nonceSize,const uchar *header,int headerSize,const uchar *data,qsizetype size,uchar *out) {
        uchar n[16],h[16],c[16],tag[16];
        if (!good || !omac(0,nonce,nonceSize,n) || !omac(1,header,headerSize,h) || !omac(2,data,size,c)) return false;
        for (int i=0;i<16;++i) tag[i]=uchar(n[i]^h[i]^c[i]);
        return CRYPTO_memcmp(tag,data+size,16)==0 && crypt(n,data,size,out);
    }
private:
    // CMAC of the value t as a whole block, followed by the data.
    bool omac(int t,const uchar *data,qsizetype size,uchar *out) {
        uchar block[16]={};
        block[15]=uchar(t);
        size_t written=0;
        return EVP_MAC_init(mac.get(),nullptr,0,nullptr)==1 && EVP_MAC_update(mac.get(),block,16)==1
            && (!size || EVP_MAC_update(mac.get(),data,size_t(size))==1) && EVP_MAC_final(mac.get(),out,&written,16)==1 && written==16;
    }
    bool crypt(const uchar *counter,const uchar *data,qsizetype size,uchar *out) {
        int written=0;
        return EVP_EncryptInit_ex(ctr.get(),nullptr,nullptr,nullptr,counter)==1
            && (!size || (EVP_EncryptUpdate(ctr.get(),out,&written,data,int(size))==1 && written==size));
    }
    std::unique_ptr<EVP_MAC_CTX,decltype(&EVP_MAC_CTX_free)> mac{nullptr,&EVP_MAC_CTX_free};
    std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)> ctr{EVP_CIPHER_CTX_new(),&EVP_CIPHER_CTX_free};
    bool good=false;
};
QByteArray be16(int v) {QByteArray b(2,0);qToBigEndian<quint16>(quint16(v),b.data());return b;}
// Names for the log, as TigerVNC and RFC 6143 call them.
QString securityName(quint32 type) {
    static const QHash<quint32,const char *> names{{NoAuth,"None"},{VncAuth,"VncAuth"},{Ra2,"RA2"},{Ra2ne,"RA2ne"},{VeNCrypt,"VeNCrypt"},
        {AppleAuth,"Apple DH"},{Ra256,"RA2_256"},{Ra256ne,"RA2ne_256"},{Plain,"Plain"},{TlsNone,"TLSNone"},{TlsVnc,"TLSVnc"},
        {TlsPlain,"TLSPlain"},{X509None,"X509None"},{X509Vnc,"X509Vnc"},{X509Plain,"X509Plain"}};
    const char *name=names.value(type);
    return name?QString::fromLatin1(name):QString::number(type);
}
QString encodingName(qint32 encoding) {
    static const QHash<qint32,const char *> names{{Raw,"Raw"},{CopyRect,"CopyRect"},{Rre,"RRE"},{Hextile,"Hextile"},{Zrle,"ZRLE"},
        {DesktopSize,"DesktopSize"},{CursorShape,"Cursor"},{ExtendedClipboard,"ExtendedClipboard"}};
    const char *name=names.value(encoding);
    return name?QString::fromLatin1(name):QString::number(encoding);
}
}
struct VncSession::Inflate {
#ifdef FLUX_VNC_ZLIB
    z_stream z{};
    bool started=false;
    QByteArray out;
    ~Inflate() {if (started) inflateEnd(&z);}
#endif
};
struct VncSession::Rsa {
    bool wide=false,whole=false,user=false;
    // Both public keys as sent, and the client's random number.
    QByteArray server,client,mine;
    Key serverKey{nullptr,&EVP_PKEY_free},clientKey{nullptr,&EVP_PKEY_free};
    ~Rsa() {OPENSSL_cleanse(mine.data(),size_t(mine.size()));}
    QByteArray hash(const QByteArray &first,const QByteArray &second) const {
        return QCryptographicHash::hash(first+second,wide?QCryptographicHash::Sha256:QCryptographicHash::Sha1);
    }
};
// One direction of RSA-AES. The nonce is a 16-byte little-endian count of frames.
struct VncSession::Frames {
    explicit Frames(const QByteArray &key) : eax(key) {}
    Eax eax;
    uchar counter[16]={};
    void next() {for (auto &c:counter) if (++c) break;}
};
VncSession::VncSession(QObject *parent) : QObject(parent),socket(new QSslSocket(this)),inflater(std::make_unique<Inflate>()) {
    handshake.setSingleShot(true);pace.setSingleShot(true);
    // Data that process() leaves for later waits in the operating system,
    // which then slows the server down, instead of in memory without limit.
    socket->setReadBufferSize(1<<20);
    connect(&handshake,&QTimer::timeout,this,[this]{
        close(tr("The computer did not finish the VNC handshake within %1 seconds.").arg(handshakeMs/1000.0));
    });
    connect(&pace,&QTimer::timeout,this,[this]{request(true);});
    // A key or a click must not wait until the message before it is confirmed.
    connect(socket,&QSslSocket::connected,this,[this]{socket->setSocketOption(QAbstractSocket::LowDelayOption,1);});
    connect(socket,&QSslSocket::readyRead,this,&VncSession::process);
    connect(socket,&QSslSocket::encrypted,this,&VncSession::secured);
    connect(socket,&QSslSocket::sslErrors,this,&VncSession::judge);
    // Read what is left before reporting the end, such as a reason for it.
    connect(socket,&QSslSocket::disconnected,this,[this]{process();close(tr("The computer closed the VNC connection."));});
    connect(socket,&QSslSocket::errorOccurred,this,[this](QAbstractSocket::SocketError error){
        process();
        close(error==QAbstractSocket::RemoteHostClosedError?tr("The computer closed the VNC connection."):
              error==QAbstractSocket::SslHandshakeFailedError?tr("The encrypted VNC connection failed: %1").arg(socket->errorString()):
                                                              tr("VNC connection failed: %1").arg(socket->errorString()));
    });
}
VncSession::~VncSession() {
    disconnect(socket,nullptr,this,nullptr);
    socket->abort();
}
void VncSession::open(const QString &host,quint16 port) {
    if (stage!=Stage::Idle) return;
    stage=Stage::Version;
    // Names the session in the log. The socket knows the port only once connected.
    setObjectName(host+':'+QString::number(port));
    handshake.start(handshakeMs);
    socket->connectToHost(host,port);
}
bool VncSession::live() const {return stage==Stage::Live;}
void VncSession::close(const QString &reason) {
    if (stage==Stage::Closed) return;
    // Every end passes here once. Only a disconnect from this side comes without a reason.
    if (reason.isEmpty()) qCInfo(lcRemote).noquote()<<QString("Disconnected from VNC server %1.").arg(objectName());
    else {
        QString detail;
        if (stage==Stage::Live && current.active)
            detail=tr(" The update held a %1 rectangle of %2 × %3 at %4,%5 on a %6 × %7 screen.").arg(encodingName(current.encoding))
                .arg(current.w).arg(current.h).arg(current.x).arg(current.y).arg(screen.width()).arg(screen.height());
        // Both fingerprints tell a replaced certificate from an intercepted connection.
        if (changed && !identity.isEmpty())
            detail+=tr(" Presented SHA-256 %1, trusted %2.").arg(QString::fromLatin1(identity.toHex()),
                                                                   pin.isEmpty()?QString("none"):QString::fromLatin1(pin.toHex()));
        qCWarning(lcRemote).noquote()<<QString("VNC connection to %1 ended %2: %3%4").arg(objectName(),
            stage==Stage::Live?"during the session":stage==Stage::Version?"while connecting":"during the handshake",reason,detail);
    }
    stage=Stage::Closed;
    handshake.stop();pace.stop();
    challenge.fill(0);challenge.clear();dh={};
    rsa.reset();sealer.reset();opener.reset();sealed.clear();doubts.clear();
    rects=0;
    if (!busy) {input.clear();at=0;}
    disconnect(socket,nullptr,this,nullptr);
    socket->abort();
    emit closed(reason);
}
bool VncSession::fail(const QString &reason) {
    close(reason);
    return false;
}
// Ends a session whose computer no longer matches what was recorded about it.
bool VncSession::refuse(const QString &reason) {
    changed=true;
    return fail(tr("%1 Someone may be intercepting the connection. FluxDesk did not sign in.").arg(reason));
}
void VncSession::send(const QByteArray &data) {
    if (stage==Stage::Closed) return;
    if (!sealer) {socket->write(data);return;}
    // RSA-AES frames hold at most 8 KiB, as TigerVNC writes them.
    for (qsizetype k=0;k<data.size();k+=8192) {
        const qsizetype n=std::min<qsizetype>(8192,data.size()-k);
        QByteArray frame=be16(int(n))+QByteArray(n+16,0);
        auto *f=reinterpret_cast<uchar *>(frame.data());
        if (!sealer->eax.seal(sealer->counter,16,f,2,reinterpret_cast<const uchar *>(data.constData())+k,n,f+2)) {
            fail(tr("Could not encrypt for RSA-AES."));return;
        }
        sealer->next();
        socket->write(frame);
    }
}
// Adds data from the network to the input, opening RSA-AES frames first.
bool VncSession::receive(const QByteArray &data) {
    if (!opener) {input.append(data);return true;}
    sealed.append(data);
    qsizetype k=0;
    while (sealed.size()-k>=2) {
        const auto *f=reinterpret_cast<const uchar *>(sealed.constData())+k;
        const qsizetype n=qFromBigEndian<quint16>(f);
        if (sealed.size()-k<2+n+16) break;
        const auto end=input.size();
        input.resize(end+n);
        if (!opener->eax.open(opener->counter,16,f,2,f+2,n,reinterpret_cast<uchar *>(input.data())+end))
            return fail(tr("The VNC server sent damaged or forged encrypted data."));
        opener->next();
        k+=2+n+16;
    }
    sealed.remove(0,k);
    return true;
}
quint16 VncSession::u16(qsizetype offset) const {return qFromBigEndian<quint16>(peek()+offset);}
quint32 VncSession::u32(qsizetype offset) const {return qFromBigEndian<quint32>(peek()+offset);}
void VncSession::process() {
    // A slot that opens a dialog would run the event loop inside this one.
    if (busy || stage==Stage::Closed) return;
    busy=true;
    for (;;) {
        while (stage!=Stage::Closed && !yielding && step()) {}
        if (stage==Stage::Closed) break;
        // One update per turn of the event loop, so that a server cannot keep
        // the window from painting and taking input. The rest is read later.
        if (yielding) {
            yielding=false;
            QMetaObject::invokeMethod(this,&VncSession::process,Qt::QueuedConnection);
            break;
        }
        // The server owes nothing while the person answers a question, and
        // would otherwise fill the memory before the answer.
        if ((stage==Stage::Consent || stage==Stage::Trust || stage==Stage::Credentials) && available()+sealed.size()>maxWaiting) {
            fail(tr("The VNC server kept sending data while it should wait for your answer."));
            break;
        }
        const auto data=socket->readAll();
        if (data.isEmpty()) break;
        if (at && (at>=input.size()/2 || at>(1<<20))) {input.remove(0,at);at=0;}
        if (!receive(data)) break;
    }
    // A decoder may still hold a pointer into the input until here.
    if (stage==Stage::Closed) {input.clear();at=0;}
    busy=false;
}
bool VncSession::step() {
    switch (stage) {
    case Stage::Version: {
        if (available()<12) return false;
        static const QRegularExpression form(QStringLiteral("\\ARFB ([0-9]{3})\\.([0-9]{3})\\n\\z"));
        const auto match=form.match(QString::fromLatin1(reinterpret_cast<const char *>(peek()),12));
        if (!match.hasMatch()) return fail(tr("This computer does not answer like a VNC server."));
        consume(12);
        const int first=match.captured(1).toInt(),second=match.captured(2).toInt();
        if (first<3) return fail(tr("This VNC server uses an unsupported protocol version."));
        // Apple announces 3.889 and other servers 4.x or 5.x. All accept 3.8.
        version=first>3 || second>=8?8:second==7?7:3;
        send(QByteArray("RFB 003.00")+char('0'+version)+'\n');
        stage=version==3?Stage::Types33:Stage::Types;
        return true;
    }
    case Stage::Types33: {
        if (available()<4) return false;
        const quint32 type=u32(0);
        consume(4);
        if (!type) {stage=Stage::Refused;return true;}
        if (type!=NoAuth && type!=VncAuth) return fail(tr("This VNC server requires a sign-in method this viewer does not support."));
        // RFB 3.3 lets the server choose, so there is nothing to announce.
        return choose({type},0);
    }
    case Stage::Types: {
        if (available()<1) return false;
        const int count=u8(0);
        if (!count) {consume(1);stage=Stage::Refused;return true;}
        if (available()<1+count) return false;
        QList<quint32> offered;
        for (int i=0;i<count;++i) offered<<u8(1+i);
        consume(1+count);
        return choose(offered,1);
    }
    case Stage::VeVersion: {
        if (available()<2) return false;
        const int major=u8(0),minor=u8(1);
        consume(2);
        // VeNCrypt 0.1 had one-byte subtypes. Version 0.0 tells the server that it cannot be used.
        if (!major && minor<2) {send(QByteArray(2,0));return fail(tr("This VNC server offers only an old VeNCrypt version."));}
        send(QByteArray("\0\2",2));
        stage=Stage::VeAck;
        return true;
    }
    case Stage::VeAck:
        if (available()<1) return false;
        if (u8(0)) return fail(tr("The VNC server did not accept VeNCrypt 0.2."));
        consume(1);
        stage=Stage::VeTypes;
        return true;
    case Stage::VeTypes: {
        if (available()<1) return false;
        const int count=u8(0);
        if (!count || count>maxSubtypes) return fail(tr("The VNC server sent an invalid list of VeNCrypt methods."));
        if (available()<1+4*qsizetype(count)) return false;
        QList<quint32> offered;
        for (int i=0;i<count;++i) offered<<u32(1+4*i);
        consume(1+4*qsizetype(count));
        offered.removeAll(quint32(VeNCrypt));
        return choose(offered,4);
    }
    case Stage::VeStart: {
        if (available()<1) return false;
        const int answer=u8(0);
        consume(1);
        if (answer!=1) return fail(answer?tr("The VNC server sent an invalid answer before TLS."):tr("The VNC server could not start TLS."));
        // Plain text that arrives before the handshake must not pass as encrypted later.
        if (available() || socket->bytesAvailable()) return fail(tr("The VNC server sent unexpected data before TLS started."));
        return startTls();
    }
    case Stage::RsaKey: {
        if (available()<4) return false;
        const quint32 bits=u32(0);
        // TigerVNC accepts 1024 to 8192 bits, but RSA below 2048 bits is too weak to rely on.
        if (bits<2048 || bits>8192) return fail(tr("The VNC server's RSA key has an unsupported length of %1 bits.").arg(bits));
        const int size=int(bits+7)/8;
        if (available()<4+2*qsizetype(size)) return false;
        rsa->server=QByteArray(reinterpret_cast<const char *>(peek()),4+2*qsizetype(size));
        consume(4+2*qsizetype(size));
        const auto *p=reinterpret_cast<const uchar *>(rsa->server.constData())+4;
        Number modulus(BN_bin2bn(p,size,nullptr),&BN_clear_free),exponent(BN_bin2bn(p+size,size,nullptr),&BN_clear_free);
        if (!modulus || !exponent || !BN_is_odd(modulus.get()) || BN_num_bits(modulus.get())<=int(bits)-8 || BN_num_bits(modulus.get())>int(bits)
            || !BN_is_odd(exponent.get()) || BN_is_one(exponent.get()) || BN_cmp(exponent.get(),modulus.get())>=0
            || !(rsa->serverKey=rsaKey(modulus.get(),exponent.get())))
            return fail(tr("The VNC server sent an invalid RSA key."));
        identity=QCryptographicHash::hash(rsa->server,QCryptographicHash::Sha256);
        switch (verdict()) {
        case 1: vouched=true;return exchange();
        case -1: return refuse(pin.isEmpty()?tr("This computer proved its identity with a valid certificate before, but now presents an unknown key."):
                                             tr("This computer presents a different key than the one you trusted."));
        }
        stage=Stage::Trust;
        handshake.stop();
        // Other VNC viewers show the first 8 bytes of the key's SHA-1 hash.
        const auto details=tr("RSA key, %1 bits\nAs other VNC viewers show it: %2\n\nSHA-256 fingerprint:\n%3")
            .arg(bits).arg(QString::fromLatin1(QCryptographicHash::hash(rsa->server,QCryptographicHash::Sha1).left(8).toHex('-')),colons(identity));
        QMetaObject::invokeMethod(this,[this,details]{if (stage==Stage::Trust) emit untrusted(identity,details);},Qt::QueuedConnection);
        return true;
    }
    case Stage::RsaRandom: {
        if (available()<2) return false;
        const int length=u16(0);
        if (length!=(rsa->client.size()-4)/2) return fail(tr("The VNC server sent an invalid RSA-AES key exchange."));
        if (available()<2+length) return false;
        auto theirs=rsaCrypt(rsa->clientKey.get(),QByteArray(reinterpret_cast<const char *>(peek()+2),length),false);
        consume(2+length);
        if (theirs.size()!=rsa->mine.size()) return fail(tr("The VNC server sent an invalid RSA-AES key exchange."));
        // Each direction has its own key. The client's starts with the server's random number.
        const auto kind=rsa->wide?QCryptographicHash::Sha256:QCryptographicHash::Sha1;
        auto out=QCryptographicHash::hash(theirs+rsa->mine,kind).left(rsa->wide?32:16),in=QCryptographicHash::hash(rsa->mine+theirs,kind).left(rsa->wide?32:16);
        sealer=std::make_unique<Frames>(out);opener=std::make_unique<Frames>(in);
        for (auto *secret:{&theirs,&out,&in}) OPENSSL_cleanse(secret->data(),size_t(secret->size()));
        if (!sealer->eax.ok() || !opener->eax.ok()) return fail(tr("Could not start RSA-AES encryption."));
        // Whatever follows is already encrypted.
        const auto rest=input.mid(at);
        input.resize(at);
        send(rsa->hash(rsa->client,rsa->server));
        stage=Stage::RsaHash;
        return receive(rest);
    }
    case Stage::RsaHash: {
        const auto expected=rsa->hash(rsa->server,rsa->client);
        if (available()<expected.size()) return false;
        const bool same=CRYPTO_memcmp(peek(),expected.constData(),size_t(expected.size()))==0;
        consume(expected.size());
        // Someone who replaced either key on the way cannot produce this.
        if (!same) return fail(tr("The RSA-AES handshake did not verify. Someone may be interfering with the connection."));
        stage=Stage::RsaSubtype;
        return true;
    }
    case Stage::RsaSubtype: {
        if (available()<1) return false;
        const int kind=u8(0);
        consume(1);
        if (kind!=1 && kind!=2) return fail(tr("The VNC server asked for an unknown RSA-AES sign-in."));
        rsa->user=kind==1;
        if (rsa->whole) reached=Protection::Verified;
        described=QString(rsa->wide?"RSA-AES-256":"RSA-AES")+(rsa->whole?tr(" · key you trusted"):tr(" · only the sign-in is encrypted"));
        asking=Ask::Rsa;
        ask(rsa->user);
        return true;
    }
    case Stage::Refused: case Stage::Failed: {
        if (available()<4) return false;
        const quint32 size=u32(0);
        const QString what=stage==Stage::Refused?tr("The VNC server refused the connection"):tr("VNC sign-in failed");
        if (size>65536) return fail(what+".");
        if (available()<4+qsizetype(size)) return false;
        const auto why=QString::fromUtf8(reinterpret_cast<const char *>(peek()+4),qsizetype(size)).simplified().left(300);
        consume(4+qsizetype(size));
        return fail(what+(why.isEmpty()?QString("."):": "+why));
    }
    case Stage::Challenge:
        if (available()<16) return false;
        challenge=QByteArray(reinterpret_cast<const char *>(peek()),16);
        consume(16);
        asking=Ask::Password;
        ask(false);
        return true;
    case Stage::Apple: {
        if (available()<4) return false;
        const quint16 generator=u16(0),length=u16(2);
        if (generator<2 || length<16 || length>1024) return fail(tr("The VNC server offered unusable sign-in parameters."));
        if (available()<4+2*qsizetype(length)) return false;
        dh={generator,QByteArray(reinterpret_cast<const char *>(peek()+4),length),
            QByteArray(reinterpret_cast<const char *>(peek()+4+length),length)};
        consume(4+2*qsizetype(length));
        asking=Ask::Apple;
        ask(true);
        return true;
    }
    case Stage::Result: {
        if (available()<4) return false;
        const quint32 result=u32(0);
        consume(4);
        if (!result) return initialise();
        if (version>=8) {stage=Stage::Failed;return true;}
        return fail(tr("VNC sign-in failed. Check the password."));
    }
    case Stage::Init: {
        if (available()<24) return false;
        const int w=u16(0),h=u16(2);
        const quint32 size=u32(20);
        if (size>65536) return fail(tr("The VNC server sent an invalid desktop name."));
        if (available()<24+qsizetype(size)) return false;
        title=QString::fromUtf8(reinterpret_cast<const char *>(peek()+24),qsizetype(size)).simplified().left(200);
        consume(24+qsizetype(size));
        if (!resize(w,h)) return false;
        handshake.stop();
        qCInfo(lcRemote).noquote()<<QString("VNC session with %1 started: RFB 3.%2, %3%4, %5 × %6.").arg(objectName()).arg(version)
            .arg(securityName(method)+(described.isEmpty()?QString(", not encrypted"):" · "+described),
                 socket->isEncrypted()?", cipher "+socket->sessionCipher().name():QString()).arg(w).arg(h);
        stage=Stage::Live;
        // 32 bits per pixel, depth 24, little-endian true color with red at bit 16.
        static const char format[20]={0,0,0,0,32,24,0,1,0,char(255),0,char(255),0,char(255),16,8,0,0,0,0};
        send(QByteArray(format,20));
        encodings();
        request(false);
        emit ready(screen.size(),title);
        return true;
    }
    case Stage::Live:
        return rects?rectangle():message();
    default:
        return false;
    }
}
// Picks the best of the offered security types. width is how many bytes
// announce the choice: none in RFB 3.3, one for the list of 3.7 and 3.8, and
// four inside VeNCrypt.
bool VncSession::choose(const QList<quint32> &offered,int width) {
    quint32 best=0;
    bool unproven=false;
    for (const auto type:offered) {
        if (!usable(type)) continue;
        // Once the user trusted a certificate or key, the computer must show it
        // again. Anonymous TLS and the older sign-ins would hand the password
        // to whoever answers, without a question.
        if (!pin.isEmpty() && !provable(type)) unproven=true;
        else if (rank(type)>rank(best)) best=type;
    }
    QStringList names;
    for (const auto type:offered) names<<securityName(type);
    // VeNCrypt is told once, with the subtype chosen inside it.
    if (best!=VeNCrypt) qCInfo(lcRemote).noquote()<<QString("VNC server %1 (RFB 3.%2) offers %3 %4; chose %5.").arg(objectName()).arg(version)
        .arg(width==4?"VeNCrypt subtypes":"security types",names.join(", "),best?securityName(best):QString("none"));
    if (!best && unproven) return refuse(tr("This computer proved its identity before, but now offers only a connection that cannot prove it."));
    if (!best) return fail(offered.contains(quint32(Plain))?
        tr("This VNC server would receive the password without encryption (VeNCrypt Plain), which this viewer refuses."):
        tr("This VNC server requires a sign-in method this viewer does not support. "
        "Enable VeNCrypt with TLS, RSA-AES or the VNC password on the server, or connect through an SSH tunnel."));
    // VeNCrypt is judged by the subtype chosen inside it.
    if (best!=VeNCrypt) {
        const auto level=strength(best);
        if (level<minimum) return refuse(minimum==Protection::Verified?
            tr("This computer proved its identity before, but now offers only a connection that cannot prove it."):
            tr("This computer used encryption before, but now offers none."));
        if (level==Protection::None && confirmPlain) {
            method=best;announce=width;
            stage=Stage::Consent;
            handshake.stop();
            QMetaObject::invokeMethod(this,[this]{if (stage==Stage::Consent) emit unencrypted();},Qt::QueuedConnection);
            return true;
        }
    }
    return select(best,width);
}
bool VncSession::select(quint32 type,int width) {
    method=type;
    if (width==1) send(QByteArray(1,char(type)));
    if (width==4) {QByteArray m(4,0);qToBigEndian<quint32>(type,m.data());send(m);}
    return security(type);
}
void VncSession::allowUnencrypted(bool allow) {
    if (stage!=Stage::Consent) return;
    if (!allow) {close(tr("Cancelled because the computer offers no encryption."));return;}
    handshake.start(handshakeMs);
    if (select(method,announce)) process();
}
bool VncSession::security(quint32 type) {
    switch (type) {
    case NoAuth:
        // Only 3.8 confirms an empty sign-in.
        if (version>=8) {stage=Stage::Result;return true;}
        return initialise();
    case VncAuth: stage=Stage::Challenge;return true;
    case AppleAuth: stage=Stage::Apple;return true;
    case VeNCrypt: stage=Stage::VeVersion;return true;
    case Ra2: case Ra2ne: case Ra256: case Ra256ne:
        rsa=std::make_unique<Rsa>();
        rsa->wide=type==Ra256 || type==Ra256ne;rsa->whole=type==Ra2 || type==Ra256;
        stage=Stage::RsaKey;
        return true;
    default:
        // A TLS subtype of VeNCrypt: the server confirms before the handshake.
        stage=Stage::VeStart;
        return true;
    }
}
bool VncSession::startTls() {
    const bool anonymous=method<X509None;
    auto config=QSslConfiguration::defaultConfiguration();
    if (anonymous) {
        config.setProtocol(QSsl::TlsV1_2);
        config.setPeerVerifyMode(QSslSocket::VerifyNone);
        config.setBackendConfigurationOption("CipherString",QByteArray(anonymousCiphers));
    } else {
        // The system's certificate authorities, and the name that was dialled.
        config.setProtocol(QSsl::TlsV1_2OrLater);
        config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    }
    socket->setSslConfiguration(config);
    // A certificate the system does not vouch for waits for judge() or the user.
    socket->setPauseMode(QAbstractSocket::PauseOnSslErrors);
    stage=Stage::Tls;
    socket->startClientEncryption();
    return true;
}
// Called only for certificates that the system does not vouch for.
void VncSession::judge(const QList<QSslError> &errors) {
    if (stage!=Stage::Tls) return;
    // Problems that trusting this exact certificate settles. A broken
    // signature, a revoked certificate or a wrong purpose never is.
    static const QList<QSslError::SslError> acceptable{QSslError::SelfSignedCertificate,QSslError::SelfSignedCertificateInChain,
        QSslError::UnableToGetIssuerCertificate,QSslError::UnableToGetLocalIssuerCertificate,QSslError::UnableToVerifyFirstCertificate,
        QSslError::CertificateUntrusted,QSslError::HostNameMismatch,QSslError::CertificateExpired,QSslError::CertificateNotYetValid};
    const auto certificate=socket->peerCertificate();
    identity=certificate.isNull()?QByteArray():certificate.digest(QCryptographicHash::Sha256);
    QStringList problems;
    QString fatal=certificate.isNull()?tr("The server sent no certificate."):QString();
    for (const auto &error:errors) {
        if (!acceptable.contains(error.error()) && fatal.isEmpty()) fatal=error.errorString();
        if (!problems.contains(error.errorString())) problems<<error.errorString();
    }
    // Qt holds the handshake while paused, so act once this signal returns.
    const auto later=[this](auto act){QMetaObject::invokeMethod(this,[this,act]{if (stage==Stage::Tls) act();},Qt::QueuedConnection);};
    if (!fatal.isEmpty()) return later([this,fatal]{fail(tr("The VNC server's certificate is not valid: %1").arg(fatal));});
    switch (verdict()) {
    case 1: vouched=true;socket->ignoreSslErrors(errors);return;
    case -1: return later([this]{refuse(pin.isEmpty()?tr("This computer proved its identity with a valid certificate before, but not now."):
                                                    tr("This computer presents a different certificate than the one you trusted."));});
    }
    doubts=errors;
    stage=Stage::Trust;
    handshake.stop();
    const auto details=tr("Certificate for: %1\nIssued by: %2\nValid from %3 until %4\nProblems: %5\n\nSHA-256 fingerprint:\n%6")
        .arg(field(certificate.subjectInfo(QSslCertificate::CommonName)),field(certificate.issuerInfo(QSslCertificate::CommonName)),
             certificate.effectiveDate().toString(Qt::ISODate),certificate.expiryDate().toString(Qt::ISODate),problems.join(" "),colons(identity));
    QMetaObject::invokeMethod(this,[this,details]{if (stage==Stage::Trust) emit untrusted(identity,details);},Qt::QueuedConnection);
}
// 1 if the identity just presented is the trusted one, 0 to ask the user, and
// -1 if it must be refused because another one was trusted or verified before.
int VncSession::verdict() const {
    if (!pin.isEmpty()) return pin.size()==identity.size() && !CRYPTO_memcmp(pin.constData(),identity.constData(),size_t(pin.size()))?1:-1;
    return minimum==Protection::Verified?-1:0;
}
void VncSession::trust(bool accept) {
    if (stage!=Stage::Trust) return;
    if (!accept) {close(rsa?tr("You did not trust the computer's key."):tr("You did not trust the computer's certificate."));return;}
    QStringList problems;
    for (const auto &error:std::as_const(doubts)) problems<<error.errorString();
    qCInfo(lcRemote).noquote()<<QString("Trusted the %1 of VNC server %2 at the user's request, SHA-256 %3%4.")
        .arg(rsa?"key":"certificate",objectName(),QString::fromLatin1(identity.toHex()),problems.isEmpty()?QString():" despite: "+problems.join("; "));
    vouched=true;
    handshake.start(handshakeMs);
    if (rsa) {
        if (exchange()) process();
        return;
    }
    stage=Stage::Tls;
    socket->ignoreSslErrors(doubts);
    doubts.clear();
    socket->resume();
}
void VncSession::secured() {
    if (stage!=Stage::Tls) return;
    const bool anonymous=method<X509None;
    // Without a certificate only the key exchange protects the session.
    const auto key=socket->sslConfiguration().ephemeralServerKey();
    if (anonymous && socket->sessionCipher().keyExchangeMethod()!="ECDH" && !(key.algorithm()==QSsl::Dh && key.length()>=2048)) {
        fail(tr("The VNC server offered a weak key exchange (%1-bit Diffie-Hellman).").arg(key.length()));
        return;
    }
    reached=anonymous?Protection::Encrypted:Protection::Verified;
    const auto tls=socket->sessionProtocol();
    described=QString(tls==QSsl::TlsV1_3?"TLS 1.3":tls==QSsl::TlsV1_2?"TLS 1.2":"TLS")+
        (anonymous?tr(" · identity not verified"):vouched?tr(" · certificate you trusted"):tr(" · verified certificate"));
    handshake.start(handshakeMs);
    if (method==TlsNone || method==X509None) stage=Stage::Result;
    else if (method==TlsVnc || method==X509Vnc) stage=Stage::Challenge;
    else {asking=Ask::Plain;ask(true);}
    process();
}
// Sends the client's key and random number. RSA-AES has no forward secrecy:
// the server's private key opens recorded sessions.
bool VncSession::exchange() {
    constexpr int bits=2048;
    rsa->clientKey=Key(EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",size_t(bits)),&EVP_PKEY_free);
    rsa->client=rsa->clientKey?rsaPublic(rsa->clientKey.get(),bits):QByteArray();
    rsa->mine=QByteArray(rsa->wide?32:16,0);
    if (rsa->client.isEmpty() || RAND_bytes(reinterpret_cast<uchar *>(rsa->mine.data()),int(rsa->mine.size()))!=1)
        return fail(tr("Could not prepare the RSA-AES key exchange."));
    const auto random=rsaCrypt(rsa->serverKey.get(),rsa->mine,true);
    if (random.isEmpty()) return fail(tr("Could not prepare the RSA-AES key exchange."));
    send(rsa->client+be16(int(random.size()))+random);
    stage=Stage::RsaRandom;
    return true;
}
bool VncSession::initialise() {
    send(QByteArray(1,char(1))); // Shared, so that other viewers stay connected.
    stage=Stage::Init;
    return true;
}
void VncSession::ask(bool user) {
    stage=Stage::Credentials;
    handshake.stop();
    // The server waits for the answer, so a slow person is no protocol error.
    QMetaObject::invokeMethod(this,[this,user]{if (stage==Stage::Credentials) emit needsCredentials(user);},Qt::QueuedConnection);
}
void VncSession::authenticate(const QString &user,const QString &password) {
    if (stage!=Stage::Credentials) return;
    QByteArray answer;
    switch (asking) {
    case Ask::Apple:
        answer=apple(user,password);
        dh={};
        if (answer.isEmpty()) {fail(tr("Could not prepare the Apple Remote Desktop sign-in."));return;}
        break;
    case Ask::Password: {
        auto secret=password.toLatin1();
        answer=vncResponse(challenge,secret);
        secret.fill(0);
        challenge.fill(0);challenge.clear();
        break;
    }
    case Ask::Plain: case Ask::Rsa: {
        // Plain is only ever sent inside TLS, the other inside RSA-AES.
        auto name=asking==Ask::Rsa && !rsa->user?QByteArray():user.toUtf8(),word=password.toUtf8();
        if (asking==Ask::Plain) {
            answer=QByteArray(8,0);
            qToBigEndian<quint32>(quint32(name.size()),answer.data());
            qToBigEndian<quint32>(quint32(word.size()),answer.data()+4);
            answer+=name+word;
        } else if (name.size()<256 && word.size()<256) answer=char(name.size())+name+char(word.size())+word;
        OPENSSL_cleanse(word.data(),size_t(word.size()));
        if (answer.isEmpty()) {fail(tr("RSA-AES allows at most 255 bytes each for the account name and the password."));return;}
        break;
    }
    }
    send(answer);
    OPENSSL_cleanse(answer.data(),size_t(answer.size()));
    // RA2ne encrypts the sign-in only. Nothing may be waiting in either form.
    if (asking==Ask::Rsa && !rsa->whole) {
        if (!sealed.isEmpty() || available()) {fail(tr("The VNC server sent unexpected data during the RSA-AES sign-in."));return;}
        sealer.reset();opener.reset();
    }
    stage=Stage::Result;
    handshake.start(handshakeMs);
    process();
}
quint64 VncSession::des(quint64 key,quint64 block) {
    const quint64 halves=permute(key,firstChoice,56,64);
    quint32 c=quint32(halves>>28)&0xfffffff,d=quint32(halves)&0xfffffff;
    quint64 subkeys[16];
    for (int i=0;i<16;++i) {
        const auto rotate=[&](quint32 v){return (v<<shifts[i]|v>>(28-shifts[i]))&0xfffffff;};
        c=rotate(c);d=rotate(d);
        subkeys[i]=permute(quint64(c)<<28|d,secondChoice,48,56);
    }
    const quint64 start=permute(block,initial,64,64);
    quint32 left=quint32(start>>32),right=quint32(start);
    for (const quint64 subkey:subkeys) {
        const quint64 mixed=permute(right,expansion,48,32)^subkey;
        quint32 boxed=0;
        for (int j=0;j<8;++j) {
            const int six=int(mixed>>(42-6*j)&63);
            boxed=boxed<<4|boxes[j][(six&32)|(six&1)<<4|(six>>1&15)];
        }
        const quint32 next=left^quint32(permute(boxed,mixing,32,32));
        left=right;right=next;
    }
    return permute(quint64(right)<<32|left,inverse,64,64);
}
QByteArray VncSession::vncResponse(const QByteArray &challenge,const QByteArray &password) {
    if (challenge.size()!=16) return {};
    // RFB reverses the bits of each password byte to make the DES key.
    quint64 key=0;
    for (int i=0;i<8;++i) {
        const quint8 b=i<password.size()?quint8(password[i]):0;
        quint8 mirrored=0;
        for (int bit=0;bit<8;++bit) mirrored|=quint8((b>>bit&1)<<(7-bit));
        key=key<<8|mirrored;
    }
    QByteArray answer(16,0);
    for (int half=0;half<2;++half)
        qToBigEndian(des(key,qFromBigEndian<quint64>(challenge.constData()+8*half)),answer.data()+8*half);
    return answer;
}
QByteArray VncSession::eaxSeal(const QByteArray &key,const QByteArray &nonce,const QByteArray &header,const QByteArray &message) {
    Eax eax(key);
    QByteArray out(message.size()+16,0);
    const auto bytes=[](const QByteArray &b){return reinterpret_cast<const uchar *>(b.constData());};
    return eax.seal(bytes(nonce),int(nonce.size()),bytes(header),int(header.size()),bytes(message),message.size(),
                    reinterpret_cast<uchar *>(out.data()))?out:QByteArray();
}
bool VncSession::eaxOpen(const QByteArray &key,const QByteArray &nonce,const QByteArray &header,const QByteArray &sealed,QByteArray &message) {
    if (sealed.size()<16) return false;
    Eax eax(key);
    message=QByteArray(sealed.size()-16,0);
    const auto bytes=[](const QByteArray &b){return reinterpret_cast<const uchar *>(b.constData());};
    return eax.open(bytes(nonce),int(nonce.size()),bytes(header),int(header.size()),bytes(sealed),message.size(),
                    reinterpret_cast<uchar *>(message.data()));
}
QByteArray VncSession::apple(const QString &user,const QString &password) {
    const int length=int(dh.prime.size());
    Number prime=number(dh.prime),theirs=number(dh.key),base=number(),mine=number(),ours=number(),shared=number(),top=number();
    std::unique_ptr<BN_CTX,decltype(&BN_CTX_free)> context(BN_CTX_new(),&BN_CTX_free);
    if (!prime || !theirs || !base || !mine || !ours || !shared || !top || !context) return {};
    // A public key of 1 or p - 1 would make the shared secret predictable.
    if (!BN_is_odd(prime.get()) || !BN_set_word(base.get(),dh.generator) || BN_cmp(base.get(),prime.get())>=0
        || !BN_copy(top.get(),prime.get()) || !BN_sub_word(top.get(),1)
        || BN_cmp(theirs.get(),BN_value_one())<=0 || BN_cmp(theirs.get(),top.get())>=0) return {};
    if (!BN_rand_range(mine.get(),top.get())) return {};
    if (BN_cmp(mine.get(),BN_value_one())<=0 && !BN_set_word(mine.get(),2)) return {};
    if (!BN_mod_exp(ours.get(),base.get(),mine.get(),prime.get(),context.get())
        || !BN_mod_exp(shared.get(),theirs.get(),mine.get(),prime.get(),context.get())) return {};
    QByteArray secret(length,0),publicKey(length,0);
    if (BN_bn2binpad(shared.get(),reinterpret_cast<uchar *>(secret.data()),length)!=length
        || BN_bn2binpad(ours.get(),reinterpret_cast<uchar *>(publicKey.data()),length)!=length) return {};
    auto key=QCryptographicHash::hash(secret,QCryptographicHash::Md5);
    OPENSSL_cleanse(secret.data(),size_t(secret.size()));
    // 64 bytes for the user name and 64 for the password, each ended by a zero
    // byte and filled with random bytes, as Apple's own viewers do.
    QByteArray block(128,0),sealed(128,0);
    const auto name=user.toUtf8().left(63),word=password.toUtf8().left(63);
    if (RAND_bytes(reinterpret_cast<uchar *>(block.data()),128)!=1) return {};
    std::memcpy(block.data(),name.constData(),size_t(name.size()));
    block[name.size()]=0;
    std::memcpy(block.data()+64,word.constData(),size_t(word.size()));
    block[64+word.size()]=0;
    std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)> cipher(EVP_CIPHER_CTX_new(),&EVP_CIPHER_CTX_free);
    int written=0,last=0;
    const bool ok=cipher && EVP_EncryptInit_ex(cipher.get(),EVP_aes_128_ecb(),nullptr,
                                               reinterpret_cast<const uchar *>(key.constData()),nullptr)==1
        && EVP_CIPHER_CTX_set_padding(cipher.get(),0)==1
        && EVP_EncryptUpdate(cipher.get(),reinterpret_cast<uchar *>(sealed.data()),&written,
                             reinterpret_cast<const uchar *>(block.constData()),128)==1
        && EVP_EncryptFinal_ex(cipher.get(),reinterpret_cast<uchar *>(sealed.data())+written,&last)==1 && written+last==128;
    OPENSSL_cleanse(block.data(),128);
    OPENSSL_cleanse(key.data(),size_t(key.size()));
    return ok?sealed+publicKey:QByteArray();
}
bool VncSession::resize(int w,int h) {
    if (w<1 || h<1 || w>maxSide || h>maxSide || qint64(w)*h>maxArea)
        return fail(tr("The VNC server reported an unsupported screen size of %1 × %2.").arg(w).arg(h));
    screen=QImage(w,h,QImage::Format_RGB32);
    if (screen.isNull()) return fail(tr("Not enough memory for the remote screen."));
    screen.fill(Qt::black);
    largest=std::max(largest,qint64(w)*h);
    return true;
}
void VncSession::encodings() {
    QList<qint32> list;
#ifdef FLUX_VNC_ZLIB
    list<<Zrle;
#endif
    list<<Hextile<<CopyRect<<Rre<<Raw<<DesktopSize;
    if (localCursor) list<<CursorShape;
#ifdef FLUX_VNC_ZLIB
    list<<ExtendedClipboard;
#endif
    QByteArray m(4+4*list.size(),0);
    m[0]=2;
    qToBigEndian<quint16>(quint16(list.size()),m.data()+2);
    for (int i=0;i<list.size();++i) qToBigEndian<qint32>(list[i],m.data()+4+4*i);
    send(m);
    // At the start and when watching only turns the local pointer on or off.
    QStringList names;
    for (const auto encoding:list) names<<encodingName(encoding);
    qCInfo(lcRemote).noquote()<<QString("Asked VNC server %1 for the encodings %2.").arg(objectName(),names.join(", "));
}
void VncSession::setLocalCursor(bool on) {
    if (localCursor==on) return;
    localCursor=on;
    if (stage==Stage::Live) encodings();
}
void VncSession::request(bool incremental) {
    pace.stop();
    if (stage!=Stage::Live || paused) return;
    QByteArray m(10,0);
    m[0]=3;m[1]=char(incremental && !fullNext);
    qToBigEndian<quint16>(quint16(screen.width()),m.data()+6);
    qToBigEndian<quint16>(quint16(screen.height()),m.data()+8);
    fullNext=false;waiting=true;
    sinceRequest.start();
    send(m);
}
void VncSession::requestLater() {
    if (stage!=Stage::Live || paused || waiting) return;
    // About one update per display refresh. Asking sooner only adds load.
    const qint64 wait=sinceRequest.isValid()?16-sinceRequest.elapsed():0;
    if (wait<=0) request(true);
    else pace.start(int(wait));
}
void VncSession::setPaused(bool on) {
    paused=on;
    if (on) pace.stop();
    else requestLater();
}
bool VncSession::message() {
    if (available()<1) return false;
    switch (u8(0)) {
    case 0:
        if (available()<4) return false;
        rects=u16(2);
        consume(4);
        drawn=0;largest=qint64(screen.width())*screen.height();
        // The next one can be on its way while this one arrives and is drawn. On
        // a slow connection it would only grow old behind this one.
        arriving.start();
        if (quick) {waiting=false;requestLater();}
        if (!rects) finishUpdate();
        return true;
    case 1: {
        // Colour map entries. True color makes them meaningless.
        if (available()<6) return false;
        const qsizetype size=6+6*qsizetype(u16(4));
        if (available()<size) return false;
        consume(size);
        return true;
    }
    case 2:
        consume(1);
        emit bell();
        return true;
    case 3: {
        if (available()<8) return false;
        const quint32 size=u32(4);
#ifdef FLUX_VNC_ZLIB
        // A negative length starts an extended message, which nobody sends unasked.
        if (size&0x80000000u) {
            const quint32 real=0u-size;
            if (real<4 || real>quint32(maxText)) return fail(tr("The VNC server sent an invalid clipboard message."));
            if (available()<8+qsizetype(real)) return false;
            const QByteArray body(reinterpret_cast<const char *>(peek()+8),qsizetype(real));
            consume(8+qsizetype(real));
            return extendedCut(body);
        }
#endif
        if (size>quint32(maxText)) return fail(tr("The VNC server sent more than 1 MiB of clipboard text."));
        if (available()<8+qsizetype(size)) return false;
        const auto text=QString::fromLatin1(reinterpret_cast<const char *>(peek()+8),qsizetype(size));
        consume(8+qsizetype(size));
        if (sharing) emit clipboard(text);
        return true;
    }
    default:
        return fail(tr("The VNC server sent an unsupported message (type %1).").arg(u8(0)));
    }
}
bool VncSession::rectangle() {
    if (!current.active) {
        if (available()<12) return false;
        current=Rect{};
        current.x=u16(0);current.y=u16(2);current.w=u16(4);current.h=u16(6);
        current.encoding=qint32(u32(8));
        consume(12);
        current.active=true;
        if (current.encoding==DesktopSize) {
            if (!resize(current.w,current.h) || !charge(qint64(current.w)*current.h)) return false;
            fullNext=true;
            emit resized(screen.size());
            finishRect();
            return true;
        }
        if (current.encoding==CursorShape) return true;
        if (qint64(current.x)+current.w>screen.width() || qint64(current.y)+current.h>screen.height())
            return fail(tr("The VNC server drew outside the remote screen."));
        switch (current.encoding) {
        case Raw: case CopyRect: case Rre: case Hextile:
#ifdef FLUX_VNC_ZLIB
        case Zrle:
#endif
            return charge(qint64(current.w)*current.h);
        default:
            return fail(tr("The VNC server used an encoding this viewer did not ask for (%1).").arg(current.encoding));
        }
    }
    switch (current.encoding) {
    case Raw: {
        const qsizetype row=qsizetype(current.w)*4;
        if (current.row<current.h && available()<row) return false;
        while (current.row<current.h && available()>=row) {
            auto *line=reinterpret_cast<QRgb *>(screen.scanLine(current.y+current.row))+current.x;
            const uchar *p=peek();
            for (int x=0;x<current.w;++x,p+=4) line[x]=pixel(p);
            consume(row);
            ++current.row;
        }
        if (current.row==current.h) finishRect();
        return true;
    }
    case CopyRect: return copy();
    case Rre: return rre();
    case Hextile: return hextile();
#ifdef FLUX_VNC_ZLIB
    case Zrle: return zrle();
#endif
    case CursorShape: return cursor();
    default: return fail(tr("Invalid VNC rectangle."));
    }
}
void VncSession::fill(int x,int y,int w,int h,QRgb color) {
    for (int row=0;row<h;++row) std::fill_n(reinterpret_cast<QRgb *>(screen.scanLine(y+row))+x,w,color);
}
bool VncSession::copy() {
    if (available()<4) return false;
    const int sx=u16(0),sy=u16(2);
    consume(4);
    if (qint64(sx)+current.w>screen.width() || qint64(sy)+current.h>screen.height())
        return fail(tr("The VNC server copied from outside the remote screen."));
    if (current.w && current.h) {
        // The two areas may overlap, so take the source first.
        const QImage part=screen.copy(sx,sy,current.w,current.h);
        for (int y=0;y<current.h;++y)
            std::memcpy(screen.scanLine(current.y+y)+4*current.x,part.constScanLine(y),size_t(current.w)*4);
    }
    finishRect();
    return true;
}
bool VncSession::rre() {
    const qsizetype before=at;
    if (!current.started) {
        if (available()<8) return false;
        current.left=u32(0);
        if (current.left>std::min<qint64>(qint64(current.w)*current.h,1<<24))
            return fail(tr("The VNC server sent too many RRE rectangles."));
        fill(current.x,current.y,current.w,current.h,pixel(peek()+4));
        consume(8);
        current.started=true;
    }
    while (current.left && available()>=12) {
        const int x=u16(4),y=u16(6),w=u16(8),h=u16(10);
        if (x+w>current.w || y+h>current.h) return fail(tr("An RRE rectangle lies outside its area."));
        if (!charge(qint64(w)*h)) return false;
        fill(current.x+x,current.y+y,w,h,pixel(peek()));
        consume(12);
        --current.left;
    }
    if (!current.left) {finishRect();return true;}
    return at!=before;
}
int VncSession::hextileTile(const uchar *p,qsizetype size,int x,int y,int w,int h) {
    // Returns the bytes this tile takes, zero to wait for more, -1 after failing.
    if (size<1) return 0;
    const int kind=p[0];
    if (kind&1) {
        const qsizetype need=1+qsizetype(w)*h*4;
        if (size<need) return 0;
        for (int row=0;row<h;++row) {
            auto *line=reinterpret_cast<QRgb *>(screen.scanLine(y+row))+x;
            for (int col=0;col<w;++col) line[col]=pixel(p+1+4*(qsizetype(row)*w+col));
        }
        return int(need);
    }
    qsizetype k=1;
    QRgb background=current.background,foreground=current.foreground;
    if (kind&2) {if (size<k+4) return 0;background=pixel(p+k);k+=4;}
    if (kind&4) {if (size<k+4) return 0;foreground=pixel(p+k);k+=4;}
    int count=0;
    if (kind&8) {if (size<k+1) return 0;count=p[k++];}
    const int each=kind&16?6:2;
    if (size<k+qsizetype(count)*each) return 0;
    // The colors carry over to the following tiles of this rectangle.
    current.background=background;current.foreground=foreground;
    fill(x,y,w,h,background);
    for (int i=0;i<count;++i) {
        QRgb color=foreground;
        if (kind&16) {color=pixel(p+k);k+=4;}
        const int sx=p[k]>>4,sy=p[k]&15,sw=(p[k+1]>>4)+1,sh=(p[k+1]&15)+1;
        k+=2;
        if (sx+sw>w || sy+sh>h) {fail(tr("A Hextile rectangle lies outside its tile."));return -1;}
        if (!charge(sw*sh)) return -1;
        fill(x+sx,y+sy,sw,sh,color);
    }
    return int(k);
}
bool VncSession::hextile() {
    const int columns=(current.w+15)/16,count=columns*((current.h+15)/16);
    const qsizetype before=at;
    while (current.tile<count) {
        const int tx=current.tile%columns*16,ty=current.tile/columns*16;
        const int used=hextileTile(peek(),available(),current.x+tx,current.y+ty,std::min(16,current.w-tx),std::min(16,current.h-ty));
        if (used<0) return false;
        if (!used) return at!=before;
        consume(used);
        ++current.tile;
    }
    finishRect();
    return true;
}
#ifdef FLUX_VNC_ZLIB
bool VncSession::zrle() {
    if (available()<4) return false;
    const quint32 size=u32(0);
    // Four bytes for each pixel and room for palettes bound what a tile can need.
    const qint64 tiles=qint64((current.w+63)/64)*((current.h+63)/64);
    const qint64 most=qint64(current.w)*current.h*5+tiles*512+1024;
    if (qint64(size)>most+most/64+4096) return fail(tr("A ZRLE rectangle is larger than its area allows."));
    if (available()<4+qsizetype(size)) return false;
    auto &z=inflater->z;
    if (!inflater->started) {
        if (inflateInit(&z)!=Z_OK) return fail(tr("Cannot start ZRLE decompression."));
        inflater->started=true;
    }
    // One zlib stream runs through the whole session, and so does the room for what comes out.
    auto &out=inflater->out;
    if (out.size()>(4<<20)) out.clear();
    qsizetype made=0;
    z.next_in=const_cast<uchar *>(peek()+4);
    z.avail_in=uInt(size);
    for (;;) {
        auto room=qsizetype(std::min<qint64>(most,out.size()));
        if (made==room) {
            if (room>=most) return fail(tr("A ZRLE rectangle expands beyond its area."));
            room=qsizetype(std::min<qint64>(most,std::max<qint64>(65536,qint64(room)*2)));
            if (out.size()<room) out.resize(room);
        }
        z.next_out=reinterpret_cast<uchar *>(out.data())+made;
        z.avail_out=uInt(room-made);
        const int result=::inflate(&z,Z_SYNC_FLUSH);
        made=room-qsizetype(z.avail_out);
        if (result==Z_STREAM_END) {inflateReset(&z);break;}
        if (result==Z_BUF_ERROR) break;
        if (result!=Z_OK) return fail(tr("The VNC server sent damaged ZRLE data (zlib %1: %2).").arg(result).arg(z.msg?z.msg:"no message"));
        if (!z.avail_in && z.avail_out) break;
    }
    if (z.avail_in) return fail(tr("The VNC server sent damaged ZRLE data (%1 of %2 bytes left, %3 out).").arg(z.avail_in).arg(size).arg(made));
    if (!zrleTiles(reinterpret_cast<const uchar *>(out.constData()),made)) return false;
    consume(4+qsizetype(size));
    finishRect();
    return true;
}
bool VncSession::zrleTiles(const uchar *p,qsizetype size) {
    qsizetype k=0;
    const auto have=[&](qsizetype n){return size-k>=n;};
    const auto bad=[this](const char *why){return fail(tr("The VNC server sent invalid ZRLE data (%1).").arg(why));};
    auto *base=reinterpret_cast<QRgb *>(screen.bits());
    const qsizetype stride=screen.bytesPerLine()/4;
    // ZRLE colors leave out the unused byte.
    const auto color=[](const uchar *c){return 0xff000000u|c[0]|uint(c[1])<<8|uint(c[2])<<16;};
    QRgb palette[128];
    for (int ty=0;ty<current.h;ty+=64) for (int tx=0;tx<current.w;tx+=64) {
        const int w=std::min(64,current.w-tx),h=std::min(64,current.h-ty),area=w*h;
        QRgb *line=base+qsizetype(current.y+ty)*stride+current.x+tx;
        if (!have(1)) return bad("truncated");
        const int kind=p[k++];
        if (!kind) {
            if (!have(qsizetype(area)*3)) return bad("truncated");
            for (int y=0;y<h;++y,line+=stride) for (int x=0;x<w;++x,k+=3) line[x]=color(p+k);
        } else if (kind==1) {
            if (!have(3)) return bad("truncated");
            fill(current.x+tx,current.y+ty,w,h,color(p+k));
            k+=3;
        } else if (kind<=16) {
            if (!have(qsizetype(kind)*3)) return bad("truncated");
            for (int i=0;i<kind;++i,k+=3) palette[i]=color(p+k);
            const int bits=kind==2?1:kind<=4?2:4,row=(w*bits+7)/8;
            if (!have(qsizetype(row)*h)) return bad("truncated");
            for (int y=0;y<h;++y,k+=row,line+=stride) for (int x=0;x<w;++x) {
                const int bit=x*bits,index=p[k+bit/8]>>(8-bits-bit%8)&((1<<bits)-1);
                if (index>=kind) return bad("palette");
                line[x]=palette[index];
            }
        } else if (kind==128 || kind>=130) {
            const int colors=kind==128?0:kind-128;
            if (!have(qsizetype(colors)*3)) return bad("truncated");
            for (int i=0;i<colors;++i,k+=3) palette[i]=color(p+k);
            for (int left=area,x=0;left>0;) {
                QRgb c;
                bool repeated=true;
                if (colors) {
                    if (!have(1)) return bad("truncated");
                    const int index=p[k]&127;
                    repeated=p[k++]&128;
                    if (index>=colors) return bad("palette");
                    c=palette[index];
                } else {
                    if (!have(3)) return bad("truncated");
                    c=color(p+k);
                    k+=3;
                }
                // A run is one more than the sum of its length bytes.
                int run=1;
                for (int more=255;repeated && more==255;) {
                    if (!have(1)) return bad("truncated");
                    more=p[k++];
                    run+=more;
                    if (run>left) return bad("run");
                }
                if (run>left) return bad("run");
                left-=run;
                // It goes on in the next row of the tile.
                while (run) {
                    const int part=std::min(run,w-x);
                    std::fill_n(line+x,part,c);
                    run-=part;x+=part;
                    if (x==w) {x=0;line+=stride;}
                }
            }
        } else return bad("subencoding");
    }
    return k==size || bad("trailing data");
}
#else
bool VncSession::zrle() {return fail(tr("ZRLE is unavailable in this build."));}
bool VncSession::zrleTiles(const uchar *,qsizetype) {return false;}
#endif
bool VncSession::cursor() {
    const int w=current.w,h=current.h;
    if (w>maxCursor || h>maxCursor) return fail(tr("The VNC server sent an oversized pointer."));
    const qsizetype colors=qsizetype(w)*h*4,row=(w+7)/8,mask=row*h;
    if (available()<colors+mask) return false;
    QImage shape;
    if (w && h) {
        shape=QImage(w,h,QImage::Format_ARGB32);
        const uchar *p=peek(),*bits=p+colors;
        for (int y=0;y<h;++y) {
            auto *line=reinterpret_cast<QRgb *>(shape.scanLine(y));
            for (int x=0;x<w;++x) line[x]=(bits[y*row+x/8]>>(7-x%8)&1)?pixel(p+4*(qsizetype(y)*w+x)):0;
        }
    }
    const QPoint hot(std::min(current.x,std::max(0,w-1)),std::min(current.y,std::max(0,h-1)));
    consume(colors+mask);
    finishRect();
    emit cursorChanged(shape,hot);
    return true;
}
void VncSession::finishRect() {
    const bool drawn=current.encoding!=CursorShape && current.encoding!=DesktopSize && current.w && current.h;
    const QRect area(current.x,current.y,current.w,current.h);
    current.active=false;
    if (drawn) emit updated(area);
    if (--rects==0) finishUpdate();
}
void VncSession::finishUpdate() {
    yielding=true;
    emit refreshed();
    const bool asked=std::exchange(quick,arriving.elapsed()<40);
    // What was asked for no longer covers a screen of another size.
    if (!asked || fullNext) {waiting=false;requestLater();}
}
// A few bytes can ask for a lot of drawing, such as a full-screen copy or RRE
// piece, so the drawing of one update is bounded by the screen it draws on.
bool VncSession::charge(qint64 pixels) {
    drawn+=pixels;
    return drawn<=overdraw*largest+(1<<20) || fail(tr("The VNC server sent an update that draws its screen over many times."));
}
void VncSession::key(quint32 sym,bool down) {
    if (stage!=Stage::Live || !sym) return;
    QByteArray m(8,0);
    m[0]=4;m[1]=char(down);
    qToBigEndian<quint32>(sym,m.data()+4);
    send(m);
}
void VncSession::pointer(QPoint position,int buttons) {
    if (stage!=Stage::Live) return;
    QByteArray m(6,0);
    m[0]=5;m[1]=char(buttons&127);
    qToBigEndian<quint16>(quint16(std::clamp(position.x(),0,screen.width()-1)),m.data()+2);
    qToBigEndian<quint16>(quint16(std::clamp(position.y(),0,screen.height()-1)),m.data()+4);
    send(m);
}
void VncSession::sendCut(quint32 flags,const QByteArray &rest) {
    QByteArray m(12,0);
    m[0]=6;
    qToBigEndian<quint32>(0u-quint32(4+rest.size()),m.data()+4);
    qToBigEndian<quint32>(flags,m.data()+8);
    send(m+rest);
}
void VncSession::provideCut() {
    auto text=offered.toUtf8();
    text.replace('\n',"\r\n");text.append('\0');
    QByteArray plain(4,0);
    qToBigEndian<quint32>(quint32(text.size()),plain.data());
    // qCompress puts the size before the zlib stream.
    sendCut(CutProvide|CutText,qCompress(plain+text).mid(4));
}
#ifdef FLUX_VNC_ZLIB
bool VncSession::extendedCut(const QByteArray &body) {
    const auto flags=qFromBigEndian<quint32>(body.constData());
    if (flags&CutCaps) {
        // It says what it takes. Say the same, with the largest text to send unasked.
        extended=flags&CutText;
        // The sizes follow in the order of the formats, and text is the first.
        unasked=extended && (flags&CutProvide) && body.size()>=8?qFromBigEndian<quint32>(body.constData()+4):0;
        QByteArray size(4,0);
        if (extended) sendCut(CutCaps|CutRequest|CutPeek|CutNotify|CutProvide|CutText,size);
        return true;
    }
    if (!extended) return true;
    if (flags&CutNotify) {
        if ((flags&CutText) && sharing) sendCut(CutRequest|CutText);
        return true;
    }
    if (flags&CutPeek) {sendCut(CutNotify|(offered.isEmpty()?0u:quint32(CutText)));return true;}
    if (flags&CutRequest) {
        if ((flags&CutText) && !offered.isEmpty()) provideCut();
        return true;
    }
    if (!(flags&CutProvide) || !(flags&CutText)) return true;
    z_stream z{};
    if (inflateInit(&z)!=Z_OK) return true;
    QByteArray plain(4+4*qsizetype(maxText)+1,Qt::Uninitialized);
    z.next_in=reinterpret_cast<Bytef *>(const_cast<char *>(body.constData()+4));z.avail_in=uInt(body.size()-4);
    z.next_out=reinterpret_cast<Bytef *>(plain.data());z.avail_out=uInt(plain.size());
    const int result=inflate(&z,Z_SYNC_FLUSH);
    plain.truncate(plain.size()-qsizetype(z.avail_out));
    inflateEnd(&z);
    if ((result!=Z_OK && result!=Z_STREAM_END && result!=Z_BUF_ERROR) || plain.size()<4) return fail(tr("The VNC server sent invalid clipboard text."));
    const auto size=qFromBigEndian<quint32>(plain.constData());
    if (size>quint32(4*maxText)) return true; // More than anyone pastes.
    if (qsizetype(size)>plain.size()-4) return fail(tr("The VNC server sent invalid clipboard text."));
    auto text=QString::fromUtf8(plain.constData()+4,size);
    if (const auto end=text.indexOf(QChar::Null);end>=0) text.truncate(end);
    text.replace("\r\n","\n");
    if (sharing) emit clipboard(text);
    return true;
}
#endif
void VncSession::cutText(const QString &text) {
    if (stage!=Stage::Live) return;
    if (extended) {
        offered=text.left(maxText);offered.replace("\r\n","\n");
        // Then it is there before a paste that follows. A server that asks
        // first does so when a program there pastes, and waits for it.
        if (offered.size()*3+1<=qsizetype(unasked)) return provideCut();
        return sendCut(CutNotify|CutText);
    }
    // RFB clipboard text is Latin-1 with plain line feeds.
    QString plain=text.left(maxText);
    plain.replace("\r\n","\n");
    QByteArray latin;
    latin.reserve(plain.size());
    for (const QChar c:plain) latin+=c.unicode()<256?char(c.unicode()):'?';
    QByteArray m(8,0);
    m[0]=6;
    qToBigEndian<quint32>(quint32(latin.size()),m.data()+4);
    send(m+latin);
}
void VncSession::ctrlAltDel() {
    for (quint32 sym:{0xffe3u,0xffe9u,0xffffu}) key(sym,true);
    for (quint32 sym:{0xffffu,0xffe9u,0xffe3u}) key(sym,false);
}
quint32 VncSession::keysym(int key,const QString &text,Qt::KeyboardModifiers modifiers) {
#ifdef Q_OS_MACOS
    // Qt calls Command the control key. Keep physical keys: Command is the
    // super key elsewhere, and Control stays Control.
    const bool command=!QCoreApplication::testAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
#else
    const bool command=false;
#endif
    if (modifiers&Qt::KeypadModifier) {
        if (key>=Qt::Key_0 && key<=Qt::Key_9) return 0xffb0+quint32(key-Qt::Key_0);
        switch (key) {
        case Qt::Key_Period: case Qt::Key_Comma: return 0xffae;
        case Qt::Key_Slash: return 0xffaf;
        case Qt::Key_Asterisk: return 0xffaa;
        case Qt::Key_Minus: return 0xffad;
        case Qt::Key_Plus: return 0xffab;
        case Qt::Key_Enter: case Qt::Key_Return: return 0xff8d;
        case Qt::Key_Equal: return 0xffbd;
        default: break; // Keypad navigation keys act as themselves.
        }
    }
    switch (key) {
    case Qt::Key_Backspace: return 0xff08;
    case Qt::Key_Tab: case Qt::Key_Backtab: return 0xff09;
    case Qt::Key_Return: return 0xff0d;
    case Qt::Key_Enter: return 0xff8d;
    case Qt::Key_Escape: return 0xff1b;
    case Qt::Key_Insert: return 0xff63;
    case Qt::Key_Delete: return 0xffff;
    case Qt::Key_Pause: return 0xff13;
    case Qt::Key_Print: return 0xff61;
    case Qt::Key_SysReq: return 0xff15;
    case Qt::Key_Clear: return 0xff0b;
    case Qt::Key_Home: return 0xff50;
    case Qt::Key_End: return 0xff57;
    case Qt::Key_Left: return 0xff51;
    case Qt::Key_Up: return 0xff52;
    case Qt::Key_Right: return 0xff53;
    case Qt::Key_Down: return 0xff54;
    case Qt::Key_PageUp: return 0xff55;
    case Qt::Key_PageDown: return 0xff56;
    case Qt::Key_Shift: return 0xffe1;
    case Qt::Key_Control: return command?0xffeb:0xffe3;
    case Qt::Key_Meta: return command?0xffe3:0xffeb;
    case Qt::Key_Alt: return 0xffe9;
    case Qt::Key_AltGr: return 0xfe03;
    case Qt::Key_CapsLock: return 0xffe5;
    case Qt::Key_NumLock: return 0xff7f;
    case Qt::Key_ScrollLock: return 0xff14;
    case Qt::Key_Menu: return 0xff67;
    case Qt::Key_Super_L: return 0xffeb;
    case Qt::Key_Super_R: return 0xffec;
    case Qt::Key_Help: return 0xff6a;
    default: break;
    }
    if (key>=Qt::Key_F1 && key<=Qt::Key_F35) return quint32(key-Qt::Key_F1)+0xffbe;
    // The character the key typed. Beyond Latin-1, X11 marks Unicode symbols.
    char32_t code=0;
    if (text.size()==1) code=text[0].unicode();
    else if (text.size()==2 && text[0].isHighSurrogate() && text[1].isLowSurrogate()) code=QChar::surrogateToUcs4(text[0],text[1]);
    if ((code>=0x20 && code<0x7f) || (code>=0xa0 && code<=0xff)) return quint32(code);
    if (code>0xff && code<=0x10ffff && !(code>=0xd800 && code<=0xdfff)) return 0x01000000u|quint32(code);
    // Shortcuts type control characters. Send the key they were made with.
    if (key>=Qt::Key_A && key<=Qt::Key_Z) return quint32(modifiers&Qt::ShiftModifier?key:key+0x20);
    if ((key>=0x20 && key<0x7f) || (key>=0xa0 && key<=0xff)) return quint32(key);
    return 0;
}
class VncView final : public QWidget {
public:
    VncView(VncSession *session,QWidget *parent) : QWidget(parent),link(session) {
        setFocusPolicy(Qt::StrongFocus);setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setAccessibleName(tr("Remote screen"));
    }
    std::function<void()> beforePaste;
    bool fit=true,viewOnly=false;
    // Where the remote screen appears in this widget.
    QRectF target() const {
        const auto &image=link->framebuffer();
        if (image.isNull()) return {};
        if (!fit) return QRectF(QPointF(0,0),QSizeF(image.size()));
        const auto scaled=QSizeF(image.size()).scaled(QSizeF(size()),Qt::KeepAspectRatio);
        return QRectF(QPointF((width()-scaled.width())/2,(height()-scaled.height())/2),scaled);
    }
    QPoint remote(QPointF at) const {
        const auto box=target();
        const auto &image=link->framebuffer();
        if (box.isEmpty()) return {};
        return QPoint(int((at.x()-box.x())*image.width()/box.width()),int((at.y()-box.y())*image.height()/box.height()));
    }
    void changed(QRect area) {
        const auto box=target();
        const auto &image=link->framebuffer();
        if (box.isEmpty() || image.isNull()) return update();
        const double sx=box.width()/image.width(),sy=box.height()/image.height();
        update(QRectF(box.x()+area.x()*sx,box.y()+area.y()*sy,area.width()*sx,area.height()*sy).toAlignedRect().adjusted(-1,-1,1,1));
    }
    void shape(const QImage &image,QPoint hot) {
        pointerImage=image;pointerHot=hot;shaped=true;
        showPointer();
    }
    void showPointer() {
        if (viewOnly || !link->live() || !shaped) return setCursor(Qt::ArrowCursor);
        if (pointerImage.isNull()) return setCursor(Qt::BlankCursor);
        const auto box=target();
        const double scale=std::clamp(box.isEmpty()?1.0:box.width()/link->framebuffer().width(),0.25,4.0);
        const auto image=pointerImage.scaled(std::max(1,int(pointerImage.width()*scale)),std::max(1,int(pointerImage.height()*scale)),
                                             Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
        setCursor(QCursor(QPixmap::fromImage(image),int(pointerHot.x()*scale),int(pointerHot.y()*scale)));
    }
    void releaseAll() {
        for (const auto sym:std::as_const(held)) link->key(sym,false);
        held.clear();
        if (buttons) {buttons=0;link->pointer(last,0);}
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        QPainter p(this);
        p.fillRect(event->rect(),QColor(20,20,20));
        const auto &image=link->framebuffer();
        if (image.isNull()) return;
        const auto box=target();
        if (fit) {
            p.setRenderHint(QPainter::SmoothPixmapTransform,box.width()<image.width());
            p.drawImage(box,image);
        } else p.drawImage(event->rect(),image,event->rect());
    }
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        if (shaped) showPointer();
    }
    bool event(QEvent *event) override {
        if (!viewOnly && event->type()==QEvent::ShortcutOverride) {event->accept();return true;}
        // Tab belongs to the remote computer, not to focus navigation.
        if (!viewOnly && event->type()==QEvent::KeyPress) {
            auto *key=static_cast<QKeyEvent *>(event);
            if (key->key()==Qt::Key_Tab || key->key()==Qt::Key_Backtab) {keyPressEvent(key);return true;}
        }
        return QWidget::event(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (viewOnly) return QWidget::keyPressEvent(event);
        const auto id=identity(event);
        // A held key keeps its symbol, even if a modifier changed meanwhile.
        auto sym=held.value(id);
        if (!sym) sym=VncSession::keysym(event->key(),event->text(),event->modifiers());
        if (!sym) return;
        held.insert(id,sym);
        // Ctrl+V, Command+V or Shift+Insert pastes what is on the clipboard here.
        if ((event->key()==Qt::Key_V && event->modifiers()&(Qt::ControlModifier|Qt::MetaModifier)) ||
            (event->key()==Qt::Key_Insert && event->modifiers()&Qt::ShiftModifier)) if (beforePaste) beforePaste();
        link->key(sym,true);
    }
    void keyReleaseEvent(QKeyEvent *event) override {
        if (viewOnly) return QWidget::keyReleaseEvent(event);
        if (event->isAutoRepeat()) return;
        if (const auto sym=held.take(identity(event))) link->key(sym,false);
    }
    void focusOutEvent(QFocusEvent *event) override {
        releaseAll();
        QWidget::focusOutEvent(event);
    }
    void mousePressEvent(QMouseEvent *event) override {mouse(event,true);}
    void mouseReleaseEvent(QMouseEvent *event) override {mouse(event,false);}
    void mouseMoveEvent(QMouseEvent *event) override {
        if (viewOnly) return;
        last=remote(event->position());
        link->pointer(last,buttons);
    }
    void wheelEvent(QWheelEvent *event) override {
        // Watching only, so let the surrounding area scroll instead.
        if (viewOnly) return event->ignore();
        wheel+=event->angleDelta();
        last=remote(event->position());
        const auto click=[this](int bit){link->pointer(last,buttons|bit);link->pointer(last,buttons);};
        for (;wheel.y()>=120;wheel.ry()-=120) click(VncSession::WheelUp);
        for (;wheel.y()<=-120;wheel.ry()+=120) click(VncSession::WheelDown);
        for (;wheel.x()>=120;wheel.rx()-=120) click(VncSession::WheelLeft);
        for (;wheel.x()<=-120;wheel.rx()+=120) click(VncSession::WheelRight);
        event->accept();
    }
private:
    static quint64 identity(QKeyEvent *event) {
        return event->nativeScanCode()?(quint64(1)<<40)|event->nativeScanCode():quint64(quint32(event->key()));
    }
    void mouse(QMouseEvent *event,bool down) {
        if (viewOnly) return;
        const int bit=event->button()==Qt::LeftButton?VncSession::Left:event->button()==Qt::MiddleButton?VncSession::Middle:
                      event->button()==Qt::RightButton?VncSession::Right:0;
        if (!bit) return;
        if (down) setFocus(Qt::MouseFocusReason);
        buttons=down?buttons|bit:buttons&~bit;
        last=remote(event->position());
        link->pointer(last,buttons);
    }
    VncSession *link;
    QHash<quint64,quint32> held;
    QImage pointerImage;
    QPoint pointerHot,last,wheel;
    int buttons=0;
    bool shaped=false;
};
VncWindow::VncWindow(const QString &hostName,quint16 port,QWidget *parent) : QWidget(parent,Qt::Window),host(hostName),
    place(hostName.toLower()+':'+QString::number(port)) {
    setWindowTitle(tr("VNC · %1").arg(host));setObjectName("vnc");
    if (auto *where=QGuiApplication::primaryScreen()) resize(QSize(1120,740).boundedTo(where->availableSize()*9/10));
    link=new VncSession(this);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(12,10,12,10);v->setSpacing(8);
    auto *top=new QHBoxLayout;v->addLayout(top);
    heading=new QLabel(host);heading->setObjectName("heading");heading->setTextFormat(Qt::PlainText);top->addWidget(heading,1);
    watch=new QCheckBox(tr("View only"));top->addWidget(watch);
    clip=new QCheckBox(tr("Share clipboard"));top->addWidget(clip);
    clip->setToolTip(tr("New copied text goes to the other clipboard while this is on. FluxDesk remembers your choice for this computer."));
    // A settings profile of this computer can turn clipboard sharing off.
    if (Managed::denied("clipboardSync")) {clip->setEnabled(false);clip->setToolTip(tr("Set by your workspace."));}
    scale=new QPushButton(tr("Actual size"));top->addWidget(scale);
    keys=new QPushButton(tr("Ctrl+Alt+Del"));top->addWidget(keys);
    forget=new QPushButton(tr("Forget saved identity"));top->addWidget(forget);forget->hide();
    forget->setToolTip(tr("Only if the computer's certificate or key was replaced on purpose."));
    leave=new QPushButton(tr("Disconnect"));top->addWidget(leave);
    // Keyboard focus stays on the remote screen.
    for (QWidget *w:{static_cast<QWidget *>(watch),static_cast<QWidget *>(clip),static_cast<QWidget *>(scale),
                     static_cast<QWidget *>(keys),static_cast<QWidget *>(forget),static_cast<QWidget *>(leave)}) w->setFocusPolicy(Qt::NoFocus);
    keys->setEnabled(false);
    // Shown once the session tells how it is protected.
    banner=new QLabel;banner->setObjectName("warning");banner->setWordWrap(true);banner->setTextFormat(Qt::PlainText);banner->hide();
    v->addWidget(banner);
    area=new QScrollArea;area->setFrameShape(QFrame::NoFrame);area->setAlignment(Qt::AlignCenter);
    display=new VncView(link,area);
    area->setWidget(display);area->setWidgetResizable(true);
    v->addWidget(area,1);
    status=new QLabel(tr("Connecting to %1…").arg(host));status->setObjectName("note");status->setTextFormat(Qt::PlainText);
    auto *foot=new QHBoxLayout;v->addLayout(foot);foot->addWidget(status,1);foot->addWidget(parts::label(brand::madeBy(),"maker"));
    // What this address offered before. Less ends the session, and so does a
    // certificate or key other than the one the user trusted.
    const auto known=QSettings().value("vncSecurity").toMap().value(place).toMap();
    link->setMinimum(VncSession::Protection(std::clamp(known.value("level").toInt(),0,2)));
    link->setPinned(QByteArray::fromHex(known.value("identity").toByteArray()));
    link->setConfirmUnencrypted(!protectedPath(host));
    connect(link,&VncSession::needsCredentials,this,&VncWindow::credentials);
    connect(link,&VncSession::unencrypted,this,&VncWindow::confirmUnencrypted);
    connect(link,&VncSession::untrusted,this,&VncWindow::confirmIdentity);
    const auto connected=[this](QSize size){
        const auto how=link->security();
        status->setText(QString("Connected · %1 × %2").arg(size.width()).arg(size.height())+(how.isEmpty()?QString():" · "+how));
    };
    // Protection proven during the handshake counts even if the sign-in failed.
    // It is saved once signed in, so a session that never closes properly still counts.
    const auto record=[this]{
        const int level=int(link->protection());
        if (level>QSettings().value("vncSecurity").toMap().value(place).toMap().value("level").toInt()) remember("level",level);
    };
    connect(link,&VncSession::ready,this,[this,connected,record](QSize size,QString name){
        record();
        heading->setText(name.isEmpty()?host:name+"  ·  "+host);
        setWindowTitle("VNC · "+(name.isEmpty()?host:name));
        connected(size);
        const auto level=link->protection();
        if (level==VncSession::Protection::Encrypted)
            banner->setText(tr("Encrypted, but this computer's identity is not verified. That stops eavesdropping, "
                            "not someone who can intercept the connection."));
        else banner->setText(tr("Not encrypted. VNC sends the screen, keystrokes and clipboard as they are. "
                             "Use it only inside a VPN or through an SSH tunnel to 127.0.0.1."));
        banner->setVisible(level==VncSession::Protection::Encrypted || (level==VncSession::Protection::None && !protectedPath(host)));
        keys->setEnabled(!watch->isChecked());
        layoutView();
        display->setFocus();
    });
    connect(link,&VncSession::resized,this,[this,connected](QSize size){
        connected(size);
        layoutView();
    });
    connect(link,&VncSession::updated,display,[this](QRect changed){display->changed(changed);});
    connect(link,&VncSession::cursorChanged,display,[this](QImage image,QPoint hot){display->shape(image,hot);});
    connect(link,&VncSession::clipboard,this,[this](QString text){
        if (!clip->isChecked() || text.isEmpty()) return;
        LocalClipboard::shared().place(ClipboardText{text,{}}.mime(),this);
        agreed=LocalClipboard::shared().revision();
    });
    LocalClipboard::shared().watch(this);
    before=LocalClipboard::shared().revision();
    // What is copied while another window is in use follows when this one is.
    connect(&LocalClipboard::shared(),&LocalClipboard::changed,this,[this]{if (isActiveWindow()) shareClipboard();});
    display->beforePaste=[this]{shareClipboard(true);};
    connect(link,&VncSession::closed,this,[this,record](QString why){
        ended=true;
        record();
        forget->setVisible(link->identityChanged());
        status->setText(why.isEmpty()?tr("Disconnected."):why);
        for (QWidget *w:{static_cast<QWidget *>(keys),static_cast<QWidget *>(watch),static_cast<QWidget *>(clip)}) w->setEnabled(false);
        leave->setText(tr("Close"));
        display->viewOnly=true;
        display->showPointer();
    });
    connect(watch,&QCheckBox::toggled,this,&VncWindow::setViewOnly);
    connect(clip,&QCheckBox::toggled,this,[this](bool on){link->setClipboardSharing(on);});
    connect(clip,&QCheckBox::clicked,this,[this](bool on){
        remember("noClipboard",!on);
        if (on) shareClipboard();
    });
    clip->setChecked(clip->isEnabled() && !QSettings().value("vncSecurity").toMap().value(place).toMap().value("noClipboard").toBool());
    connect(scale,&QPushButton::clicked,this,[this]{setFit(!fit);});
    connect(keys,&QPushButton::clicked,link,&VncSession::ctrlAltDel);
    connect(leave,&QPushButton::clicked,this,[this]{
        if (ended) close();
        else link->close();
    });
    connect(forget,&QPushButton::clicked,this,[this]{
        if (QMessageBox::warning(this,tr("Forget saved identity"),
            tr("Forget the certificate or key and the encryption that FluxDesk remembers for %1?\n\n"
            "Do this only if you know that the computer's certificate or key was replaced. The next connection asks you "
            "to check the new fingerprint.").arg(place),QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        QSettings prefs;
        auto all=prefs.value("vncSecurity").toMap();
        all.remove(place);
        prefs.setValue("vncSecurity",all);
        forget->hide();
        status->setText(tr("Forgotten. Open VNC again to check the computer's new identity."));
    });
    link->open(host,port);
}
VncWindow::~VncWindow() {ui::silenceDialogs(this);}
VncWindow *VncWindow::open(const QString &host,quint16 port,QWidget *) {
    // The session asks before signing in without encryption, once it knows what the computer offers.
    auto *window=new VncWindow(host,port);
    // It deletes itself, but not under a question that is open, see closeEvent().
    window->show();window->raise();window->activateWindow();
    return window;
}
bool VncWindow::protectedPath(const QString &host) {
    const QHostAddress address(host);
    return !host.compare("localhost",Qt::CaseInsensitive) || (!address.isNull() && address.isLoopback());
}
QWidget *VncWindow::view() const {return display;}
void VncWindow::setViewOnly(bool on) {
    if (watch->isChecked()!=on) {
        const QSignalBlocker block(watch);
        watch->setChecked(on);
    }
    if (on) display->releaseAll();
    display->viewOnly=on;
    // While watching, the server draws its pointer into the picture.
    link->setLocalCursor(!on);
    keys->setEnabled(!on && link->live());
    display->showPointer();
}
void VncWindow::setFit(bool on) {
    fit=on;display->fit=on;
    scale->setText(on?tr("Actual size"):tr("Fit to window"));
    layoutView();
}
void VncWindow::layoutView() {
    if (fit) {
        area->setWidgetResizable(true);
        display->setMinimumSize(0,0);display->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
    } else {
        area->setWidgetResizable(false);
        const auto size=link->framebuffer().size();
        display->setFixedSize(size.isEmpty()?QSize(1,1):size);
    }
    display->update();
    display->showPointer();
}
void VncWindow::credentials(bool user) {
    const QPointer<QObject> here(this);
    QString name,password;
    bool ok=false;
    // Anonymous TLS hides the sign-in from eavesdroppers, not from someone in the middle.
    const QString exposed=link->protection()==VncSession::Protection::Encrypted?
        tr(" The computer's identity is not verified, so someone who intercepts the connection could receive this sign-in."):QString();
    if (user) {
        QDialog dialog(this);dialog.setWindowTitle(tr("Sign in to %1").arg(host));
        auto *form=new QFormLayout(&dialog);
        auto *note=new QLabel(tr("This computer asks for an account name and password. Nothing is saved.%1").arg(exposed));
        note->setWordWrap(true);note->setTextFormat(Qt::PlainText);form->addRow(note);
        auto *account=new QLineEdit(qEnvironmentVariable("USER",qEnvironmentVariable("USERNAME")));form->addRow(tr("Account"),account);
        auto *secret=new QLineEdit;secret->setEchoMode(QLineEdit::Password);form->addRow(tr("Password"),secret);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);form->addRow(buttons);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        secret->setFocus();
        ok=dialog.exec()==QDialog::Accepted;
        name=account->text();password=secret->text();
    } else {
        password=QInputDialog::getText(this,tr("VNC password"),tr("VNC password for %1. Nothing is saved.%2").arg(host,exposed),QLineEdit::Password,{},&ok);
    }
    if (!here) return; // The window went while the question was open.
    if (!ok) return link->close(tr("Sign-in cancelled."));
    status->setText(tr("Signing in…"));
    link->authenticate(name,password);
}
void VncWindow::confirmUnencrypted() {
    QMessageBox box(QMessageBox::Warning,tr("Unencrypted VNC connection"),
        tr("%1 offers VNC only without encryption. Anyone on the network path between the two computers can watch the screen "
        "and what you type, and can try to work out a VNC password from what they capture.\n\n"
        "Continue only inside a VPN or a private network you trust. To protect the session, turn on VeNCrypt with TLS on that "
        "computer, or forward the VNC port through an SSH tunnel and connect to 127.0.0.1 instead.").arg(host),QMessageBox::Cancel,this);
    box.setTextFormat(Qt::PlainText);
    auto *go=box.addButton(tr("Connect inside my VPN"),QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    const QPointer<QObject> here(this);
    box.exec();
    if (here) link->allowUnencrypted(box.clickedButton()==go);
}
void VncWindow::confirmIdentity(const QByteArray &fingerprint,const QString &details) {
    // The details come from the server, so they stay plain text.
    QMessageBox box(QMessageBox::Warning,tr("Check the computer's identity"),
        tr("Nothing on this computer vouches that you reached %1. Compare the fingerprint below with the one shown on that "
        "computer, and continue only if they match. FluxDesk then remembers it for %2 and refuses a different one.").arg(host,place)+"\n\n"+details,
        QMessageBox::Cancel,this);
    box.setTextFormat(Qt::PlainText);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *go=box.addButton(tr("Trust and connect"),QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    const QPointer<QObject> here(this);
    box.exec();
    if (!here) return;
    const bool yes=box.clickedButton()==go;
    if (yes) remember("identity",QString::fromLatin1(fingerprint.toHex()));
    link->trust(yes);
}
void VncWindow::remember(const QString &field,const QVariant &value) {
    QSettings prefs;
    auto all=prefs.value("vncSecurity").toMap();
    auto entry=all.value(place).toMap();
    entry.insert(field,value);
    all.insert(place,entry);
    prefs.setValue("vncSecurity",all);
}
void VncWindow::shareClipboard(bool pasting) {
    if (!clip->isChecked() || !link->live()) return;
    const auto revision=LocalClipboard::shared().revision();
    if (revision==agreed || (!pasting && revision==before)) return;
    ClipboardContents::Kept why;
    // Passwords go only with a paste, and FluxDesk invitations never.
    const auto text=ClipboardContents::take(QGuiApplication::clipboard()->mimeData(),false,true,pasting && revision!=before,why).text.text;
    if (text.isEmpty()) return;
    agreed=revision;
    link->cutText(text);
}
void VncWindow::changeEvent(QEvent *event) {
    if (event->type()==QEvent::ActivationChange && isActiveWindow()) shareClipboard();
    if (event->type()==QEvent::WindowStateChange) link->setPaused(isMinimized());
    QWidget::changeEvent(event);
}
void VncWindow::showEvent(QShowEvent *event) {
    link->setPaused(isMinimized());
    QWidget::showEvent(event);
}
void VncWindow::hideEvent(QHideEvent *event) {
    link->setPaused(true);
    QWidget::hideEvent(event);
}
void VncWindow::closeEvent(QCloseEvent *event) {
    link->close();
    QWidget::closeEvent(event);
    if (event->isAccepted()) ui::discard(this);
}
}
