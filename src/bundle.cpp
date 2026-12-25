#include "bundle.h"
#include "folder.h"
#include "language.h"
#include "log.h"
#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QFileInfo>
#include <QThread>
#include <QtEndian>
#include <cstring>

namespace flux {
namespace {
enum Kind { End, File, Folder };
enum Flag { Program=1 };
constexpr int fixed=20;             // Bytes of an entry before its path.
constexpr int digestSize=32;
constexpr int maxPath=4000,maxDepth=64;
constexpr qsizetype maxEntries=1000000;
constexpr qint64 maxTotal=qint64(1)<<40;
// The other system may not save every name. A close one is better than none.
// Without what is in the middle, and never with half a character.
QString shorter(QString name,int bytes) {
    while (name.toUtf8().size()>bytes) {
        auto at=name.size()/2;
        if (name[at].isLowSurrogate() && at) --at;
        name.remove(at,name[at].isHighSurrogate()?2:1);
    }
    return name;
}
QString savable(QString name) {
    if (portable(name)) return name;
    for (auto &c:name) if (QStringView(u"\\/:*?\"<>|").contains(c) || c.category()==QChar::Other_Control || c.category()==QChar::Other_Format) c='_';
    while (name.endsWith('.') || name.endsWith(' ')) {name.chop(1);name+='_';}
    name=shorter(name,200);
    return portable(name)?name:portable('_'+name)?'_'+name:QString();
}
}
BundlePlan planBundle(const QStringList &paths) {
    BundlePlan plan;
    struct Step {QString source,path;int depth;};
    // Names that differ only in case or accents are one on some systems.
    QHash<QString,QSet<QString>> taken;
    const auto free=[&taken](const QString &folder,const QString &name){
        auto &names=taken[folder];
        for (int i=0;;++i) {
            // With room for the number.
            const auto next=QFileInfo(unusedPath("/",i?shorter(name,200):name,i)).fileName();
            const auto key=next.normalized(QString::NormalizationForm_C).toCaseFolded();
            if (!names.contains(key)) {names.insert(key);return next;}
        }
    };
    const auto leave=[&plan](const QString &path,const char *why){
        ++plan.left;
        qCInfo(lcFiles).noquote()<<"Leaving out"<<QDir::toNativeSeparators(path)+":"<<why;
    };
    for (const auto &chosen:paths) {
        QVector<Step> stack{{QDir::cleanPath(chosen),{},0}};
        const auto before=plan.items.size();
        while (!stack.isEmpty()) {
            const auto step=stack.takeLast();
            const QFileInfo info(step.source);
            const bool outer=!step.depth;
            if (linked(info)) {leave(step.source,"it is a link");continue;}
            if (!info.exists() || !info.isReadable() || (!info.isDir() && !info.isFile())) {leave(step.source,"it cannot be read");continue;}
            const auto plain=savable(info.fileName());
            const auto name=plain.isEmpty()?plain:free(step.path,plain);
            const auto path=outer?name:step.path+'/'+name;
            if (name.isEmpty() || path.toUtf8().size()>maxPath || step.depth>=maxDepth) {leave(step.source,"its name or place cannot be saved elsewhere");continue;}
            BundlePlan::Item item{info.absoluteFilePath(),path,info.isDir()?0:info.size(),info.lastModified().toMSecsSinceEpoch(),info.isDir(),false};
#ifndef Q_OS_WIN
            item.program=!item.folder && info.permission(QFileDevice::ExeOwner);
#endif
            plan.items.append(item);
            plan.total+=fixed+path.toUtf8().size()+(item.folder?0:item.size+digestSize);
            if (plan.items.size()>maxEntries || plan.total>maxTotal) {
                plan.error=tr("Choose at most 1 TiB in 1,000,000 files at once.");
                return plan;
            }
            if (!item.folder) continue;
            // The last one is next, so that a folder stays in one piece.
            const auto inside=QDir(step.source).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::System,QDir::Name|QDir::Reversed);
            for (const auto &entry:inside) if (!entry.fileName().startsWith('.') && !entry.isHidden())
                stack.append({entry.absoluteFilePath(),path,step.depth+1});
        }
        if (plan.items.size()>before && !plan.chosen++) plan.first=plan.items[before].path;
    }
    plan.total+=1;
    if (!plan.chosen) plan.error=tr("Choose readable files or folders on this computer.");
    return plan;
}
void BundleSource::next() {
    if (++at==plan.items.size()) {words=QByteArray(1,char(End));return;}
    const auto &item=plan.items[at];
    const auto path=item.path.toUtf8();
    words=QByteArray(fixed,0);
    words[0]=char(item.folder?Folder:File);words[1]=char(item.program?Program:0);
    qToBigEndian(quint16(path.size()),words.data()+2);
    qToBigEndian(item.size,words.data()+4);
    qToBigEndian(item.time,words.data()+12);
    words+=path;
    if (item.folder) return;
    inside=true;left=item.size;spoiled=false;hash.reset();
    file.setFileName(item.source);
    if (!file.open(QIODevice::ReadOnly)) {
        spoiled=true;
        qCWarning(lcFiles).noquote()<<"Could not read"<<QDir::toNativeSeparators(item.source)+":"<<file.errorString();
    }
}
qint64 BundleSource::readData(char *data,qint64 most) {
    qint64 given=0;
    while (given<most) {
        if (!words.isEmpty()) {
            const auto n=qMin<qint64>(most-given,words.size());
            memcpy(data+given,words.constData(),size_t(n));
            words.remove(0,n);given+=n;
        } else if (left) {
            const auto wanted=qMin(most-given,left);
            auto n=spoiled?0:file.read(data+given,wanted);
            if (n>0) hash.addData({data+given,n});
            else {
                // The size is announced, so the rest is empty. The digest says that it is wrong.
                if (!std::exchange(spoiled,true))
                    qCWarning(lcFiles).noquote()<<"The file changed while it was sent:"<<QDir::toNativeSeparators(plan.items[at].source);
                memset(data+given,0,size_t(wanted));n=wanted;
            }
            left-=n;given+=n;
        } else if (std::exchange(inside,false)) {
            words=spoiled?QByteArray(digestSize,0):hash.result();
            broken+=spoiled;
            file.close();
        } else if (at<plan.items.size()) next();
        else break;
    }
    return given;
}
BundleSink::~BundleSink() {
    if (file) file->close();
}
bool BundleSink::fail(const QString &why,const QString &more) {
    if (error.isEmpty()) {error=why;detail=more;}
    return false;
}
bool BundleSink::write(QByteArrayView data) {
    while (!data.isEmpty()) {
        if (!error.isEmpty() || ended) return fail(tr("The files did not arrive as they should."),"more data after the end");
        if (part==Part::Data) {
            const auto n=qMin<qint64>(left,data.size());
            QFileDevice *to=loose?static_cast<QFileDevice *>(loose.get()):file.get();
            if (to->write(data.data(),n)!=n) return fail(tr("File write failed."),QDir::toNativeSeparators(to->fileName())+": "+to->errorString());
            hash.addData(data.first(n));
            left-=n;data=data.sliced(n);
            if (!left) part=Part::Digest;
            continue;
        }
        if (part==Part::Header && words.isEmpty() && data[0]==char(End)) {
            ended=true;
            if (!settle()) return false;
            data=data.sliced(1);
            continue;
        }
        const qsizetype wanted=part==Part::Header?fixed:part==Part::Path?length:digestSize;
        const auto n=qMin(wanted-words.size(),data.size());
        words.append(data.data(),n);data=data.sliced(n);
        if (words.size()<wanted) return true;
        const auto whole=std::exchange(words,{});
        if (part==Part::Header) {
            kind=quint8(whole[0]);flags=quint8(whole[1]);
            length=qFromBigEndian<quint16>(whole.constData()+2);
            size=qFromBigEndian<qint64>(whole.constData()+4);
            time=qFromBigEndian<qint64>(whole.constData()+12);
            if ((kind!=File && kind!=Folder) || !length || length>maxPath || size<0 || size>maxTotal || (kind==Folder && size))
                return fail(tr("The files did not arrive as they should."),QString("an entry of kind %1 with a path of %2 and %3 bytes").arg(kind).arg(length).arg(size));
            part=Part::Path;
        } else if (part==Part::Path) {
            path=QString::fromUtf8(whole);
            const auto steps=path.split('/');
            if (path.toUtf8()!=whole || steps.size()>maxDepth || !std::all_of(steps.begin(),steps.end(),portable))
                return fail(tr("The files did not arrive as they should."),"a path that cannot be saved");
            if (!begin()) return false;
            if (kind==Folder) part=Part::Header;
            else {part=size?Part::Data:Part::Digest;left=size;hash.reset();}
        } else {
            if (!finish(whole)) return false;
            part=Part::Header;
        }
    }
    return true;
}
bool BundleSink::begin() {
    if (++entries>maxEntries) return fail(tr("The files did not arrive as they should."),"too many entries");
    const auto name=path.section('/',0,0),inner=path.section('/',1);
    if (inner.isEmpty() || name!=top) {
        if (!settle()) return false;
        if (++tops>most) return fail(tr("The files did not arrive as they should."),"more files and folders than announced");
        if (kind==File && inner.isEmpty()) {
            // Next to where it goes, so that saving it is only a new name.
            loose=std::make_unique<QTemporaryFile>(QDir(into).filePath(".fluxdesk-XXXXXX.part"));
            if (!loose->open() || loose->fileName().isEmpty())
                return fail(tr("Cannot save to the folder for received files."),QDir::toNativeSeparators(into)+": "+loose->errorString());
            setHidden(loose->fileName(),true);
            return true;
        }
        top=name;names.clear();
        work=std::make_unique<GrowingFolder>(into);
        if (!work->isValid()) return fail(tr("Cannot save to the folder for received files."),QDir::toNativeSeparators(into)+": a folder cannot be made");
        if (inner.isEmpty()) return true;
    }
    const QDir root(work->path());
    if (kind==Folder) {
        if (root.mkpath(inner)) return true;
        return fail(tr("File write failed."),QDir::toNativeSeparators(root.filePath(inner))+": the folder cannot be made");
    }
    const auto folder=inner.section('/',0,-2),own=inner.section('/',-1);
    if (!folder.isEmpty() && !root.mkpath(folder)) return fail(tr("File write failed."),QDir::toNativeSeparators(root.filePath(folder))+": the folder cannot be made");
    // Names that differ only in case are one on some systems.
    for (int i=0;i<10000;++i) {
        const auto place=unusedPath(folder.isEmpty()?root.path():root.filePath(folder),own,i);
        const auto key=place.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (names.contains(key)) continue;
        file=std::make_unique<QFile>(place);
        if (file->open(QIODevice::WriteOnly|QIODevice::NewOnly)) {names.insert(key);return true;}
        if (!QFileInfo::exists(place)) break;
    }
    return fail(tr("File write failed."),QDir::toNativeSeparators(root.filePath(inner))+": "+(file?file->errorString():QString("too many of that name")));
}
bool BundleSink::finish(QByteArrayView digest) {
    QFileDevice *done=loose?static_cast<QFileDevice *>(loose.get()):file.get();
    if (!done->flush()) return fail(tr("File write failed."),QDir::toNativeSeparators(done->fileName())+": "+done->errorString());
    const bool whole=QByteArrayView(hash.result())==digest;
    if (!whole) {
        ++damaged;
        qCWarning(lcFiles).noquote()<<QString("\"%1\" could not be read completely on the other computer, so it is not kept.").arg(path);
        if (loose) loose.reset();else {file->close();file->remove();file.reset();}
        return true;
    }
#ifndef Q_OS_WIN
    // A temporary file is for one person. Any other file here can be read as the folder allows.
    if (loose) done->setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ReadGroup|QFileDevice::ReadOther);
