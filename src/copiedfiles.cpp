#include "copiedfiles.h"
#include "clipboard.h"
#include "collaboration.h"
#include "dropfolder.h"
#include "folder.h"
#include "language.h"
#include "localclipboard.h"
#include "log.h"
#include "workspace.h"
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFuture>
#include <QGuiApplication>
#include <QLabel>
#include <QLocale>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <filesystem>
#include <limits>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
namespace {
constexpr auto listType="text/uri-list",gnomeType="x-special/gnome-copied-files";
constexpr auto prefix="files-";
constexpr int hour=3600'000;
QSet<QString> inUse; // The names of the folders that something here needs. Main thread only.
bool own(const QString &name) {
    static const QRegularExpression pattern("^files-[0-9a-z]{1,13}$");
    return pattern.match(name).hasMatch();
}
// How long the files stay once nothing here needs them: ten minutes, and the
// time to copy them at a megabyte a second, as onto a slow stick.
qint64 patience(qint64 bytes) {return 600'000+bytes/1000;}
qint64 measure(const QString &folder) {
    qint64 bytes=0;
    for (QDirIterator all(folder,QDir::Files|QDir::Hidden|QDir::System,QDirIterator::Subdirectories);all.hasNext();) bytes+=all.nextFileInfo().size();
    return bytes;
}
// Follows no link, so that nothing outside of the folder goes with it.
bool erase(const QString &folder) {
    bool all=true;
    for (const auto &info:QDir(folder).entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot)) {
        const auto path=info.filePath();
        const bool link=linked(info);
        if (info.isDir() && !link) {all&=erase(path);continue;}
        // For Windows a link to a folder is a folder.
        if (QFile::remove(path) || (link && QDir().rmdir(path))) continue;
        if (!link) QFile::setPermissions(path,QFile::permissions(path)|QFileDevice::WriteOwner|QFileDevice::WriteUser);
        all&=!link && QFile::remove(path);
    }
    return QDir().rmdir(folder) && all;
}
// Says after how many ms another look is due, or 0 for none.
qint64 clean(const QString &base,const QSet<QString> &needed,bool spareNewest) {
    qint64 next=0;
    const auto again=[&next](qint64 ms){next=next?qMin(next,ms):ms;};
    const auto now=QDateTime::currentDateTimeUtc();
    for (const auto &info:QDir(base).entryInfoList({QString(prefix)+'*'},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot,QDir::Time)) {
        if (!own(info.fileName()) || linked(info) || needed.contains(info.fileName())) continue;
        if (std::exchange(spareNewest,false)) {again(hour);continue;}
        // A clock that was wrong must not keep them for years.
        const auto age=qAbs(info.lastModified().toUTC().msecsTo(now)),due=patience(measure(info.filePath()));
        if (age<due) again(due-age+1000);
        else if (!erase(info.filePath())) again(hour);
    }
    return next;
}
// The Store's version of an app sees its new folders where no other program
// does. This is where they really are.
QString everywhere(const QString &folder) {
#ifdef Q_OS_WIN
    const auto name=QDir::toNativeSeparators(folder).toStdWString();
    const auto handle=CreateFileW(name.c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if (handle==INVALID_HANDLE_VALUE) return folder;
    std::wstring real(32768,L'\0');
    const auto length=GetFinalPathNameByHandleW(handle,real.data(),DWORD(real.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    CloseHandle(handle);
    if (!length || length>=real.size()) return folder;
    const auto path=QString::fromWCharArray(real.data(),qsizetype(length));
    if (!path.startsWith("\\\\?\\") || path.startsWith("\\\\?\\UNC\\")) return folder;
    const auto plain=QDir::fromNativeSeparators(path.mid(4));
    return QFileInfo(plain).isDir()?plain:folder;
#else
    return folder;
#endif
}
QByteArray gnomeList(const QList<QUrl> &urls) {
    QByteArray list("copy");
    for (const auto &url:urls) list+='\n'+url.toEncoded();
    return list;
}
QList<QUrl> places(const QStringList &paths) {
    QList<QUrl> urls;
    for (const auto &path:paths) urls.append(QUrl::fromLocalFile(path));
    return urls;
}
}
QString CopiedFolder::home() {
    const auto cache=QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    return cache.isEmpty()?cache:QDir(cache).filePath("copied");
}
std::shared_ptr<CopiedFolder> CopiedFolder::make() {
    const auto base=home();
    const auto name=prefix+QString::number(QRandomGenerator::system()->generate64(),36);
    bool made=!base.isEmpty() && QDir().mkpath(base);
#ifdef Q_OS_WIN
    made=made && QDir(base).mkdir(name); // As private as everything there.
#else
    made=made && QDir(base).mkdir(name,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
#endif
    if (!made) {
        qCWarning(lcFiles).noquote()<<"Could not make a folder for copied files in"<<QDir::toNativeSeparators(base);
        return {};
    }
    inUse.insert(name);
    return std::shared_ptr<CopiedFolder>(new CopiedFolder(QDir(base).filePath(name)));
}
CopiedFolder::~CopiedFolder() {
    inUse.remove(QFileInfo(place).fileName());
    if (shown) {
        // The time that they wait begins now, also if this app ends meanwhile.
        std::error_code ignored;
        std::filesystem::last_write_time(std::filesystem::path(place.toStdU16String()),std::filesystem::file_time_type::clock::now(),ignored);
        if (qApp) QTimer::singleShot(0,qApp,&CopiedFolder::sweep);
    } else if (qApp) QThreadPool::globalInstance()->start([folder=place]{erase(folder);});
    else erase(place);
}
QStringList CopiedFolder::files() const {
    const QDir seen(everywhere(place));
    QStringList result;
    for (const auto &name:QDir(place).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,QDir::Name))
        if (!name.startsWith('.')) result.append(seen.filePath(name));
    return result;
}
void CopiedFolder::sweep() {
    static QPointer<QTimer> look;
    const auto base=home();
    if (!qApp || base.isEmpty() || !QFileInfo(base).isDir()) return;
    if (!look) {
        look=new QTimer(qApp);look->setSingleShot(true);
        QObject::connect(look,&QTimer::timeout,look,&CopiedFolder::sweep);
    }
    // What an earlier run placed may still be there to paste.
    const auto *data=QGuiApplication::clipboard()->mimeData();
    const auto formats=data && !LocalClipboard::shared().author()?data->formats():QStringList();
    const bool earlier=std::any_of(formats.begin(),formats.end(),[](const QString &f){return f.contains(QLatin1String(ClipboardText::marker));});
    QtConcurrent::run([base,needed=inUse,earlier]{return clean(base,needed,earlier);}).then(look.data(),[](qint64 next){
        if (next && look) look->start(int(qMin<qint64>(next,std::numeric_limits<int>::max())));
    });
}
std::unique_ptr<QMimeData> filesToPaste(const QStringList &paths) {
    auto data=std::make_unique<QMimeData>();
    const auto urls=places(paths);
    data->setUrls(urls);
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    data->setData(gnomeType,gnomeList(urls)); // Older file managers of GNOME, Cinnamon and Xfce paste nothing else.
#endif
    return data;
}
void LaterFiles::fill(const QStringList &paths) {files=paths;urls=places(paths);}
QStringList LaterFiles::formats() const {return QMimeData::formats()+QStringList{listType,gnomeType};}
QVariant LaterFiles::retrieveData(const QString &type,QMetaType wanted) const {
    if (type==QLatin1String(listType)) {
        QVariantList list;
        for (const auto &url:urls) list.append(url);
        return list;
    }
    if (type==QLatin1String(gnomeType)) return urls.isEmpty()?QByteArray():gnomeList(urls);
    return QMimeData::retrieveData(type,wanted);
}
QString cannotPaste(const QMimeData *source,bool allowed) {
    if (!source) return {};
    const auto urls=source->urls();
    const bool files=std::any_of(urls.begin(),urls.end(),[](const QUrl &url){return url.isLocalFile();});
    // Only the room for files of another session, which are not here.
    const bool room=source->hasFormat(ClipboardText::marker) && source->text().isEmpty() && !source->hasImage();
    if (!files && !room) return {};
    if (!allowed) return tr("The other computer does not take files in this session, so nothing was pasted.");
    if (room) return tr("The copied files did not arrive, so there is nothing to paste.");
    if (urls.size()>mostPaths) return tr("More than %1 files and folders do not go at once. Put them in one folder and copy that.").arg(mostPaths);
    return localPaths(source).isEmpty()?tr("Files from this place cannot be pasted in a session. Copy them to a folder on a disk of this computer first."):QString();
}

// The host has always told that files were copied, and their number, with
// \xffN on the way of the clipboard. New are two messages among those about
// drags. Both ways can overtake each other, so only the number counts.
//   Gc number(4) place   to the host: send these, marked with this place
//   Gx place why         to the viewer: they do not come
// The files come like any others. See FileSkill for who knows this.
namespace {
constexpr int moment=5000; // What was copied there just before someone left is still theirs.
}
bool Collaboration::mayLend() const {return hosting && controlled && (flags&Files) && syncing();}
// Only the names, as the clipboard has them. Nobody looks for the files yet.
void Collaboration::lend(quint32 serial,const QMimeData *source) {
    lent={};
    if (source) lent={serial,localPaths(source),source->urls().size()>mostPaths};
}
void Collaboration::lendFiles(const QByteArray &b) {
    if (b.size()!=7 || !b[6]) return;
    const auto serial=qFromBigEndian<quint32>(b.constData()+2);
    const auto place=quint8(b[6]);
    if (!mayLend() || !(peerSkills&Bundles) || !serial || serial!=lent.serial) return refuseFiles(place,LentFiles::Gone);
    if (lent.paths.isEmpty()) return refuseFiles(place,lent.many?LentFiles::TooMany:LentFiles::Unreadable);
    if (std::count_if(queue.cbegin(),queue.cend(),[](const Outgoing &o){return o.asked;})>=8) return refuseFiles(place,LentFiles::Later);
    qCInfo(lcFiles)<<"The viewer fetches"<<lent.paths.size()<<"files or folders that were copied on this computer.";
    queue.append({lent.paths,place,{},{},{},true});
    sendNext();
}
void Collaboration::refuseFiles(quint8 place,LentFiles::Refusal why) {send(Files,QByteArray("Gx")+char(place)+char(why));}
// Control, files or the clipboard are no longer shared, so nothing that was
// copied here leaves from now on.
void Collaboration::endLending() {
    lent={};
    for (const auto &next:std::as_const(queue)) if (next.asked) refuseFiles(next.place,LentFiles::Gone);
    queue.removeIf([](const Outgoing &o){return o.asked;});
    if (sending.asked && !packing && transfer.busy()) transfer.cancel();
}

bool Collaboration::canPasteFiles() const {return !hosting && controlled && (peerSkills&CopiesOut) && (flags&Files) && syncing();}
bool Collaboration::copiesUnderway() const {
    return (copies.ticket && copies.coming.wanted) ||
        std::any_of(copies.requests.cbegin(),copies.requests.cend(),[](const FileCopies::Request &r){return r.wanted;});
}
QString Collaboration::copiesAction() const {
    if (!canPasteFiles()) return {};
    if (copiesUnderway()) return copies.percent?tr("Stop getting copied files (%1%)").arg(copies.percent):tr("Stop getting copied files");
    if (!copies.serial) return {};
    return copies.size?tr("Get copied files (%1)").arg(QLocale().formattedDataSize(copies.size)):tr("Get copied files");
}
// Files were copied over there.
void Collaboration::expectFiles(quint32 serial) {
    forgetCopies();
    copies.serial=serial;copies.over=LocalClipboard::shared().revision();
    // Someone else may have copied them, while the person here is at something else.
    const bool here=front || (copies.used.isValid() && copies.used.elapsed()<moment);
    if (!here || !makeRoom()) return tell(tr("Files were copied on the other computer. To paste them on this one, choose Sessions → Get copied files."));
    if (!front) return fetchCopies(false);
    status->setText(tr("Files that you copied there come to this computer when you leave the window of the session."));
}
// Until the files are here, a paste does nothing rather than something old.
bool Collaboration::makeRoom() {
    auto &clipboard=LocalClipboard::shared();
    if (copies.room && clipboard.revision()==copies.over) return true;
    if (!clipboard.open()) return false;
    std::unique_ptr<QMimeData> nothing;
    copies.later.clear();
    if (clipboard.gated()) {
        auto later=std::make_unique<LaterFiles>();
        copies.later=later.get();nothing=std::move(later);
    } else nothing=std::make_unique<QMimeData>();
    clipboard.place(std::move(nothing),this);
    copies.over=agreed=clipboard.revision();copies.room=true;echo=Echo::None;
    return true;
}
void Collaboration::askForCopies(FileCopies::Request request) {
    lastFetch=quint8(lastFetch%255+1);
    fetches.remove(lastFetch);places.remove(lastFetch);
    request.serial=copies.serial;
    QByteArray ask("Gc\0\0\0\0\0",7);
    qToBigEndian(copies.serial,ask.data()+2);ask[6]=char(lastFetch);
    copies.requests.insert(lastFetch,std::move(request));
    send(Files,ask);
}
void Collaboration::fetchCopies(bool chosen) {
    // Making room looks at the clipboard, where something newer may be by now.
    if (!canPasteFiles() || !copies.serial || copiesUnderway() || !makeRoom() || !copies.serial) return;
    copies.tried=true;copies.percent=0;
    FileCopies::Request request;
    request.chosen=chosen;
    // Whoever chose them saw their size. They may have grown a little since.
    request.most=chosen?qMax(copies.limit,copies.size+copies.size/8):copies.limit;
    askForCopies(std::move(request));
    tell(tr("The copied files are on their way to this computer. A message says when you can paste them."));
}
void Collaboration::stopCopies() {
    for (auto &request:copies.requests) request.wanted=false;
    if (copies.ticket) {
        copies.coming.wanted=false;
        if (copies.coming.pasted.isEmpty()) transfer.decline(copies.ticket);
    }
    tell(tr("Stopped. The copied files stay on the other computer."));
}
// Something newer was copied, here or there. What is on its way stops, unless
// it was pasted in another session already. With `all` it stops in any case.
void Collaboration::forgetCopies(bool all) {
    copies.serial=0;copies.size=0;copies.over=0;copies.room=copies.tried=false;copies.later.clear();
    for (auto &request:copies.requests) {request.wanted=false;if (all) request.pasted.clear();}
    if (!copies.ticket) return;
    copies.coming.wanted=false;
    if (all) copies.coming.pasted.clear();
    if (copies.coming.pasted.isEmpty()) transfer.decline(copies.ticket);
}
void Collaboration::endCopies() {
    auto open=copies.requests.values();
    if (copies.ticket) open.append(copies.coming);
    const bool awaited=copiesUnderway();
    forgetCopies(true);
    const auto text=tr("The copied files did not arrive, because the session ended or no longer shares them.");
    if (awaited) tell(text);
    for (const auto &request:std::as_const(open)) for (const auto &[to,at]:request.pasted) if (to) to->tell(text);
}
void Collaboration::copiesFront(bool on) {
    auto &clipboard=LocalClipboard::shared();
    if (!on) {
        copies.used.start();
        if (copies.serial && !copies.tried && clipboard.revision()==copies.over) fetchCopies(false);
        return;
    }
    // A file manager that looked before the files were here looks again.
    if (!copies.later || copies.later->paths().isEmpty() || !clipboard.open()) return;
    const auto files=copies.later->paths();
    const auto folder=clipboard.keeps();
    copies.later.clear();
    clipboard.place(filesToPaste(files),this);clipboard.keep(folder);
    agreed=clipboard.revision();
}
// Someone pastes in another session what was copied in this one and is not
// here yet. It goes there as soon as it is.
bool Collaboration::passCopies(Collaboration *to,QWidget *window,QPoint at) {
    if (!canPasteFiles() || !copies.serial) return false;
    const std::pair<QPointer<Collaboration>,quint8> target{to,to->placeAt(window,at)};
    const auto open=std::find_if(copies.requests.begin(),copies.requests.end(),[](const FileCopies::Request &r){return r.wanted;});
    if (copies.ticket && copies.coming.wanted) copies.coming.pasted.append(target);
    else if (open!=copies.requests.end()) open->pasted.append(target);
    else {
        // They are not coming here, so they only pass through.
        FileCopies::Request request;
        request.wanted=false;request.passes=true;request.pasted.append(target);
        askForCopies(std::move(request));
    }
    to->tell(tr("The copied files are on their way from the other session."));
    return true;
}
// Files are offered. True if this side asked for them because they were copied.
bool Collaboration::copiesOffered() {
    const auto it=copies.requests.constFind(offeredPlace);
    if (it==copies.requests.constEnd()) return false;
    auto request=*it;
    copies.requests.erase(it);offeredPlace=0;
    const auto refuse=[this](const QString &why){
        // The end of this transfer is no news then.
        copies.ticket=transfer.ticket();copies.coming={};copies.coming.wanted=false;copies.folder.reset();
        transfer.decline(copies.ticket);
        if (!why.isEmpty()) tell(why);
        return true;
    };
    if (!canPasteFiles() || (!request.wanted && request.pasted.isEmpty())) return refuse({});
    if (request.passes) {
        const auto [to,place]=request.pasted.first();
        if (!to || !to->takesFiles()) return refuse(tr("The other session has ended, so nothing was sent there."));
        destination=to;passingPlace=place;forwardTicket=transfer.ticket();
        transfer.acceptForForward();
        return true;
    }
    const auto size=transfer.size();
    if (request.wanted) copies.size=size;
    if (transfer.bundled()>mostPaths) {
        qCWarning(lcFiles)<<"The other computer sends"<<transfer.bundled()<<"copied files at once, which is more than it may.";
        return refuse(tr("The copied files did not arrive."));
    }
    const auto large=tr("%1 were copied there, which do not come by themselves. Choose Sessions → Get copied files.").arg(QLocale().formattedDataSize(size));
    if (request.pasted.isEmpty() && size>request.most) return refuse(large);
    const auto folder=CopiedFolder::make();
    if (!folder) return refuse(tr("Cannot create a private folder for the copied files."));
    // Nobody asked for what comes by itself, so it must not fill the disk either.
    const QStorageInfo disk(folder->path());
    if (request.pasted.isEmpty() && !request.chosen && size>copies.limit/10 && disk.isValid() && disk.bytesAvailable()-size<copies.spare) return refuse(large);
    copies.folder=folder;copies.ticket=transfer.ticket();copies.coming=std::move(request);
    copies.percent=copies.damaged=0;copies.why.clear();
    transfer.acceptInto(copies.folder->path());
    return true;
}
void Collaboration::copiesRefused(quint8 place,int why) {
    const auto it=copies.requests.constFind(place);
    if (it==copies.requests.constEnd()) return;
    const auto request=*it;
    copies.requests.erase(it);
    // Without a reason they are still there, and the menu goes on offering them.
    if (why && request.serial==copies.serial) copies.serial=0;
    const auto text=why==LentFiles::TooMany?tr("More than %1 files and folders were copied there. Put them in one folder and copy that.").arg(mostPaths):
        why==LentFiles::Unreadable?tr("The other computer cannot read the copied files."):
        why==LentFiles::Gone?tr("The copied files are no longer there to fetch. Copy them again."):tr("The copied files did not arrive.");
    if (request.wanted) tell(text);
    for (const auto &[to,at]:request.pasted) if (to) to->tell(text);
}
// The words for the transfer that brings them. Nobody chose its folder, so
// nobody has to read about it.
QString Collaboration::copiesStatus(const QString &text,int percent) {
    copies.percent=percent;
    if (!transfer.busy()) {copies.why=text;return tr("No transfer in progress.");}
    // Another session placed something newer meanwhile.
    if (copies.ticket && copies.coming.wanted && LocalClipboard::shared().revision()!=copies.over) forgetCopies();
    return transfer.paused()?tr("Paused"):tr("Getting the copied files");
}
void Collaboration::copiesEnded(bool arrived) {
    const auto request=std::exchange(copies.coming,{});
    const auto folder=std::exchange(copies.folder,{});
    const auto why=std::exchange(copies.why,{});
    const int damaged=std::exchange(copies.damaged,0);
    copies.ticket=0;copies.percent=0;
    if (!folder) return; // It was declined here.
    const auto files=arrived?folder->files():QStringList();
    if (files.isEmpty()) {
        const auto text=tr("The copied files did not arrive.")+(why.isEmpty()?why:' '+why);
        if (request.wanted) tell(text);
        for (const auto &[to,at]:request.pasted) if (to) to->tell(text);
        return;
    }
    if (request.chosen) Workspace::log("File transfer","Received");
    for (const auto &[to,at]:request.pasted) if (to) {folder->show();to->sendPaths(files,at,folder);}
    if (!request.wanted) return;
    auto &clipboard=LocalClipboard::shared();
    // The same rule as for text: never over something newer.
    if (clipboard.revision()!=copies.over) return forgetCopies();
    if (clipboard.open()) {
        copies.later.clear();
        clipboard.place(filesToPaste(files),this);
        agreed=clipboard.revision();
    } else if (copies.later) copies.later->fill(files); // What keeps their place names them from now on.
    else return tell(tr("The copied files did not arrive."));
    clipboard.keep(folder);folder->show();
    copies.serial=0;copies.size=0;copies.room=false;copies.over=clipboard.revision();
    auto text=files.size()==1?tr("%1 from the other computer is on your clipboard. Paste it where you need it.").arg(QFileInfo(files.first()).fileName()):
        tr("%1 items from the other computer are on your clipboard. Paste them where you need them.").arg(files.size());
    if (damaged) text+=' '+(damaged==1?tr("1 file could not be read on the other computer."):tr("%1 files could not be read on the other computer.").arg(damaged));
    tell(text);
}
}
