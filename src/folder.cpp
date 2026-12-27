#include "folder.h"
#include "language.h"
#include "log.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QRandomGenerator>
#include <QSet>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <array>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
namespace {
// ZIP with stored entries and UTF-8 names. A receiver only saves the file.
// Keeping a bounded snapshot in memory avoids retaining a temporary cleartext copy.
constexpr int maxBytes=maxFolderBytes,maxItems=2048;
void u16(QByteArray &out,quint16 n) {char field[2];qToLittleEndian(n,field);out.append(field,2);}
void u32(QByteArray &out,quint32 n) {char field[4];qToLittleEndian(n,field);out.append(field,4);}
quint32 crc32(const QByteArray &bytes) {
    static constexpr auto table=[]{
        std::array<quint32,256> t{};
        for (quint32 i=0;i<t.size();++i) {
            quint32 c=i;
            for (int j=0;j<8;++j) c=(c>>1)^((c&1)?0xedb88320u:0u);
            t[i]=c;
        }
        return t;
    }();
    quint32 crc=0xffffffffu;
    for (char b:bytes) crc=table[(crc^quint8(b))&255]^(crc>>8);
    return crc^0xffffffffu;
}
}
bool portable(const QString &name) {
    static const QRegularExpression reserved(R"([\\/:*?"<>|\p{C}]|[. ]$|^(?:con|prn|aux|nul|com[0-9\x{b9}\x{b2}\x{b3}]|lpt[0-9\x{b9}\x{b2}\x{b3}]) *(?:\.|$))",
                                              QRegularExpression::CaseInsensitiveOption);
    return !name.isEmpty() && !name.startsWith('.') && name.toUtf8().size()<=220 && !name.contains(reserved);
}
bool linked(const QFileInfo &info) {
    return info.isSymLink() || info.isJunction() || info.isShortcut() || info.isAlias();
}
FolderArchive packFolder(QString path) {
    auto bad=[&path](QString why,const QString &item={}){
        qCWarning(lcFiles).noquote()<<"Could not pack the folder"<<QDir::toNativeSeparators(path)<<"to send it:"<<why
                                    <<(item.isEmpty()?QString():"("+QDir::toNativeSeparators(item)+")");
        return FolderArchive{{},{},why,0};
    };
    const QFileInfo root(path);
    const QString base=root.canonicalFilePath();
    if (!root.isDir() || linked(root) || !portable(root.fileName()) || base.isEmpty() || base.startsWith("//"))
        return bad(tr("Select a named local folder without links."));
    FolderArchive archive;archive.name=root.fileName()+".zip";
    auto &zip=archive.zip;
    QByteArray directory;
    QStringList stack{base};QSet<QString> seen;
    while (!stack.isEmpty()) {
        QString current=stack.takeLast();
        auto info=QFileInfo(current);
        if (!info.isReadable() || linked(info) || info.canonicalFilePath()!=current) return bad(tr("A folder is inaccessible or changed."),current);
        QDirIterator entries(current,QDir::AllEntries|QDir::NoDotAndDotDot|QDir::System);
        while (entries.hasNext()) {
            entries.next();
            const QFileInfo item=entries.fileInfo();
            if (item.fileName().startsWith('.') || item.isHidden()) continue;
            const auto absolute=item.absoluteFilePath();
            const bool folder=item.isDir();
            if (linked(item) || (!folder && !item.isFile()) || !portable(item.fileName()) ||
                !item.isReadable() || item.canonicalFilePath()!=absolute || !absolute.startsWith(base+'/'))
                return bad(tr("Remove links, unsupported names and unreadable files from the folder."),absolute);
            if (++archive.count>maxItems) return bad(tr("Choose a folder with at most 2,048 entries."));
            const auto relative=QDir(base).relativeFilePath(absolute);
            const auto normalized=relative.normalized(QString::NormalizationForm_C).toCaseFolded();
            if (seen.contains(normalized) || relative.split('/').size()>32 || relative.toUtf8().size()>1024)
                return bad(tr("The folder has conflicting names or too many nested folders."),absolute);
            seen.insert(normalized);
            QByteArray data;
            if (folder) stack.append(absolute);
            else {
                QFile file(absolute);
                if (!file.open(QIODevice::ReadOnly) || file.size()<0 || file.size()>maxBytes-zip.size()-directory.size())
                    return bad(tr("Choose readable files totaling less than 128 MiB."),file.isOpen()?absolute:absolute+": "+file.errorString());
                data=file.read(file.size());
                if (data.size()!=file.size() || file.error()!=QFile::NoError) return bad(tr("File changed during transfer preparation."),absolute);
            }
            auto name=relative.toUtf8();if (folder) name+='/';
            const quint32 offset=quint32(zip.size());
            QByteArray header;
            u16(header,20);u16(header,0x0800);u16(header,0);u16(header,0);u16(header,33);
            u32(header,crc32(data));u32(header,quint32(data.size()));u32(header,quint32(data.size()));
            u16(header,quint16(name.size()));u16(header,0);
            u32(zip,0x04034b50);zip+=header;zip+=name;zip+=data;
            u32(directory,0x02014b50);u16(directory,20);directory+=header;
            u16(directory,0);u16(directory,0);u16(directory,0);u32(directory,folder?16:0);u32(directory,offset);
            directory+=name;
            if (zip.size()+directory.size()+22>maxBytes) return bad(tr("The archive exceeds the 128 MiB limit."));
        }
    }
    if (!archive.count) return bad(tr("The selected folder has no visible entries."));
    quint32 offset=quint32(zip.size());zip+=directory;
    u32(zip,0x06054b50);u16(zip,0);u16(zip,0);
    u16(zip,quint16(archive.count));u16(zip,quint16(archive.count));
    u32(zip,quint32(directory.size()));u32(zip,offset);u16(zip,0);
    return archive;
}
void setHidden(const QString &path,bool hidden) {
#ifdef Q_OS_WIN
    const auto file=QDir::toNativeSeparators(path).toStdWString();
    const auto now=GetFileAttributesW(file.c_str());
    if (now==INVALID_FILE_ATTRIBUTES) return;
    SetFileAttributesW(file.c_str(),hidden ? now|FILE_ATTRIBUTE_HIDDEN : now&~DWORD(FILE_ATTRIBUTE_HIDDEN));
#else
    Q_UNUSED(path);Q_UNUSED(hidden); // The names already start with a dot.
#endif
}
GrowingFolder::GrowingFolder(const QString &into) {
    const auto name=".fluxdesk-"+QString::number(QRandomGenerator::system()->generate64(),36);
    if (!QDir(into).mkdir(name)) return;
    place=QDir(into).filePath(name);
    setHidden(place,true);
}
GrowingFolder::~GrowingFolder() {if (isValid()) QDir(place).removeRecursively();}
QString unusedPath(const QString &folder,const QString &name,int attempt) {
    const QDir dir(folder);
    if (!attempt) return dir.filePath(name);
    const QFileInfo info(name);
    const auto base=info.completeBaseName(),suffix=info.suffix();
    if (base.isEmpty() || suffix.isEmpty()) return dir.filePath(QString("%1 (%2)").arg(name).arg(attempt));
    return dir.filePath(QString("%1 (%2).%3").arg(base).arg(attempt).arg(suffix));
}
QString unpackFolder(QIODevice &zip,const QString &into,const QString &name) {
    // The peer wrote this archive, so treat every field as untrusted. Accept
    // only the stored entries packFolder produces and refuse anything else.
    if (!portable(name) || !zip.seek(0)) return {};
    GrowingFolder work(into);
    if (!work.isValid()) {
        qCWarning(lcFiles).noquote()<<"Could not unpack the received folder"<<QString("\"%1\" in").arg(name)<<QDir::toNativeSeparators(into)+": a folder cannot be made there.";
        return {};
    }
    const QDir root(work.path());
    QSet<QString> seen;
    for (int count=0;;++count) {
        const auto header=zip.read(30);
        auto n16=[&](int at){return qFromLittleEndian<quint16>(header.constData()+at);};
        auto n32=[&](int at){return qFromLittleEndian<quint32>(header.constData()+at);};
        if (header.size()!=30) return {};
        if (n32(0)==0x02014b50 && count) break;
        const qint64 size=n32(18);
        const int length=n16(26);
        if (n32(0)!=0x04034b50 || n16(6)!=0x0800 || n16(8) || n32(22)!=size || n16(28) ||
            !length || length>1025 || count>=maxItems) return {};
        const auto raw=zip.read(length);
        auto path=QString::fromUtf8(raw);
        if (raw.size()!=length || path.toUtf8()!=raw || size>zip.size()-zip.pos()) return {};
        const bool folder=path.endsWith('/');
        if (folder) path.chop(1);
        const auto parts=path.split('/');
        const auto normalized=path.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (parts.size()>32 || seen.contains(normalized) ||
            !std::all_of(parts.begin(),parts.end(),portable)) return {};
        seen.insert(normalized);
        if (folder) {
            if (size || !root.mkpath(path)) return {};
            continue;
        }
        if (parts.size()>1 && !root.mkpath(path.section('/',0,-2))) return {};
        QFile file(root.filePath(path));
        const auto data=zip.read(size);
        if (data.size()!=size || !file.open(QIODevice::WriteOnly|QIODevice::NewOnly) ||
            file.write(data)!=size || !file.flush()) {
            if (file.error()!=QFileDevice::NoError)
                qCWarning(lcFiles).noquote()<<"Could not unpack"<<QDir::toNativeSeparators(file.fileName())+":"<<file.errorString();
            return {};
        }
    }
    for (int i=0,tries=0;i<10000;) {
        const auto target=unusedPath(into,name,i);
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {++i;continue;}
        if (QDir().rename(work.path(),target)) {work.keep();setHidden(target,false);return target;}
        // Antivirus may hold a file it has just seen. Runs on the file worker.
        if (++tries==20) {
            qCWarning(lcFiles).noquote()<<"Could not move the received folder to"<<QDir::toNativeSeparators(target)<<"after 20 attempts.";
            return {};
        }
        QThread::msleep(50);
    }
    return {};
}
}
