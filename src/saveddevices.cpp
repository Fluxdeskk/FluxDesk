#include "saveddevices.h"
#include "language.h"
#include "log.h"
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QHostInfo>
#include <QMessageAuthenticationCode>
#include <QSettings>
#ifdef FLUX_MOBILE
#include "phone.h"
#elif defined(Q_OS_MACOS)
#include "loginwindow.h"
#endif
#include <QStandardPaths>
#include <QtEndian>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <atomic>
#include <cerrno>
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
        if (c.isLetterOrNumber() || QString(" ._-").contains(c)) name+=c;
    name=name.simplified();
    return name.isEmpty()?tr("Computer"):name;
}
QByteArray nameBytes() {
    auto name=cleanName(ownName());
    while (name.toUtf8().size()>64) name.chop(1);
    return name.toUtf8();
}
bool validRoutes(const Device &device) {
    if (device.key.size()!=32 || device.routes.size()>24 || device.routes.size()%6 ||
        (device.local && device.routes.isEmpty())) return false;
    for (int i=0;i<device.routes.size();i+=6) {
        const auto *candidate=device.routes.constData()+i;
        if (!QHostAddress(qFromBigEndian<quint32>(candidate)).isPrivateUse() ||
            qFromBigEndian<quint16>(candidate+4)!=port(device.key)) return false;
    }
    return true;
}
QString displayId(const Display &screen) {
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
    if (d.gamepads || d.privacy || d.displayChanges || d.powerControls)
        stream<<quint8(int(d.gamepads)|int(d.privacy)<<1|int(d.displayChanges)<<2|int(d.powerControls)<<3);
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
        if (!incoming && d.shell.size()==32) {row.insert("shell",d.shell);row.insert("account",d.account);}
        if (incoming) {
            row.insert("files",d.files);
            if (d.gamepads) row.insert("gamepads",true);
            if (d.privacy) row.insert("privacy",true);
            if (d.displayChanges) row.insert("displayChanges",true);
            if (d.powerControls) row.insert("powerControls",true);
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
#if defined(Q_OS_MACOS) && !defined(FLUX_MOBILE)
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
    for (const auto &ip:addresses) {
        if (data.size()>=56 || ip.protocol()!=QAbstractSocket::IPv4Protocol || !ip.isPrivateUse()) continue;
        char route[6];
        qToBigEndian(ip.toIPv4Address(),route);
        qToBigEndian(port(key),route+4);
        data.append(route,6);
    }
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
        if (screen.portal || screen.id.isEmpty()) return {};
        device.displays.append(displayId(screen));
    }
    device.name=cleanName(QString::fromUtf8(identity.mid(32)));
    device.key=info.left(32);
    device.local=local;
    device.control=cfg.control;
    device.files=cfg.options.tools&Files;
    device.gamepads=cfg.gamepads;
    device.privacy=cfg.privacy && cfg.control;
    device.duration=cfg.options.durationSeconds;
    device.idle=cfg.options.idleSeconds;
    device.watermark=cfg.options.watermark;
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
    if (!control || displays.isEmpty()) return false;
    // As many as before, those that are still there first and then the main one.
    QVector<Display> chosen;
    for (const auto &id:displays) for (const auto &d:available)
        if (!d.portal && displayId(d)==id && std::none_of(chosen.begin(),chosen.end(),[&](const Display &c){return c.id==d.id;})) chosen.append(d);
    for (const auto &d:available)
        if (!d.portal && chosen.size()<displays.size() && std::none_of(chosen.begin(),chosen.end(),[&](const Display &c){return c.id==d.id;})) chosen.append(d);
    auto stand=*this;
    stand.displays.clear();
    for (const auto &d:std::as_const(chosen)) stand.displays.append(displayId(d));
    return stand.restore(cfg,available);
}
bool Device::restore(Config &cfg,const QVector<Display> &available) const {
    if (key.size()!=32 || displays.isEmpty() || duration<0 || idle<0) return false;
    Config restored;
    for (const auto &id:displays) {
        auto found=std::find_if(available.begin(),available.end(),[&](const Display &d){return !d.portal && displayId(d)==id;});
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
    // Only the explicitly approved file tool follows this device, and the
    // clipboard, which every session shares. Never copy the current Share
    // page or the rest of a previous tool mask.
    restored.options.tools=(files?Files:0)|Clipboard;
    restored.options.durationSeconds=duration;
    restored.options.idleSeconds=idle;
    restored.options.watermark=watermark;
    cfg=std::move(restored);
    return true;
}
QList<Device> devices(bool incoming) {
    QList<Device> result;
    QSettings prefs;
    prefs.setFallbacksEnabled(false);
    prefs.sync();
    if (prefs.status()!=QSettings::NoError) return {};
    const auto rows=prefs.value(group(incoming)).toList();
    if (rows.isEmpty()) return {};
    const auto key=incoming?seed(Identity::GrantIntegrity):QByteArray();
    int seen=0;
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
        d.displays=v.value("screens").toStringList();
        d.duration=v.value("duration").toInt();
        d.idle=v.value("idle").toInt();
        d.watermark=v.value("watermark").toString();
        if (!incoming) {
            d.shell=v.value("shell").toByteArray();d.account=v.value("account").toString().left(64);
            if (d.shell.size()!=32) d.shell.clear();
        }
        if (incoming && (d.key.size()!=32 || d.displays.isEmpty())) continue;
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
        }
        if (!incoming && !d.key.isEmpty() && !validRoutes(d)) continue;
        if (!d.key.isEmpty() && d.key.size()!=32) continue;
        result.append(d);
        if (result.size()==32) break;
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
        if (entry.shell==shell && entry.account==account) return true;
        entry.shell=shell;entry.account=account;
        return write(rows,false);
    }
    return false;
}
bool save(const Device &given,bool incoming) {
    auto d=given;
    // A new invitation says nothing about SSH, so what is known stays.
    if (!incoming && d.shell.isEmpty() && !d.key.isEmpty())
        for (const auto &old:devices(false)) if (old.key==d.key) {d.shell=old.shell;d.account=old.account;}
    if (d.name.isEmpty() || (incoming && (d.key.size()!=32 || d.displays.isEmpty()))) return false;
    if (!incoming && !d.key.isEmpty() && !validRoutes(d)) return false;
    auto rows=devices(incoming);
    rows.removeIf([&](const Device &old){return same(old,d) || (old.key.isEmpty() && old.name==d.name);});
    if (rows.size()>=32 && incoming) return false;
    rows.prepend(d);
    if (!incoming) collapse(rows);
    if (rows.size()>32) rows.removeLast();
    return write(rows,incoming);
}
// Off by default. Read again so a stale window cannot bring back a removed grant.
bool setHostControls(const Device &d,bool displayChanges,bool powerControls) {
    auto rows=devices(true);
    bool found=false;
    for (auto &entry:rows) if (same(entry,d) && entry.local==d.local) {
        entry.displayChanges=displayChanges;entry.powerControls=powerControls;
        found=true;
    }
    return found && write(rows,true);
}
bool revokeFiles(const Device &d) {
    // Read again so a stale session cannot recreate a removed grant.
    auto rows=devices(true);
    bool changed=false;
    for (auto &entry:rows) if (same(entry,d) && entry.local==d.local && entry.files) {
        entry.files=false;
        changed=true;
    }
    return !changed || write(rows,true);
}
static QString nickname(const QByteArray &key) {return "computerNames/"+QString::fromLatin1(key.left(12).toHex());}
QString nameOf(const Device &device) {
    if (device.key.size()!=32) return device.name;
    const auto name=QSettings().value(nickname(device.key)).toString();
    return name.trimmed().isEmpty()?device.name:cleanName(name);
}
void setNickname(const QByteArray &key,const QString &name) {
    if (key.size()!=32) return;
    if (name.trimmed().isEmpty()) QSettings().remove(nickname(key));
    else QSettings().setValue(nickname(key),cleanName(name));
}
bool remove(const Device &d,bool incoming) {
    if (!incoming) setNickname(d.key,{});
    auto rows=devices(incoming);
    rows.removeIf([&](const Device &old){return same(old,d);});
    return write(rows,incoming);
}
}