#endif
    if (time>0) done->setFileTime(QDateTime::fromMSecsSinceEpoch(time),QFileDevice::FileModificationTime);
    if (flags&Program) done->setPermissions(done->permissions()|QFileDevice::ExeOwner|QFileDevice::ExeUser);
    if (!loose) {file->close();file.reset();return true;}
    const auto name=path;
    for (int i=0;i<10000;++i) {
        const auto place=unusedPath(into,name,i);
        if (QFileInfo::exists(place) || QFileInfo(place).isSymLink()) continue;
        if (loose->rename(place)) {
            loose->setAutoRemove(false);loose.reset();
            setHidden(place,false);places.append(place);
            return true;
        }
        if (!QFileInfo::exists(place)) break;
    }
    return fail(tr("Could not save %1.").arg(name),QDir::toNativeSeparators(into)+": "+loose->errorString());
}
bool BundleSink::settle() {
    if (!work) return true;
    for (int i=0,tries=0;i<10000;) {
        const auto place=unusedPath(into,top,i);
        if (QFileInfo::exists(place) || QFileInfo(place).isSymLink()) {++i;continue;}
        if (QDir().rename(work->path(),place)) {
            work->keep();work.reset();top.clear();
            setHidden(place,false);places.append(place);
            return true;
        }
        // Antivirus may hold a file it has just seen.
        if (++tries==40) break;
        QThread::msleep(50);
    }
    return fail(tr("Could not save %1.").arg(top),QDir::toNativeSeparators(into)+": the folder cannot be renamed");
}
}
