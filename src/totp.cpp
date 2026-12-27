#include "totp.h"
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QUrl>
#include <QtEndian>
#include <openssl/crypto.h>

namespace flux::Totp {
namespace {constexpr char letters[]="ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";}
QByteArray create() {
    QByteArray key(size,Qt::Uninitialized);
    auto *words=reinterpret_cast<quint32 *>(key.data());
    QRandomGenerator::system()->generate(words,words+size/4);
    return key;
}
QString text(const QByteArray &key) {
    QString result;
    quint32 bits=0;
    int have=0,count=0;
    const auto put=[&](int value) {
        if (count && count%4==0) result+=' ';
        result+=QLatin1Char(letters[value]);++count;
    };
    for (const auto c:key) {
        bits=bits<<8|quint8(c);have+=8;
        while (have>=5) {put(bits>>(have-5)&31);have-=5;}
    }
    if (have) put(bits<<(5-have)&31);
    return result;
}
QByteArray parse(const QString &text) {
    QByteArray key;
    quint32 bits=0;
    int have=0;
    for (const auto c:text.toUpper()) {
        if (c==' ' || c=='-' || c=='=') continue;
        const auto *at=c.unicode()<128 && c.unicode()?strchr(letters,c.toLatin1()):nullptr;
        if (!at || key.size()>64) return {};
        bits=(bits<<5|quint32(at-letters))&0xffff;have+=5;
        if (have>=8) {key+=char(bits>>(have-8));have-=8;}
    }
    return key.size()>=16?key:QByteArray();
}
QString address(const QByteArray &key,const QString &computer) {
    // Letters of other scripts take up to twelve characters each. The picture holds 213 in all, see qr.h.
    auto name=computer.left(40).toUcs4();
    for (;;name.removeLast()) {
        const auto whole="otpauth://totp/FluxDesk:"+QString::fromLatin1(QUrl::toPercentEncoding(QString::fromUcs4(reinterpret_cast<const char32_t *>(name.constData()),name.size())))+
            "?secret="+text(key).remove(' ')+"&issuer=FluxDesk";
        if (whole.size()<=213 || name.isEmpty()) return whole;
    }
}
QString code(const QByteArray &key,qint64 step) {
    char counter[8];
    qToBigEndian(step,counter);
    const auto hash=QMessageAuthenticationCode::hash(QByteArray(counter,8),key,QCryptographicHash::Sha1);
    const int at=hash.back()&15;
    const auto number=qFromBigEndian<quint32>(hash.constData()+at)&0x7fffffff;
    return QString::number(number%1000000).rightJustified(6,'0');
}
std::optional<qint64> check(const QByteArray &key,const QString &given,qint64 now,qint64 last) {
    if (key.size()<16 || given.size()!=6) return {};
    const auto wanted=given.toLatin1();
    std::optional<qint64> found;
    // Always all three, so that the time tells nothing.
    for (const qint64 step:{now/seconds-1,now/seconds,now/seconds+1})
        if (!CRYPTO_memcmp(code(key,step).toLatin1().constData(),wanted.constData(),6) && step>last && !found) found=step;
    return found;
}
}
