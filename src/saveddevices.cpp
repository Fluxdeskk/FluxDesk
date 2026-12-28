#include "saveddevices.h"
#include "wake.h"
#include "webcam.h"
#include "language.h"
#include "log.h"
#include "marks.h"
#include "places.h"
#include <QDataStream>
#include <QSysInfo>
#include <QRandomGenerator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QMessageAuthenticationCode>
#include <QSaveFile>
#include <QSettings>
#ifdef FLUX_MOBILE
#include "phone.h"
#elif defined(FLUX_LOGIN_AGENT)
#include "loginwindow.h"
#endif
#include <QStandardPaths>
#include <QtEndian>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <atomic>
#include <cerrno>
#include <functional>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef Q_OS_MACOS
namespace flux {QString systemName();} // macui.mm
#endif
namespace flux::Saved {
QString ownId() {
    static const QString id=[]{
        auto from=QSysInfo::machineUniqueId();
        if (from.isEmpty()) {
            QSettings prefs;
            from=prefs.value("computerNumber").toByteArray();
            if (from.isEmpty()) {
                from=QByteArray::number(QRandomGenerator::system()->generate64(),16);
                prefs.setValue("computerNumber",from);
            }
        }
        const auto text=QString::fromLatin1(QCryptographicHash::hash("flux computer number\n"+from,QCryptographicHash::Sha256).toHex().left(8).toUpper());
        return text.left(4)+'-'+text.right(4);
    }();
    return id;
}
QString ownName() {
#ifdef FLUX_MOBILE
    return Phone::name(); // Android calls every phone localhost.
#else
    QString name;
#ifdef Q_OS_MACOS
    name=systemName();
#elif defined(Q_OS_LINUX)
    if (QFile file("/etc/machine-info");file.open(QIODevice::ReadOnly))
        for (const auto &line:file.readAll().split('\n')) if (line.startsWith("PRETTY_HOSTNAME="))
            name=QString::fromUtf8(line.mid(16)).remove('"').trimmed();
#endif
    if (name.trimmed().isEmpty()) name=QHostInfo::localHostName().section('.',0,0);
    return name.trimmed().isEmpty()?tr("Computer"):name.trimmed();
#endif
}
namespace {
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Context=std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>;
const uchar *bytes(const QByteArray &data) {return reinterpret_cast<const uchar *>(data.constData());}
QByteArray pairingMessage(const QByteArray &invitation,const QByteArray &info) {
    return "FluxDesk Personal viewer v1\n"+invitation+'\n'+info;
}
QString cleanName(QString value) {
    QString name;
    for (QChar c:value.left(64))
        if (c.isSpace()) name+=' '; // A line break parts words as well.
        else if (c.isLetterOrNumber() || QString("._-").contains(c)) name+=c;
    name=name.simplified();
    return name.isEmpty()?tr("Computer"):name;
}
QByteArray nameBytes() {
    auto name=cleanName(ownName());
    while (name.toUtf8().size()>64) name.chop(1);
    return name.toUtf8();
}
bool validRoutes(const Device &device) {
    // A name leads there as well, when it is looked up.
    if (device.key.size()!=32 || device.routes.size()>24 || device.routes.size()%6 ||
        (device.local && device.routes.isEmpty() && device.place.isEmpty())) return false;
    for (int i=0;i<device.routes.size();i+=6) {
        const auto *candidate=device.routes.constData()+i;
        if (!QHostAddress(qFromBigEndian<quint32>(candidate)).isPrivateUse() ||
            qFromBigEndian<quint16>(candidate+4)!=port(device.key)) return false;
    }
    return true;
}
QString displayId(const Display &screen) {
    // The desktop itself chooses which one it is, so that has no place or size.
    if (screen.portal) return screen.id;
    return screen.id+"|"+screen.name+"|"+screen.hardwareId+QString("|%1,%2,%3,%4,%5,%6")
        .arg(screen.bounds.x()).arg(screen.bounds.y()).arg(screen.bounds.width())
        .arg(screen.bounds.height()).arg(screen.pixels.width()).arg(screen.pixels.height());
}
// The same without the position. A display that someone moved is still the one
// that was allowed.
QString anywhere(const QString &id) {
    const auto at=id.lastIndexOf('|');
    return at<0 ? id : id.left(at+1)+id.mid(at+1).section(',',2);
}
QString group(bool incoming) {return incoming?"reconnect/allowed":"reconnect/recent";}
// Keys are read very often, so only the first problem with each one is noted.
void trouble(Identity role,const QString &problem) {
    static std::atomic<int> told{0};
    if (!(told.fetch_or(1<<int(role))&(1<<int(role)))) qCWarning(lcAccess).noquote()<<problem;
}
QString keyName(Identity role,const QString &name) {
    const char *what[]{"The viewer key","The local network host key","The internet host key","The key that protects allowed devices",
                       "The local network key for SSH","The internet key for SSH"};
    return QString("%1 (%2)").arg(QString::fromLatin1(what[int(role)]),name);
}
QByteArray grantTag(const Device &d,const QByteArray &key) {
    // Authenticate the permissions and the precise device, scope and displays
    // together. Do not depend on the platform's QVariant serialization.
    QByteArray message;
    QDataStream stream(&message,QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream<<d.key<<d.name<<d.local<<d.control<<d.files<<d.displays
          <<qint32(d.duration)<<qint32(d.idle)<<(d.watermark.isEmpty()?QStringLiteral(""):d.watermark);
    // Later permissions only change the message when they are granted, so that
    // earlier grants stay valid.
    // The clipboard is the other way around: it was always shared before.
    if (const int more=int(d.gamepads)|int(d.privacy)<<1|int(d.displayChanges)<<2|int(d.powerControls)<<3|int(!d.clipboard)<<4|
                       int(d.everyDisplay)<<5|int(d.byItself)<<6) stream<<quint8(more);
    if (d.until) stream<<d.until;
    // No grant without these has the same length.
    if (const int later=int(d.terminal)|int(d.recording)<<1|int(d.lockAfter)<<2|int(d.everySession)<<3|int(d.brings)<<4) stream<<quint8(255)<<quint16(later);
    if (!d.broughtBy.isEmpty()) stream<<quint8(254)<<d.broughtBy;
    return QMessageAuthenticationCode::hash(message,key,QCryptographicHash::Sha256);
}
bool write(const QList<Device> &list,bool incoming) {
    QByteArray key;
    if (incoming && !list.isEmpty()) {
        key=seed(Identity::GrantIntegrity,true);
        if (key.size()!=32) return false;
    }
    QVariantList rows;
    for (const auto &d:list) {
        QVariantMap row{{"name",d.name},{"key",d.key},{"routes",d.routes},{"local",d.local},
            {"control",d.control},{"screens",d.displays},
            {"duration",d.duration},{"idle",d.idle},{"watermark",d.watermark}};
        if (!incoming && d.shell.size()==32) {
            row.insert("shell",d.shell);row.insert("account",d.account);
            if (d.terminal) row.insert("terminal",true);
            // Older entries only knew the SSH server.
            if (!d.sshServer) row.insert("noSshServer",true);
        }
        if (!incoming && d.system) row.insert("system",d.system);
        if (!incoming && !d.cards.isEmpty()) row.insert("cards",d.cards);
        if (!incoming && !d.place.isEmpty()) row.insert("place",d.place);
        if (d.until) row.insert("until",d.until);
        if (incoming) {
            row.insert("files",d.files);
            if (d.gamepads) row.insert("gamepads",true);
            if (d.privacy) row.insert("privacy",true);
            if (d.displayChanges) row.insert("displayChanges",true);
            if (d.powerControls) row.insert("powerControls",true);
            if (!d.clipboard) row.insert("noClipboard",true);
            if (d.everyDisplay) row.insert("everyDisplay",true);
            if (d.byItself) row.insert("byItself",true);
            if (d.terminal) row.insert("terminal",true);
            if (d.recording) row.insert("recording",true);
            if (d.lockAfter) row.insert("lockAfter",true);
            if (d.everySession) row.insert("everySession",true);
            if (d.brings) row.insert("brings",true);
            if (!d.broughtBy.isEmpty()) row.insert("broughtBy",d.broughtBy);
            const auto tag=grantTag(d,key);
            if (tag.size()!=32) return false;
            row.insert("grantTag",tag);
        }
        rows.append(row);
    }
    QSettings prefs;
    prefs.setValue(group(incoming),rows);
    prefs.sync();
    if (prefs.status()!=QSettings::NoError)
        qCWarning(lcAccess).noquote()<<QString("Could not save the %1 to %2: settings error %3.")
            .arg(incoming?"allowed devices":"recent computers",prefs.fileName()).arg(int(prefs.status()));
#ifdef FLUX_LOGIN_AGENT
    // A device or permission taken away here is taken away at the login window too.
    if (incoming && prefs.status()==QSettings::NoError && !LoginWindow::publish(list)) {
        const int error=errno;
        qCWarning(lcAccess).noquote()<<"Could not update the devices allowed at the login window in"
                                     <<LoginWindow::allowedPath(QDir::homePath())+":"<<Log::systemError(error)
                                     <<"A device or permission taken away here may still connect there.";
    }
#endif
    return prefs.status()==QSettings::NoError;
}
bool same(const Device &a,const Device &b) {
    if (a.key.isEmpty()) return b.key.isEmpty() && a.name==b.name;
    return a.key==b.key;
}
// One entry per computer in the recent list, the newest first. Each invitation
// from it adds one, and with another key when it came over the local network
// instead of the internet, or from the other edition. An entry without saved
// access gives way to one that has it, since only that one still connects.
void collapse(QList<Device> &rows) {
    QList<Device> kept;
    for (const auto &d:rows) {
        auto twin=std::find_if(kept.begin(),kept.end(),[&](const Device &k){
            return !k.name.compare(d.name,Qt::CaseInsensitive);
        });
        if (twin==kept.end()) kept.append(d);
        else if (twin->key.isEmpty() && !d.key.isEmpty()) *twin=d;
    }
    rows=std::move(kept);
}
}

QByteArray ownLabel() {return nameBytes();}
QString cleaned(const QString &name) {return cleanName(name);}
QByteArray seed(Identity role,bool create) {
    // The roles never share a key. A LAN-only grant cannot be
    // used on the internet listener, even if both have the same owner.
    const auto name=QString("reconnect/key%1").arg(int(role));
    const auto what=keyName(role,name);
    QByteArray secret(32,0);
#ifdef Q_OS_WIN
    QSettings prefs;
    prefs.setFallbacksEnabled(false);
    if (prefs.contains(name)) {
        auto bytes=prefs.value(name).toByteArray();
        if (bytes.isEmpty() || bytes.size()>4096) {trouble(role,tr("%1 is damaged in the settings, so it is not used.").arg(what));return {};}
        DATA_BLOB blob{DWORD(bytes.size()),reinterpret_cast<BYTE *>(bytes.data())},result{};
        if (!CryptUnprotectData(&blob,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&result)) {
            const auto error=GetLastError();
            trouble(role,tr("%1 could not be unprotected, so it is not used: %2").arg(what,Log::systemError(error)));
            return {};
        }
        secret=QByteArray(reinterpret_cast<const char *>(result.pbData),result.cbData);
        SecureZeroMemory(result.pbData,result.cbData);
        LocalFree(result.pbData);
        if (secret.size()!=32) trouble(role,tr("%1 has an unexpected size, so it is not used.").arg(what));
        return secret.size()==32?secret:QByteArray();
    }
    if (!create || RAND_priv_bytes(reinterpret_cast<uchar *>(secret.data()),32)!=1) return {};
    DATA_BLOB plain{32,reinterpret_cast<BYTE *>(secret.data())},result{};
    if (!CryptProtectData(&plain,L"FluxDesk saved devices",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&result)) {
        const auto error=GetLastError();
        trouble(role,tr("%1 could not be protected for saving: %2").arg(what,Log::systemError(error)));
        return {};
    }
    prefs.setValue(name,QByteArray(reinterpret_cast<const char *>(result.pbData),result.cbData));
    LocalFree(result.pbData);
    prefs.sync();
    if (prefs.status()!=QSettings::NoError) {
        trouble(role,tr("%1 could not be saved to %2: settings error %3.").arg(what,prefs.fileName()).arg(int(prefs.status())));
        return {};
    }
#else
    QDir dir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    const auto path=QFile::encodeName(dir.filePath(name));
    int fd=::open(path.constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd>=0) {
        struct stat st{};
        const bool ok=::fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==::geteuid() &&
            (st.st_mode&0077)==0 && st.st_size==32 && ::read(fd,secret.data(),32)==32;
        ::close(fd);
        if (!ok) trouble(role,tr("%1 at %2 is not a private 32-byte file of this user (mode %3, owner %4, %5 bytes), so it is not used.")
                                  .arg(what,QFile::decodeName(path)).arg(st.st_mode&07777,4,8,QChar('0')).arg(st.st_uid).arg(st.st_size));
        return ok?secret:QByteArray();
    }
    if (const int error=errno;error!=ENOENT)
        trouble(role,tr("%1 at %2 could not be opened: %3").arg(what,QFile::decodeName(path),Log::systemError(error)));
    if (!create || !dir.mkpath("reconnect") || RAND_priv_bytes(reinterpret_cast<uchar *>(secret.data()),32)!=1) return {};
    fd=::open(path.constData(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0) {
        const int error=errno;
        trouble(role,tr("%1 could not be created at %2: %3").arg(what,QFile::decodeName(path),Log::systemError(error)));
        return {};
    }
    const bool ok=::write(fd,secret.constData(),32)==32 && ::fsync(fd)==0;
    if (::close(fd)!=0 || !ok) {
        const int error=errno;
        trouble(role,tr("%1 could not be written to %2: %3").arg(what,QFile::decodeName(path),Log::systemError(error)));
        return {};
    }
#endif
    return secret;
}
#ifdef Q_OS_WIN
QByteArray kept(const QString &name) {
    QSettings prefs;
    prefs.setFallbacksEnabled(false);
    auto data=prefs.value(name).toByteArray();
    DATA_BLOB blob{DWORD(data.size()),reinterpret_cast<BYTE *>(data.data())},plain{};
    if (data.isEmpty() || data.size()>65536) return {};
    if (!CryptUnprotectData(&blob,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) {
        qCWarning(lcAccess).noquote()<<"Could not unprotect"<<name+":"<<Log::systemError(GetLastError());
        return {};
    }
    const QByteArray result(reinterpret_cast<const char *>(plain.pbData),plain.cbData);
    SecureZeroMemory(plain.pbData,plain.cbData);
    LocalFree(plain.pbData);
    return result;
}
bool keep(const QString &name,const QByteArray &data) {
    QSettings prefs;
    if (data.isEmpty()) prefs.remove(name);
    else {
        DATA_BLOB plain{DWORD(data.size()),reinterpret_cast<BYTE *>(const_cast<char *>(data.constData()))},result{};
        if (!CryptProtectData(&plain,L"FluxDesk saved devices",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&result)) {
            qCWarning(lcAccess).noquote()<<"Could not protect"<<name+":"<<Log::systemError(GetLastError());
            return false;
        }
        prefs.setValue(name,QByteArray(reinterpret_cast<const char *>(result.pbData),result.cbData));
        LocalFree(result.pbData);
    }
    prefs.sync();
    return prefs.status()==QSettings::NoError;
}
#else
QByteArray kept(const QString &name) {
    const auto path=QFile::encodeName(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(name));
    const int fd=::open(path.constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return {};
    struct stat st{};
    QByteArray data;
    if (::fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==::geteuid() && !(st.st_mode&0077) && st.st_size>0 && st.st_size<=65536) {
        data.resize(st.st_size);
        if (::read(fd,data.data(),size_t(data.size()))!=st.st_size) data.clear();
    } else qCWarning(lcAccess).noquote()<<QFile::decodeName(path)<<"is not a private file of this user, so it is not used.";
    ::close(fd);
    return data;
}
bool keep(const QString &name,const QByteArray &data) {
    const QDir dir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    const auto path=dir.filePath(name);
    if (data.isEmpty()) return !QFile::exists(path) || QFile::remove(path);
    // Nobody else may read it, not even while it is being written.
    QSaveFile file(path);
    const bool ok=dir.mkpath(QFileInfo(path).path()) && file.open(QIODevice::WriteOnly) &&
        file.setPermissions(QFile::ReadOwner|QFile::WriteOwner) && file.write(data)==data.size() && file.commit();
    if (!ok) qCWarning(lcAccess).noquote()<<"Could not write"<<path+":"<<file.errorString();
    return ok;
}
#endif
QByteArray viewerSecret(const QByteArray &root,const QByteArray &hostKey) {
    // A relay keeps only one active connection per endpoint identity.
    // Scope the viewer identity to a host so parallel sessions do not
    // displace each other or disclose the same public key across hosts.
    if (root.size()!=32 || hostKey.size()!=32) return {};
    const QByteArray purpose="FluxDesk paired viewer v1";
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> kdf(
        EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF,nullptr),EVP_PKEY_CTX_free);
    QByteArray result(32,0);
    size_t size=32;
    if (!kdf || EVP_PKEY_derive_init(kdf.get())<=0 ||
        EVP_PKEY_CTX_set_hkdf_md(kdf.get(),EVP_sha256())<=0 ||
        EVP_PKEY_CTX_set1_hkdf_salt(kdf.get(),bytes(hostKey),32)<=0 ||
        EVP_PKEY_CTX_set1_hkdf_key(kdf.get(),bytes(root),32)<=0 ||
        EVP_PKEY_CTX_add1_hkdf_info(kdf.get(),bytes(purpose),int(purpose.size()))<=0 ||
        EVP_PKEY_derive(kdf.get(),reinterpret_cast<uchar *>(result.data()),&size)<=0 || size!=32) return {};
    return result;
}
QByteArray publicKey(const QByteArray &secret) {
    if (secret.size()!=32) return {};
    auto *key=EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,
        reinterpret_cast<const uchar *>(secret.constData()),32);
    if (!key) return {};
    QByteArray bytes(32,0);
    size_t size=32;
    bool ok=EVP_PKEY_get_raw_public_key(key,reinterpret_cast<uchar *>(bytes.data()),&size)==1 && size==32;
    EVP_PKEY_free(key);
    return ok?bytes:QByteArray();
}
quint16 port(const QByteArray &key) {
    return key.size()==32?quint16(49152+(qFromBigEndian<quint16>(key.constData())&0x3fff)):0;
}
QByteArray viewerInfo(const QByteArray &secret,const QByteArray &invitation) {
    auto info=publicKey(secret);
    if (info.isEmpty() || invitation.isEmpty()) return {};
    auto name=cleanName(ownName());
    while (name.toUtf8().size()>32) name.chop(1);
    info+=name.toUtf8();
    // Bind the key to this one-use invitation. A previous device record
    // or a copied public key is insufficient to request another grant.
    const auto message=pairingMessage(invitation,info);
    Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,bytes(secret),32),EVP_PKEY_free);
    Context context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    QByteArray signature(64,0);
    size_t size=64;
    if (!key || !context || EVP_DigestSignInit(context.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
        EVP_DigestSign(context.get(),reinterpret_cast<uchar *>(signature.data()),&size,bytes(message),message.size())!=1 ||
        size!=64) return {};
    return info+signature;
}
QByteArray hostInfo(const QByteArray &key,bool local,const QList<QHostAddress> &addresses) {
    if (key.size()!=32) return QByteArray(1,0)+nameBytes();
    QByteArray data=key;
    // Never add an interface that was absent from the approved invitation.
    for (const auto &ip:addresses) if (data.size()<56) data+=Places::told(ip,port(key));
    QByteArray result;
    result.append(char(local?2:1)).append(char(data.size())).append(data).append(nameBytes());
    return result;
}
Device fromViewer(const QByteArray &info,const QByteArray &invitation,bool local,const Config &cfg) {
    Device device;
    if (info.size()<97 || info.size()>128 || invitation.isEmpty() ||
        !cfg.supportedDisplays() || cfg.options.managed) return {};
    const auto identity=info.chopped(64);
    const auto message=pairingMessage(invitation,identity);
    Key key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,nullptr,bytes(identity),32),EVP_PKEY_free);
    Context context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    if (!key || !context || EVP_DigestVerifyInit(context.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
        EVP_DigestVerify(context.get(),bytes(info)+identity.size(),64,bytes(message),message.size())!=1) {
        qCWarning(lcAccess).noquote()<<"Refused the pairing information of viewer"<<Log::fingerprint(identity.left(32))+":"
                                     <<"its signature does not match this invitation, so it can't be allowed without asking.";
        return {};
    }
    for (const auto &screen:cfg.screens) {
        if (screen.id.isEmpty() || (screen.portal && screen.virtualScreen)) return {};
        device.displays.append(displayId(screen));
    }
    device.name=cleanName(QString::fromUtf8(identity.mid(32)));
    device.key=info.left(32);
    device.local=local;
    device.control=cfg.control;
    device.files=cfg.options.tools&Files;
    device.clipboard=cfg.options.tools&Clipboard;
    device.gamepads=cfg.gamepads;
    device.privacy=cfg.privacy && cfg.control;
    device.duration=cfg.options.durationSeconds;
    device.idle=cfg.options.idleSeconds;
    device.watermark=cfg.options.watermark;
    // Being recorded is agreed to for one visit. For all of them it takes a choice of its own.
    device.lockAfter=cfg.lockAfter;
    return device;
}
Device fromHost(const QByteArray &info) {
    Device device;
    if (info.size()<2 || info.size()>128) return {};
    int offset=1;
    if (info[0]) {
        const int n=quint8(info[1]);
        if ((info[0]!=1 && info[0]!=2) || n<32 || n>56 || (n-32)%6 || info.size()<=n+2) return {};
        device.local=info[0]==2;
        device.key=info.mid(2,32);
        device.routes=info.mid(34,n-32);
        if (!validRoutes(device)) {
            qCWarning(lcAccess).noquote()<<"Ignored the pairing information of host"<<Log::fingerprint(device.key)+":"
                                         <<"it names an address outside the local network or another port.";
            return {};
        }
        offset=n+2;
    }
    device.name=cleanName(QString::fromUtf8(info.mid(offset)));
    return device;
}
bool Device::settle(Config &cfg,const QVector<Display> &available) const {
    if (!control || everyDisplay || displays.isEmpty()) return false;
    // As many as before, those that are still there first and then the main one.
    QVector<Display> chosen;
    for (const auto &id:displays) for (const auto &d:available)
        if (displayId(d)==id && std::none_of(chosen.begin(),chosen.end(),[&](const Display &c){return c.id==d.id;})) chosen.append(d);
    for (const auto &d:available)
        if (chosen.size()<displays.size() && std::none_of(chosen.begin(),chosen.end(),[&](const Display &c){return c.id==d.id;})) chosen.append(d);
    auto stand=*this;
    stand.displays.clear();
    for (const auto &d:std::as_const(chosen)) stand.displays.append(displayId(d));
    return stand.restore(cfg,available);
}
bool Device::restore(Config &cfg,const QVector<Display> &available) const {
    if (key.size()!=32 || (displays.isEmpty() && !everyDisplay) || duration<0 || idle<0) return false;
    Config restored;
    if (everyDisplay) for (const auto &d:available) {
        // The main one comes first, and what does not fit is left out.
        if (!supported(d.pixels) || restored.screens.size()==maxDisplays) continue;
        restored.screens.append(d);
        if (!restored.supportedDisplays()) restored.screens.removeLast();
    }
    for (const auto &id:everyDisplay?QStringList():displays) {
        auto found=std::find_if(available.begin(),available.end(),[&](const Display &d){return displayId(d)==id;});
        if (found==available.end())
            found=std::find_if(available.begin(),available.end(),[&](const Display &d){return !d.portal && anywhere(displayId(d))==anywhere(id);});
        if (found==available.end()) {
            // Some displays get a new number when they come back, such as
            // the placeholder of a Mac without a monitor. The same monitor
            // in the same place at the same size, and no other, is the one.
            const auto rest=id.section('|',1);
            const auto old=id.section('|',0,0);
            const auto alike=[&](const Display &d){return !d.portal && displayId(d).section('|',1)==rest;};
            const bool gone=std::none_of(available.begin(),available.end(),[&](const Display &d){return d.id==old;});
            if (!gone || rest.isEmpty() || std::count_if(available.begin(),available.end(),alike)!=1) return false;
            found=std::find_if(available.begin(),available.end(),alike);
        }
        if (std::any_of(restored.screens.begin(),restored.screens.end(),[&](const Display &d){return d.id==found->id;})) return false;
        restored.screens.append(*found);
    }
    if (!restored.supportedDisplays()) return false;
    restored.control=control;
    restored.gamepads=gamepads;
    restored.privacy=privacy && control;
    // Only the tools that were approved for this device follow it. Never copy
    // the current Share page or the rest of a previous tool mask.
    restored.options.tools=(files?Files:0)|(clipboard?Clipboard:0)|(recording?Recording:0);
    restored.lockAfter=lockAfter;
    restored.options.durationSeconds=duration;
    restored.options.idleSeconds=idle;
    restored.options.watermark=watermark;
    lending::allow(restored);
    cfg=std::move(restored);
    return true;
}
const QString outList=QStringLiteral("reconnect/taken-out");
static QString outName(const QByteArray &key) {return QString::fromLatin1(key.left(16).toHex());}
static void noteOut(const QList<QByteArray> &keys,bool out) {
    QSettings prefs;
    auto names=prefs.value(outList).toStringList();
    const auto before=names;
    for (const auto &key:keys) if (key.size()==32) {names.removeAll(outName(key));if (out) names.prepend(outName(key));}
    if (names!=before) prefs.setValue(outList,names.mid(0,500));
}
// Everyone who may come in is listed and listened for. The computers of someone who looks after many are only a list.
static qsizetype most(bool incoming) {return incoming?32:200;}
QList<Device> devices(bool incoming) {
    QList<Device> result;
    QSettings prefs;
    prefs.setFallbacksEnabled(false);
#ifndef Q_OS_WIN
    prefs.sync(); // Windows reads the registry anyway, and this would write it to the disk.
#endif
    if (prefs.status()!=QSettings::NoError) return {};
    const auto rows=prefs.value(group(incoming)).toList();
    if (rows.isEmpty()) return {};
    const auto key=incoming?seed(Identity::GrantIntegrity):QByteArray();
    int seen=0;
    const auto now=QDateTime::currentSecsSinceEpoch();
    for (const auto &item:rows) {
        ++seen;
        auto v=item.toMap();
        Device d;
        d.key=v.value("key").toByteArray();
        d.name=cleanName(v.value("name").toString());
        d.local=v.value("local",true).toBool();
        d.routes=v.value("routes").toByteArray();
        auto granted=[&](const char *name){
            const auto value=v.value(name);
            return incoming && value.typeId()==QMetaType::Bool && value.toBool();
        };
        d.control=granted("control");
        d.files=granted("files");
        d.gamepads=granted("gamepads");
        d.privacy=granted("privacy");
        d.displayChanges=granted("displayChanges");
        d.powerControls=granted("powerControls");
        d.clipboard=!granted("noClipboard");
        d.everyDisplay=granted("everyDisplay");
        d.byItself=granted("byItself");
        d.terminal=granted("terminal");
        d.recording=granted("recording");
        d.lockAfter=granted("lockAfter");
        d.everySession=granted("everySession");
        d.brings=granted("brings");
        if (incoming) d.broughtBy=v.value("broughtBy").toByteArray().left(32);
        d.until=v.value("until").toLongLong();
        d.displays=v.value("screens").toStringList();
        d.duration=v.value("duration").toInt();
        d.idle=v.value("idle").toInt();
        d.watermark=v.value("watermark").toString();
        if (!incoming) {
            d.shell=v.value("shell").toByteArray();d.account=v.value("account").toString().left(64);
            if (d.shell.size()!=32) d.shell.clear();
            d.terminal=!d.shell.isEmpty() && v.value("terminal").toBool();
            d.sshServer=!d.shell.isEmpty() && !v.value("noSshServer").toBool();
            d.system=qBound(0,v.value("system").toInt(),3);
            if (const auto cards=v.value("cards").toByteArray();Wake::unpack(cards)) d.cards=cards;
            if (const auto place=Places::typed(v.value("place").toString())) d.place=place->text();
            // The computer stays in the list, but it asks again who comes.
            if (d.until && d.until<=now) {d.key.clear();d.routes.clear();d.shell.clear();d.terminal=d.sshServer=false;d.until=0;}
        }
        if (incoming && (d.key.size()!=32 || (d.displays.isEmpty() && !d.everyDisplay))) continue;
        if (incoming) {
            if (key.isEmpty()) {
                // Pre-upgrade grants did not include files. A missing key
                // must never turn a tagged grant into a legacy permission.
                if (v.contains("files") || v.contains("grantTag")) continue;
            } else {
                const auto tag=v.value("grantTag").toByteArray();
                const auto expected=grantTag(d,key);
                if (tag.size()!=32 || expected.size()!=32 || CRYPTO_memcmp(tag.constData(),expected.constData(),32)!=0) continue;
            }
            if (d.until && d.until<=now) {--seen;continue;}
        }
        if (!incoming && !d.key.isEmpty() && !validRoutes(d)) continue;
        if (!d.key.isEmpty() && d.key.size()!=32) continue;
        result.append(d);
        if (result.size()==most(incoming)) break;
    }
    // The lists are read often. A change in what was left out is noted once.
    static std::atomic<int> left[2]{};
    if (const int skipped=seen-int(result.size());left[incoming].exchange(skipped)!=skipped && skipped)
        qCWarning(lcAccess).noquote()<<QString("Left out %1 of %2 %3 whose saved entry is damaged%4.").arg(skipped).arg(rows.size())
            .arg(QString(incoming?"allowed devices":"recent computers"),QString(!incoming?"":key.isEmpty()?
                " or can't be checked without the key that protects it":" or does not verify"));
    if (!incoming) collapse(result);
    return result;
}
bool setShell(const QByteArray &key,const QByteArray &shell,const QString &account) {
    auto rows=devices(false);
    for (auto &entry:rows) if (key.size()==32 && entry.key==key) {
        const bool there=shell.size()==32;
        if (entry.shell==shell && entry.account==account && entry.sshServer==there) return true;
        if (entry.shell!=shell) entry.terminal=false; // Another door.
        entry.shell=shell;entry.account=account;entry.sshServer=there;
        return write(rows,false);
    }
    return false;
}
bool setOwnShell(const QByteArray &key,const QByteArray &shell,const QString &account,int system) {
    auto rows=devices(false);
    for (auto &entry:rows) if (key.size()==32 && entry.key==key) {
        auto next=entry;
        next.terminal=shell.size()==32;
        if (system) next.system=system;
        if (next.terminal) {
            if (next.shell!=shell) next.sshServer=false;
            next.shell=shell;next.account=account;
        }
        if (next.terminal==entry.terminal && next.system==entry.system && next.shell==entry.shell && next.account==entry.account) return true;
        entry=next;
        return write(rows,false);
    }
    return false;
}
bool setCards(const QByteArray &key,const QByteArray &cards) {
    auto rows=devices(false);
    for (auto &entry:rows) if (key.size()==32 && entry.key==key) {
        if (entry.cards==cards) return true;
        entry.cards=cards;
        return write(rows,false);
    }
    return false;
}
bool save(const Device &given,bool incoming) {
    auto d=given;
    // A new invitation says nothing about SSH, so what is known stays.
    if (!incoming && !d.key.isEmpty()) for (const auto &old:devices(false)) if (old.key==d.key) {
        if (d.shell.isEmpty()) {d.shell=old.shell;d.account=old.account;d.terminal=old.terminal;d.sshServer=old.sshServer;}
        if (!d.system) d.system=old.system;
        if (d.cards.isEmpty()) d.cards=old.cards;
        if (d.place.isEmpty()) d.place=old.place;
    }
    if (d.name.isEmpty() || (incoming && (d.key.size()!=32 || (d.displays.isEmpty() && !d.everyDisplay)))) return false;
    if (!incoming && !d.key.isEmpty() && !validRoutes(d)) return false;
    auto rows=devices(incoming);
    rows.removeIf([&](const Device &old){return same(old,d) || (old.key.isEmpty() && old.name==d.name);});
    if (incoming && rows.size()>=most(incoming)) {
        // Whoever knows the password comes back. Someone's own choices stay.
        const auto oldest=std::find_if(rows.crbegin(),rows.crend(),[](const Device &old){return old.byItself;});
        if (oldest==rows.crend()) return false;
        rows.removeAt(rows.size()-1-(oldest-rows.crbegin()));
    }
    rows.prepend(d);
    if (incoming && d.broughtBy.isEmpty() && !d.byItself) noteOut({d.key},false);
    if (!incoming) collapse(rows);
    while (rows.size()>most(incoming)) rows.removeLast();
    return write(rows,incoming);
}
// Read again so a stale window or session cannot bring back a removed grant.
// Whether the device was there, and then whether the change was saved.
static std::pair<bool,bool> change(const Device &d,const std::function<bool(Device &)> &how) {
    auto rows=devices(true);
    bool found=false,changed=false;
    for (auto &entry:rows) if (same(entry,d) && entry.local==d.local) {found=true;changed=how(entry) || changed;}
    return {found,!changed || write(rows,true)};
}
// Off by default.
bool setHostControls(const Device &d,bool displayChanges,bool powerControls) {
    const auto [found,saved]=change(d,[&](Device &entry){
        entry.displayChanges=displayChanges;entry.powerControls=powerControls;
        return true;
    });
    return found && saved;
}
bool setClipboard(const Device &d,bool on) {return permit(d,&Device::clipboard,on);}
bool permit(const Device &d,bool Device::*what,bool on) {
    const auto [found,saved]=change(d,[&](Device &entry){return std::exchange(entry.*what,on)!=on;});
    return found && saved;
}
bool revokeFiles(const Device &d) {
    return change(d,[](Device &entry){return std::exchange(entry.files,false);}).second;
}
bool revokeTools(const Device &d) {
    return change(d,[](Device &entry){
        const bool files=std::exchange(entry.files,false),clipboard=std::exchange(entry.clipboard,false),recording=std::exchange(entry.recording,false);
        return files || clipboard || recording;
    }).second;
}
bool endRecording(const QByteArray &key) {
    auto rows=devices(true);
    bool changed=false;
    for (auto &entry:rows) if (!key.isEmpty() && entry.key==key) changed=std::exchange(entry.recording,false) || changed;
    return !changed || write(rows,true);
}
bool welcome(const Device &d) {
    auto next=d;
    for (const auto &known:devices(true)) if (same(known,d)) {
        if (!known.byItself) return true;
        next.recording=next.recording && known.recording; // Someone here ended that for this one.
    }
    return save(next,true);
}
bool foundAt(const Device &d) {
    auto rows=devices(false);
    bool changed=false;
    for (auto &entry:rows) if (!d.key.isEmpty() && same(entry,d) && entry.place!=d.place) {entry.place=d.place;changed=true;}
    return !changed || write(rows,false);
}
int removeByItself() {
    auto rows=devices(true);
    const auto count=rows.removeIf([](const Device &d){return d.byItself;});
    return !count || write(rows,true)?int(count):-1;
}
bool permitByItself(const Device &like,const Device &before) {
    auto rows=devices(true);
    bool changed=false;
    for (auto &d:rows) if (d.byItself) {
        for (auto may:{&Device::control,&Device::clipboard,&Device::files,&Device::gamepads,&Device::privacy,&Device::displayChanges,&Device::powerControls,
                         &Device::terminal,&Device::recording,&Device::lockAfter}) {
            const bool next=like.*may && (like.*may!=before.*may || d.*may);
            changed=changed || d.*may!=next;
            d.*may=next;
        }
    }
    return !changed || write(rows,true);
}
static void lasts(const Device &d,bool incoming,qint64 seconds) {
    auto rows=devices(incoming);
    bool changed=false;
    for (auto &entry:rows) if (!d.key.isEmpty() && same(entry,d) && entry.until) {
        entry.until=QDateTime::currentSecsSinceEpoch()+seconds;changed=true;
    }
    if (changed) write(rows,incoming);
}
// A week, for a program that ended before it could note the end of the visit.
void visitBegins(const Device &d,bool incoming) {lasts(d,incoming,7*86400);}
void visitEnds(const Device &d,bool incoming) {lasts(d,incoming,comeBackSeconds);}
void settleVisits() {
    const auto soon=QDateTime::currentSecsSinceEpoch()+comeBackSeconds;
    for (const bool incoming:{false,true}) {
        auto rows=devices(incoming);
        bool changed=false;
        for (auto &entry:rows) if (entry.until>soon) {entry.until=soon;changed=true;}
        if (changed) write(rows,incoming);
    }
}
QString nameOf(const Device &device) {
    const auto name=Mark::of(device.key).name;
    return name.isEmpty()?device.name:name;
}
void setNickname(const QByteArray &key,const QString &name) {
    auto mark=Mark::of(key);
    mark.name=name;
    Mark::set(key,mark);
}
bool remove(const Device &d,bool incoming) {
    if (incoming) return !takeOut(d).isEmpty();
    Mark::forget(d.key);
    auto rows=devices(false);
    rows.removeIf([&](const Device &old){return same(old,d);});
    return write(rows,false);
}
QList<QByteArray> takeOut(const Device &d) {
    QList<QByteArray> gone{d.key};
    auto rows=devices(true);
    rows.removeIf([&](const Device &old){
        const bool brought=d.key.size()==32 && old.broughtBy==d.key;
        if (brought) gone.append(old.key);
        return brought || same(old,d);
    });
    if (!write(rows,true)) return {};
    noteOut(gone,true);
    return gone;
}
bool takenOut(const QByteArray &key) {return key.size()==32 && QSettings().value(outList).toStringList().contains(outName(key));}
}
