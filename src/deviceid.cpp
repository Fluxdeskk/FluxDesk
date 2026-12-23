#include "deviceid.h"
#include "link.h"
#include "log.h"
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSettings>
#include <openssl/evp.h>
#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#endif

namespace flux::DeviceId {
namespace {
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Context=std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>;
constexpr auto encoding=QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals;
QByteArray message(const QString &link) {
    return "FluxDesk Personal invitation v1\n"+link.toUtf8();
}
QString id(const QByteArray &pub) {
    return QString::fromLatin1(QCryptographicHash::hash(pub,QCryptographicHash::Sha256).left(16).toHex().toUpper());
}
#ifdef _WIN32
constexpr auto protectedKey="personalIdentity/key";
constexpr auto signLinks="personalIdentity/sign";
Key loadKey(bool create) {
    QSettings prefs;
    Key key(nullptr,EVP_PKEY_free);
    if (prefs.contains(protectedKey)) {
        auto blob=prefs.value(protectedKey).toByteArray();
        if (blob.isEmpty() || blob.size()>4096) {qCWarning(lcAccess)<<"The protected device ID in the settings is damaged.";return key;}
        DATA_BLOB encrypted{DWORD(blob.size()),reinterpret_cast<BYTE *>(blob.data())},plain{};
        if (!CryptUnprotectData(&encrypted,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) {
            const auto error=GetLastError();
            qCWarning(lcAccess).noquote()<<"Could not unprotect the device ID, so invitations can't be signed:"<<Log::systemError(error);
            return key;
        }
        if (plain.cbData==32)
            key.reset(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,plain.pbData,plain.cbData));
        SecureZeroMemory(plain.pbData,plain.cbData);
        LocalFree(plain.pbData);
    } else if (create) {
        key.reset(EVP_PKEY_Q_keygen(nullptr,nullptr,"ED25519"));
        unsigned char seed[32]{};
        size_t n=sizeof(seed);
        DATA_BLOB plain{DWORD(n),seed},encrypted{};
        bool ok=key && EVP_PKEY_get_raw_private_key(key.get(),seed,&n)==1 && n==sizeof(seed) &&
            CryptProtectData(&plain,L"FluxDesk Personal",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&encrypted);
        const auto error=GetLastError();
        SecureZeroMemory(seed,sizeof(seed));
        if (!ok) {
            qCWarning(lcAccess).noquote()<<"Could not create a protected device ID:"<<(key?Log::systemError(error):QString("no Ed25519 key."));
            key.reset();return key;
        }
        prefs.setValue(protectedKey,QByteArray(reinterpret_cast<char *>(encrypted.pbData),encrypted.cbData));
        LocalFree(encrypted.pbData);
        prefs.sync();
        if (prefs.status()!=QSettings::NoError) {
            qCWarning(lcAccess).noquote()<<QString("Could not save the device ID to %1: settings error %2.").arg(prefs.fileName()).arg(int(prefs.status()));
            key.reset();
        }
    }
    return key;
}
QByteArray publicBytes(const Key &key) {
    QByteArray bytes(32,Qt::Uninitialized);
    size_t n=32;
    if (!key || EVP_PKEY_get_raw_public_key(key.get(),reinterpret_cast<uchar *>(bytes.data()),&n)!=1 || n!=32)
        return {};
    return bytes;
}
#endif
}
bool valid(const QString &fingerprint) {
    static const QRegularExpression pattern("\\A[A-F0-9]{32}\\z");
    return pattern.match(fingerprint).hasMatch();
}
#ifdef _WIN32
QString local(bool create) {
    const auto pub=publicBytes(loadKey(create));
    return pub.isEmpty()?QString():id(pub);
}
bool enabled() {return QSettings().value(signLinks,false).toBool();}
bool enable(bool on) {
    if (on && local(true).isEmpty()) return false;
    QSettings prefs;
    prefs.setValue(signLinks,on);prefs.sync();
    if (prefs.status()!=QSettings::NoError)
        qCWarning(lcAccess).noquote()<<QString("Could not %1 signed invitations in %2: settings error %3.")
                                       .arg(QString(on?"turn on":"turn off"),prefs.fileName()).arg(int(prefs.status()));
    return prefs.status()==QSettings::NoError;
}
bool forget() {
    QSettings prefs;
    prefs.remove("personalIdentity");prefs.sync();
    if (prefs.status()!=QSettings::NoError)
        qCWarning(lcAccess).noquote()<<QString("Could not remove the device ID from %1: settings error %2.").arg(prefs.fileName()).arg(int(prefs.status()));
    return prefs.status()==QSettings::NoError;
}
#endif
QString signIfEnabled(const QString &link) {
#ifdef _WIN32
    if (enabled()) {
        auto key=loadKey(false);
        auto pub=publicBytes(key);
        if (pub.isEmpty() || !Invite::parse(link).valid()) return {};
        auto data=message(link);
        QByteArray signature(64,Qt::Uninitialized);
        size_t n=64;
        Context ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        if (!ctx || EVP_DigestSignInit(ctx.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
            EVP_DigestSign(ctx.get(),reinterpret_cast<uchar *>(signature.data()),&n,
                reinterpret_cast<const uchar *>(data.constData()),data.size())!=1 || n!=64) {
            qCWarning(lcAccess)<<"Could not sign the invitation with this computer's device ID.";
            return {};
        }
        return link+"#fd1."+QString::fromLatin1((pub+signature).toBase64(encoding));
    }
#endif
    return link;
}
Invitation verify(const QString &text) {
    if (text.size()>256) return {};
    auto split=text.indexOf('#');
    const auto link=split<0?text:text.left(split);
    const auto invite=Invite::parse(link);
    if (!invite.valid()) return {};
    if (split<0) return {link,{}};
    if (invite.text()!=link || !text.mid(split).startsWith("#fd1.")) return {};
    auto proof=QByteArray::fromBase64(text.mid(split+5).toLatin1(),
        QByteArray::Base64UrlEncoding|QByteArray::AbortOnBase64DecodingErrors);
    if (proof.size()!=96 || QString::fromLatin1(proof.toBase64(encoding))!=text.mid(split+5)) return {};
    const auto *bytes=reinterpret_cast<const uchar *>(proof.constData());
    Key key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,nullptr,bytes,32),EVP_PKEY_free);
    Context ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    const auto data=message(link);
    if (!key || !ctx || EVP_DigestVerifyInit(ctx.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
        EVP_DigestVerify(ctx.get(),bytes+32,64,reinterpret_cast<const uchar *>(data.constData()),data.size())!=1) {
        // Read again as the person types or pastes, so a repeat folds into one line.
        qCWarning(lcAccess).noquote()<<"The host signature of an invitation does not verify. It claims host key"<<Log::fingerprint(proof.left(32))+".";
        return {};
    }
    return {link,id(proof.left(32))};
}
}
