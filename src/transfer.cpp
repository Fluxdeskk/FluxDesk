#include "transfer.h"
#include "language.h"
#include "folder.h"
#include "log.h"
#include <QDir>
#include <QThread>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QtEndian>
#include <filesystem>
#include <lz4.h>

namespace flux {
namespace {
constexpr qint64 maxFile=1024LL*1024*1024;   // What version 1.0.0 takes.
constexpr qint64 maxWideFile=1024*maxFile;
constexpr int chunk=FileWindow::chunk;
constexpr int legacyWindow=16*chunk;
bool validName(const QString &s) {
    static const QRegularExpression refused(R"([\\/:*?"<>|\p{C}])");
    return !s.trimmed().isEmpty() && s!="." && s!=".." && s.toUtf8().size()<=240 && !s.contains(refused);
}
// Device names and trailing dots are valid on the wire but not on Windows.
QString localName(const QString &name) {
    static const QRegularExpression reserved(R"(^(con|prn|aux|nul|com[0-9\x{b9}\x{b2}\x{b3}]|lpt[0-9\x{b9}\x{b2}\x{b3}]) *(?:\.|$)|[. ]$)",
                                             QRegularExpression::CaseInsensitiveOption);
    return name.contains(reserved)?QStringLiteral("download"):name;
}
// The file and what the system said about its last operation, for the log.
QString fileError(const QFileDevice &file) {
    if (file.error()==QFileDevice::NoError) return {};
    return QDir::toNativeSeparators(file.fileName())+": "+file.errorString();
}
// "in 3.2 s at 1.4 MiB/s", for the line that ends a transfer.
QString pace(qint64 bytes,const QElapsedTimer &since) {
    const auto ms=since.isValid()?since.elapsed():0;
    return QString("in %1 at %2/s").arg(Log::duration(ms),Log::size(bytes*1000/qMax<qint64>(1,ms)));
}
}
Transfer::Transfer(QObject *parent) : QObject(parent) {
    delayedAck.setParent(this);
    timeout.setParent(this);
    source.setParent(this);
    partialInput.setParent(this);
    delayedAck.setSingleShot(true);
    delayedAck.setTimerType(Qt::PreciseTimer);
    connect(&delayedAck,&QTimer::timeout,this,[this]{
        if (state==Receiving && done>confirmed) acknowledge();
    });
    timeout.setSingleShot(true);
    connect(&timeout,&QTimer::timeout,this,[this]{retainPartial();reset(tr("Transfer timed out."),true);});
}
Transfer::~Transfer() {retainPartial();}
void Transfer::meet(int what,bool room) {
    if (skills==what && spacious==room) return;
    skills=what;spacious=room;flown=false;
}
void Transfer::advertiseFastFiles() {
    if (!windowed || fastLocal) return;
    // Older Transfers ignore packets shorter than a type and 8-byte ID.
    // Only the Files channel advertises block compression and early ACKs.
    fastLocal=true;
    emit send("Z1");
    emit send("Z2"); // Restores folders.
}
bool Transfer::offer(QString path,ForwardCopy copy,ForwardCopy kept) {
    if (busy()) return false;
    holding=std::move(kept);
    const QFileInfo file(path);
    forwarding=std::move(copy);
    filename=forwarding?forwarding->label:file.fileName();
    const auto most=wide()?maxWideFile:maxFile;
    if (forwarding) {
        bundle=forwarding->bundle;
        folder=forwarding->archive && folderPeer;
        if (forwarding->archive && !folder) filename+=".zip";
    }
    source.setFileName(path);
    if (file.absoluteFilePath().startsWith("//") || !file.isFile() || file.isSymLink() ||
        file.isShortcut() || file.isAlias() || file.isJunction() || !validName(filename) || !source.open(QIODevice::ReadOnly)
        || source.size()<0 || source.size()>most) {
        qCWarning(lcFiles).noquote()<<"Could not send"<<QDir::toNativeSeparators(path)+":"<<(source.isOpen()?
            QString("it has %1, more than the limit of %2.").arg(Log::size(source.size()),Log::size(most)):
            QString("it is not a readable regular local file with a portable name."));
        const bool large=source.isOpen() && source.size()>most;
        reset(large?tr("This file is too large for the version of FluxDesk on the other computer. Update it there to send files over 1 GiB.")
                   :tr("Choose a readable regular file with a portable name."));
        return false;
    }
    return begin(source.size());
}
bool Transfer::offerBytes(QString label,QByteArray bytes) {
    if (busy() || !validName(label) || bytes.isEmpty() || bytes.size()>maxFile) return false;
    filename=label;buffer=std::move(bytes);return begin(buffer.size());
}
bool Transfer::offerFolder(QString zipName,QByteArray zip) {
    if (busy() || !zipName.endsWith(".zip")) return false;
    folder=folderPeer;
    if (offerBytes(folder?zipName.chopped(4):zipName,std::move(zip))) return true;
    folder=false;
    return false;
}
bool Transfer::offerBundle(BundlePlan plan) {
    if (busy() || !(skills&Bundles) || !plan.chosen || !validName(plan.first)) return false;
    filename=plan.first;bundle=plan.chosen;
    parts=std::make_unique<BundleSource>(std::move(plan));
    return parts->start() && begin(parts->size());
}
bool Transfer::begin(qint64 size) {
    total=size;done=confirmed=0;hash.reset();
    id.resize(8);qToBigEndian(QRandomGenerator::system()->generate64(),id.data());
    QByteArray info(8,0);qToBigEndian(total,info.data());info+=filename.toUtf8();
    if (bundle) info+='/'+QByteArray::number(bundle);
    if (folder || bundle) info+='/';
    state=Waiting;
    emit update(tr("Waiting for the other computer")+" · "+filename,0);
    packet('O',info);
    return true;
}
void Transfer::acceptForForward() {
    if (state!=Offered) return;
    forwarding=std::make_shared<ForwardFile>();
    if (!forwarding->folder.isValid()) return reset(tr("Cannot create a private temporary folder."),true,forwarding->folder.errorString());
    forwarding->label=filename;forwarding->archive=folder;forwarding->bundle=bundle;
    accept(forwarding->path());
}
bool Transfer::fits(const QString &where) {
    std::error_code error;
    const auto space=std::filesystem::space(std::filesystem::path(where.toStdU16String()),error);
    // Not every disk tells. Then it shows while writing.
    if (error || space.available==static_cast<std::uintmax_t>(-1) || qint64(space.available/2)>total) return true;
    if (qint64(space.available)-total>=64*1024*1024) return true;
    reset(tr("Not enough free space for %1 (%2).").arg(filename,Log::size(total)),true,
          QString("%1 are free in %2").arg(Log::size(qint64(space.available)),QDir::toNativeSeparators(where)));
    return false;
}
void Transfer::accept(QString path) {
    if (state!=Offered || path.isEmpty()) return;
    const QFileInfo target(path);
    if (target.isSymLink() || target.isShortcut() || target.isAlias() || target.isJunction() ||
        (target.exists() && !target.isFile())) return reset(tr("Choose a regular file as the destination."),true,QDir::toNativeSeparators(path));
    if (!fits(target.absolutePath())) return;
    output=std::make_unique<QSaveFile>(path);
    output->setDirectWriteFallback(false);
    if (!output->open(QIODevice::WriteOnly)) return reset(tr("Cannot open destination."),true,fileError(*output));
    hash.reset();done=0;state=Receiving;progress();acknowledge();
}
void Transfer::acceptInto(const QString &directory,const QString &otherwise) {
    if (state!=Offered || directory.isEmpty()) return;
    if (!otherwise.isEmpty() && !QFileInfo(directory).isDir()) {
        qCInfo(lcFiles).noquote()<<"The drop folder"<<QDir::toNativeSeparators(directory)<<"is gone. Saving"<<QString("\"%1\" in").arg(filename)
                                 <<QDir::toNativeSeparators(otherwise)<<"instead.";
        return acceptInto(otherwise);
    }
    if (!QDir().mkpath(directory)) return reset(tr("Cannot create the folder for received files."),true,QDir::toNativeSeparators(directory));
    saveFolder=QDir(directory).absolutePath();
    if (!fits(saveFolder)) return;
    if (bundle) {
        // Like the staging file below, it shows whether the folder can be written.
        QTemporaryFile probe(QDir(saveFolder).filePath(".fluxdesk-XXXXXX.part"));
        if (!probe.open()) {
            const auto why=QDir::toNativeSeparators(saveFolder)+": "+probe.errorString();
            if (!otherwise.isEmpty()) {
                qCWarning(lcFiles).noquote()<<"Could not save"<<QString("\"%1\" in the drop folder %2. Using %3 instead.").arg(filename,why,
                                              QDir::toNativeSeparators(otherwise));
                return acceptInto(otherwise);
            }
            return reset(tr("Cannot save to the folder for received files."),true,why);
        }
        sink=std::make_unique<BundleSink>(saveFolder,bundle);
        hash.reset();done=confirmed=0;state=Receiving;progress();acknowledge();
        return;
    }
    staging=std::make_unique<QTemporaryFile>(QDir(saveFolder).filePath(".fluxdesk-XXXXXX.part"));
    if (!staging->open() || staging->fileName().isEmpty()) {
        const auto why=QDir::toNativeSeparators(saveFolder)+": "+staging->errorString();
        if (!otherwise.isEmpty()) {
            qCWarning(lcFiles).noquote()<<"Could not save"<<QString("\"%1\" in the drop folder %2. Using %3 instead.").arg(filename,why,
                                          QDir::toNativeSeparators(otherwise));
            return acceptInto(otherwise);
        }
        return reset(tr("Cannot save to the folder for received files."),true,why);
    }
    setHidden(staging->fileName(),true);
    hash.reset();done=confirmed=0;state=Receiving;progress();acknowledge();
}
// Called after verification. Another session may be saving the same name, so
// rely on a rename that fails if the destination already exists.
QString Transfer::keepReceived() {
    if (!staging->flush() || staging->size()!=total) return {};
    if (folder) return unpackFolder(*staging,saveFolder,filename);
    const auto name=localName(filename);
    for (int i=0;i<10000;++i) {
        const auto path=unusedPath(saveFolder,name,i);
        if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) continue;
        if (staging->rename(path)) {staging->setAutoRemove(false);setHidden(path,false);return path;}
        if (!QFileInfo::exists(path)) return {};
    }
    return {};
}
void Transfer::acceptResumable(const QString &path,const QString &partial) {
    if (state!=Offered || !windowed || path.isEmpty() || bundle) return;
    const QFileInfo target(path);
    if (!fits(target.absolutePath())) return;
    if (target.exists() || target.isSymLink())
        return reset(tr("Choose a new destination for a resumable transfer."),true,QDir::toNativeSeparators(path));
    destination=target.absoluteFilePath();
    staging=std::make_unique<QTemporaryFile>(destination+".XXXXXX.fluxpart");
    if (!staging->open() || staging->fileName().isEmpty())
        return reset(tr("Cannot create a partial file here."),true,QDir::toNativeSeparators(destination)+": "+staging->errorString());
    hash.reset();done=confirmed=0;
    if (partial.isEmpty()) {
        state=Receiving;progress();acknowledge();return;
    }
    QFileInfo info(partial);
    partialInput.setFileName(partial);
    if (info.suffix()!="fluxpart" || info.isSymLink() || !info.isFile() ||
        !partialInput.open(QIODevice::ReadOnly) || (offset=partialInput.size())<=0 ||
        offset>=total || offset%chunk)
        return reset(tr("Choose an incomplete FluxDesk partial file for this offer."),true,QDir::toNativeSeparators(partial)+
                     (partialInput.isOpen()?QString(" holds %1 of %2").arg(Log::size(offset),Log::size(total)):QString()));
    state=ReadingPrefix;
    readPrefix();
}
// A user-selected partial is never modified or sent to the peer. The sender
// proves that its newly offered file starts with the same bytes. Both hashes
// continue from there through the final SHA-256 verification.
void Transfer::readPrefix() {
    const bool receiver=state==ReadingPrefix;
    const auto count=qMin<qint64>(offset-done,512*1024);
    const auto data=receiver ? partialInput.read(count) :
        source.isOpen() ? source.read(count) : buffer.mid(done,count);
    if (data.size()!=count || (receiver && staging->write(data)!=count))
        return reset(tr("Could not prepare the partial file."),true,data.size()!=count?fileError(receiver?partialInput:source):fileError(*staging));
    hash.addData(data);
    done+=count;
    if (done<offset) {
        QTimer::singleShot(0,this,[this,tag=id,number=offerNumber]{
            if (tag==id && number==offerNumber && (state==ReadingPrefix || state==CheckingPrefix)) readPrefix();
        });
    } else if (receiver) {
        partialInput.close();
        state=AwaitingProof;
        QByteArray bytes(8,0);
        qToBigEndian(offset,bytes.data());
        packet('R',bytes);
    } else {
        confirmed=done;
        state=Waiting;
        packet('S',hash.result());
    }
}
void Transfer::retainPartial() {
    if (staging && saveFolder.isEmpty() && (state==Receiving || state==Paused) && done>0 && done<total &&
        done%chunk==0 && staging->flush() && staging->size()==done) {
        staging->setAutoRemove(false);
        qCInfo(lcFiles).noquote()<<"Kept the partial file"<<QDir::toNativeSeparators(staging->fileName())
                                 <<QString("(%1 of %2) so \"%3\" can resume later.").arg(Log::size(done),Log::size(total),filename);
    }
}
void Transfer::interrupt() {
    if (!busy()) return;
    retainPartial();
    reset(tr("Connection ended."));
}
void Transfer::acceptBytes(int limit) {
    if (state!=Offered) return;
    if (total>limit || total==0 || bundle) return reset(tr("Outside the preview size limit."),true,"the limit is "+Log::size(limit));
    buffer.clear();hash.reset();done=0;state=Receiving;progress();acknowledge();
}
void Transfer::reset(QString message,bool notify,const QString &detail) {
    const bool outgoing=state==Waiting || state==Sending || state==Pacing || state==Finishing ||
                        state==Held || state==CheckingPrefix;
    // Every transfer that ends early, declined and cancelled ones included, with what the person saw.
    if (busy()) qCWarning(lcFiles).noquote()<<QString("%1 \"%2\" stopped at %3 of %4: %5").arg(outgoing?"Sending":"Receiving",filename,
                                                 Log::size(done),Log::size(total),message)+(detail.isEmpty()?QString():" ("+detail+")");
    if (notify && busy()) emit send('X'+id);
    clear(message);
    emit stopped(outgoing);
}
void Transfer::clear(const QString &message) {
    delayedAck.stop();fastSend=false;
    timeout.stop();lastPercent=-1;state=Idle;pumping=pausing=false;id.clear();source.close();output.reset();filename.clear();buffer.clear();
    partialInput.close();staging.reset();forwarding.reset();holding.reset();destination.clear();offset=done=confirmed=0;
    parts.reset();sink.reset();bundle=0;ending.clear();
    saveFolder.clear();folder=false;started.invalidate();
    emit update(message,0);
}
void Transfer::packet(char type,const QByteArray &body) {
    timeout.start(state==Waiting?120000:state==Paused?600000:30000);
    emit send(type+id+body);
}
void Transfer::cancel() {
    if (busy()) reset(tr("Transfer cancelled."),true);
}
void Transfer::pause(bool enabled) {
    if (!canPause()) return;
    pausing=enabled;
    if (state==Paused && !enabled) {
        state=Receiving;acknowledge();
        // The last word of the sender came during the pause.
        if (done==total && !ending.isEmpty()) return finish(std::exchange(ending,{}));
    }
    progress();
}
void Transfer::acknowledge() {
    delayedAck.stop();
    if (!windowed) return packet('A');
    confirmed=done;
    QByteArray bytes(8,0);
    qToBigEndian(done,bytes.data());
    packet('W',bytes);
}
bool Transfer::canSend() const {
    if (state!=Sending) return false;
    // A newer version takes the digest right behind the last block.
    if (done==total) return wide() || confirmed==done;
    return done-confirmed<(fastSend?flight.bytes():legacyWindow);
}
// Bound work per event-loop turn. Check credit after each block, including
// when a synchronous receiver pauses or cancels from a signal handler.
void Transfer::pump() {
    if (pumping || !canSend()) return;
    pumping=true;
    const bool freely=fastSend && wide();
    auto turn=[this,tag=id,freely]{
        if (tag!=id) return;
        for (int n=freely?8:fastSend?3:1;n && canSend();--n) next();
        if (tag!=id) return;
        pumping=false;
        pump();
    };
    // The window alone sets the pace. Version 1.0.0 ends the session if more
    // than 4,096 blocks come in a second, so there a clock does as well.
    if (freely) QMetaObject::invokeMethod(this,std::move(turn),Qt::QueuedConnection);
    else QTimer::singleShot(fastSend?1:2,Qt::PreciseTimer,this,std::move(turn));
}
void Transfer::progress() {
    // UI updates only change at percentage or state boundaries.
    const int percent=int(100*done/qMax<qint64>(1,total));
    if (percent==lastPercent && state==lastState && paused()==lastPaused) return;
    // The first progress of a transfer comes when its data begins to flow.
    if (lastPercent<0) {
        started.start();
        const bool in=state==Receiving;
        const auto where=output?output->fileName():!saveFolder.isEmpty()?saveFolder:destination;
        qCInfo(lcFiles).noquote()<<QString("%1 %2\"%3\" (%4)%5%6.").arg(in?"Receiving":"Sending",bundle?QString("%1 files or folders, first ").arg(bundle):folder?"folder ":"",filename,Log::size(total),
            !in?QString():where.isEmpty()?QString(" into memory"):" into "+QDir::toNativeSeparators(where),
            !offset?QString():", resuming at "+Log::size(offset)+(in?" from "+QDir::toNativeSeparators(partialInput.fileName()):QString()));
    }
    lastPercent=percent;lastState=state;lastPaused=paused();
    const auto prefix=(paused() || state==Held?tr("Paused"):state==Receiving?tr("Receiving"):tr("Sending"))+QString::fromUtf8(" · ");
    emit update(prefix+(bundle>1?tr("%1 and %2 more").arg(filename).arg(bundle-1):filename),percent);
}
void Transfer::next() {
    if (state!=Sending) return;
    if (done==total) {
        state=Finishing;source.close();packet('H',hash.result());return;
    }
    const auto part=qMin<qint64>(chunk,total-done);
    auto data=parts?parts->read(part):source.isOpen()?source.read(part):buffer.mid(done,chunk);
    if (data.size()!=part) return reset(tr("File read failed."),true,fileError(source));
    done+=data.size();progress();
    if (!bundle) hash.addData(data); // There each file has a digest of its own.
    if (state!=Sending) return;
    if (fastSend) {
        flight.sent(done,clock.nsecsElapsed()/1000);
        if (data.size()>=512) {
            // No dictionary across files. Incompressible blocks stay raw.
            QByteArray packed(data.size()-data.size()/8,Qt::Uninitialized);
            const int n=LZ4_compress_fast(data.constData(),packed.data(),int(data.size()),int(packed.size()),2);
            if (n>0) {packed.resize(n);return packet('C',packed);}
        }
    }
    packet('D',data);
}
void Transfer::receive(const QByteArray &b) {
    if (windowed && b=="Z1") {fastPeer=true;return;}
    if (windowed && b=="Z2") {folderPeer=true;return;}
    if (b.size()<9) return;
    const auto type=b[0];
    const auto tag=b.mid(1,8);
    if (type=='O') {
        if (state==Waiting && wide() && b.size()>=18) {
            // Both sides offered something at the same moment. The lower number
            // goes first, and the other side knows that as well.
            if (id<tag) return;
            qCInfo(lcFiles).noquote()<<QString("Sending \"%1\" waits, as the other computer sends something at the same moment.").arg(filename);
            clear({});
            emit yielded();
        }
        if (busy() || b.size()<18 || b.size()>257+12) {
            qCWarning(lcFiles)<<"Refused a file offer from the other computer:"<<(busy()?"another transfer is in progress.":"the offer is malformed.");
            emit send('X'+tag);return;
        }
        // "name", or "name/" for a folder in a ZIP file, or "name/3/" for three
        // files and folders in one go of which this is the first.
        auto wire=b.mid(17);
        bool archive=windowed && wire.endsWith('/');
        int several=0;
        if (archive) {
            wire.chop(1);
            if (const auto at=wire.lastIndexOf('/');at>0) {
                bool number=false;
                several=wire.mid(at+1).toInt(&number);
                wire=wire.first(at);archive=false;
                if (!number || several<1) wire.clear();
            }
        }
        auto name=QString::fromUtf8(wire);
        auto size=qFromBigEndian<qint64>(b.constData()+9);
        if (!validName(name) || name.toUtf8()!=wire || size<0 || size>(archive?maxFolderBytes:windowed?maxWideFile:maxFile)) {
            qCWarning(lcFiles).noquote()<<"Refused a file offer from the other computer:"<<(validName(name) && name.toUtf8()==wire?
                QString("%1 is over the limit.").arg(Log::size(size)):QString("its name is not portable."));
            emit send('X'+tag);return;
        }
        ++offerNumber;
        total=size;filename=name;folder=archive;bundle=several;state=Offered;id=tag;timeout.start(120000);
        emit update(QString("Offered · %1 (%2 bytes)").arg(name).arg(total),0);emit offered();return;
    }
    if (!busy() || tag!=id) return;
    if (type=='X') return reset(tr("Peer declined or cancelled the transfer."));
    if (windowed && type=='R' && b.size()==17 && state==Waiting && done==0) {
        offset=qFromBigEndian<qint64>(b.constData()+9);
        if (offset<=0 || offset>=total || offset%chunk)
            return reset(tr("Invalid resume offset."),true,QString("offset %1").arg(offset));
        state=CheckingPrefix;
        readPrefix();return;
    }
    if (type=='S' && b.size()==41 && state==AwaitingProof) {
        if (hash.result()!=b.mid(9))
            return reset(tr("Partial file does not match the offer."),true,QDir::toNativeSeparators(partialInput.fileName()));
        state=Receiving;progress();acknowledge();return;
    }
    if (type=='P' && b.size()==9 && state==Sending) {
        state=Held;timeout.start(600000);progress();return;
    }
    if (state==Finishing && wide() && ((type=='W' && b.size()==17) || (type=='P' && b.size()==9))) {
        // Everything is on its way already, and the last blocks are being saved.
        timeout.start(type=='P'?600000:30000);return;
    }
    if (windowed && type=='W' && b.size()==17 && (state==Waiting || state==Sending || state==Held)) {
        const auto ack=qFromBigEndian<qint64>(b.constData()+9);
        if (ack<confirmed || ack>done || (ack==confirmed && state!=Waiting) || (ack!=total && ack%chunk))
            return reset(tr("Invalid transfer acknowledgement."),true,QString("%1 acknowledged with %2 sent and %3 confirmed").arg(ack).arg(done).arg(confirmed));
        if (state==Waiting) {
            fastSend=fastLocal && fastPeer;
            // What the last file learned about the connection holds for this one.
            if (fastSend && !(wide() && std::exchange(flown,true))) {flight=FileWindow(wide() && spacious);clock.start();}
            else flight.restart();
        } else if (fastSend && state==Sending) {
            flight.acknowledged(ack,done,clock.nsecsElapsed()/1000);
        }
        // Shrinking credit can stop new sends while old blocks drain.
        // Each forward ACK is progress even if no new block fits yet.
        timeout.start(30000);
        confirmed=ack;state=Sending;pump();return;
    }
    if (!windowed && type=='A' && b.size()==9 && (state==Waiting || state==Sending || state==Held)) {
        state=Pacing;
        // Leave capacity for interaction on a fast local network.
        QTimer::singleShot(2,Qt::PreciseTimer,this,[this,tag]{
            if (state==Pacing && tag==id) {state=Sending;next();}
        });
        return;
    }
    if ((state==Receiving || (windowed && state==Paused)) && (type=='D' || (type=='C' && fastLocal)) &&
        b.size()>9 && b.size()<=chunk+9 && done+b.size()-9<=total) {
        auto data=QByteArrayView(b).sliced(9);
        QByteArray unpacked;
        if (type=='C') {
            const int expected=int(qMin<qint64>(chunk,total-done));
            unpacked.resize(expected);
            if (data.size()>=expected ||
                LZ4_decompress_safe(data.data(),unpacked.data(),int(data.size()),expected)!=expected)
                return reset(tr("Invalid compressed file block."),true);
            data=unpacked;
        }
        auto *file=staging ? static_cast<QFileDevice *>(staging.get()) : output.get();
        if (sink) {
            if (!sink->write(data)) return reset(sink->error,true,sink->detail);
        } else if (!file) buffer.append(data.data(),data.size());
        else if (file->write(data.data(),data.size())!=data.size()) return reset(tr("File write failed."),true,fileError(*file));
        if (!bundle) hash.addData(data);
        done+=data.size();progress();
        if (pausing) {
            if (state!=Paused) {state=Paused;packet('P');}
        } else if (!windowed || done==total || done-confirmed>=4*chunk) acknowledge();
        else {
            // On a narrow uplink, do not wait indefinitely for four blocks.
            if (fastLocal && !delayedAck.isActive()) delayedAck.start(8);
            timeout.start(30000);
        }
        return;
    }
    if (type=='H' && b.size()==41 && done==total && (state==Receiving || (windowed && state==Paused))) {
        if (state==Paused) {ending=b.mid(9);return;}
        return finish(b.mid(9));
    }
    if (state==Finishing && type=='F' && b.size()==9) {
        qCInfo(lcFiles).noquote()<<QString("Sent \"%1\" (%2) %3.").arg(filename,Log::size(total),pace(total-offset,started));
        clear(tr("Sent")+" · "+filename);
        emit complete(false);return;
    }
    reset(tr("Transfer integrity or protocol check failed."),true,type=='H' && done==total?QString("SHA-256 mismatch"):
          QString("unexpected packet 0x%1 of %2 bytes").arg(quint8(type),2,16,QChar('0')).arg(b.size()));
}
// The sender has nothing more. `digest` is what it read.
void Transfer::finish(const QByteArray &digest) {
    if (hash.result()!=digest) return reset(tr("Transfer integrity or protocol check failed."),true,"SHA-256 mismatch");
    const bool memory=!output && !staging && !sink;
    QString message=memory?tr("Received and verified."):tr("File saved and verified.");
    if (sink) {
        if (!sink->complete()) return reset(tr("Transfer integrity or protocol check failed."),true,"the files ended early");
        const auto &places=sink->places;
        message=places.size()==1?tr("Saved")+QString::fromUtf8(" · ")+QDir::toNativeSeparators(places.first()):
            tr("Saved")+QString::fromUtf8(" · ")+tr("%1 items in %2").arg(places.size()).arg(QDir::toNativeSeparators(saveFolder));
        if (places.isEmpty()) message.clear();
        if (sink->damaged) {
            const auto lost=sink->damaged==1?tr("1 file could not be read on the other computer."):
                tr("%1 files could not be read on the other computer.").arg(sink->damaged);
            message=message.isEmpty()?lost:message+". "+lost;
        }
    } else if (!saveFolder.isEmpty()) {
        const auto path=keepReceived();
        if (path.isEmpty()) return reset(tr("Could not save %1.").arg(filename),true,folder?QString("unpacking failed"):fileError(*staging));
        message=tr("Saved")+QString::fromUtf8(" · ")+QDir::toNativeSeparators(path);
    } else if (staging) {
        if (!staging->flush() || staging->size()!=total || QFileInfo::exists(destination) ||
            !staging->rename(destination)) return reset(tr("Could not save to the new destination."),true,
                                                         QFileInfo::exists(destination)?QDir::toNativeSeparators(destination)+" exists":fileError(*staging));
        staging->setAutoRemove(false);
    }
    if (output && !output->commit()) return reset(tr("Could not save file."),true,fileError(*output));
    qCInfo(lcFiles).noquote()<<QString("Received \"%1\" (%2) %3, SHA-256 verified.").arg(filename,Log::size(total),pace(total-offset,started));
    if (forwarding) emit verifiedCopy(offerNumber,std::move(forwarding));
    if (sink && sink->damaged) emit damaged(sink->damaged);
    auto bytes=std::move(buffer);
    emit send('F'+id);
    clear(message);
    if (memory) emit receivedBytes(std::move(bytes));
    emit complete(true);
}

Transfer *FileTransfer::start() {
    if (worker) return worker;
    auto *thread=new QThread;
    thread->setObjectName("File transfer");
    auto *w=worker=new Transfer;
    if (windowed) w->enableWindow();
    if (fast) w->advertiseFastFiles(); // Already advertised by this proxy.
    if (peerFast) w->receive("Z1");
    if (peerFolders) w->receive("Z2");
    w->meet(skills,spacious);
    connect(w,&Transfer::update,w,[w](QString message,int percent){
        emit w->snapshot(message,percent,w->busy(),w->pending(),w->canPause(),w->paused(),
                         w->ticket(),w->name(),w->size(),w->bundled());
    });
    connect(w,&Transfer::snapshot,this,[this](QString message,int percent,bool busy,bool pending,
                                               bool canPause,bool paused,quint64 ticket,QString name,qint64 size,int several){
        active=busy;waiting=pending;pauseEnabled=canPause;held=paused;
        number=ticket;label=name;length=size;items=several;
        emit update(message,percent);
    });
    connect(w,&Transfer::send,this,&FileTransfer::send);
    connect(w,&Transfer::consumed,this,&FileTransfer::consumed);
    connect(w,&Transfer::offered,this,&FileTransfer::offered);
    connect(w,&Transfer::complete,this,&FileTransfer::complete);
    connect(w,&Transfer::stopped,this,&FileTransfer::stopped);
    connect(w,&Transfer::yielded,this,&FileTransfer::yielded);
    connect(w,&Transfer::receivedBytes,this,&FileTransfer::receivedBytes);
    connect(w,&Transfer::verifiedCopy,this,&FileTransfer::verifiedCopy);
    connect(w,&Transfer::damaged,this,&FileTransfer::damaged);
    w->moveToThread(thread);
    connect(thread,&QThread::finished,w,&QObject::deleteLater);
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    thread->start();
    return w;
}
FileTransfer::~FileTransfer() {
    if (!worker) return;
    // Never join a slow filesystem operation on the window thread.
    worker->disconnect(this);
    QMetaObject::invokeMethod(worker,[w=worker]{w->interrupt();QThread::currentThread()->quit();});
}
void FileTransfer::advertiseFastFiles() {
    if (!windowed || fast) return;
    fast=true;
    if (worker) QMetaObject::invokeMethod(worker,&Transfer::advertiseFastFiles);
    else {emit send("Z1");emit send("Z2");}
}
bool FileTransfer::offer(QString path,ForwardCopy copy,ForwardCopy kept) {
    if (active) return false;
    active=true;
    auto *w=start();
    QMetaObject::invokeMethod(w,[w,path,copy=std::move(copy),kept=std::move(kept)]{if (w->busy()) emit w->yielded();else w->offer(path,copy,kept);});
    return true;
}
bool FileTransfer::offerBytes(QString name,QByteArray data) {
    if (active || !validName(name) || data.isEmpty() || data.size()>maxFile) return false;
    active=true;
    auto *w=start();
    QMetaObject::invokeMethod(w,[w,name,data=std::move(data)]() mutable {w->offerBytes(name,std::move(data));});
    return true;
}
bool FileTransfer::offerFolder(QString zipName,QByteArray zip) {
    if (active || !validName(zipName) || zip.isEmpty() || zip.size()>maxFile) return false;
    active=true;
    auto *w=start();
    QMetaObject::invokeMethod(w,[w,zipName,zip=std::move(zip)]() mutable {w->offerFolder(zipName,std::move(zip));});
    return true;
}
bool FileTransfer::offerBundle(BundlePlan plan) {
    if (active || !(skills&Bundles) || !plan.chosen) return false;
    active=true;
    auto *w=start();
    // If an offer came in meanwhile, these wait for it.
    QMetaObject::invokeMethod(w,[w,plan=std::move(plan)]() mutable {if (!w->offerBundle(std::move(plan))) emit w->yielded();});
    return true;
}
void FileTransfer::meet(int what,bool room) {
    skills=what;spacious=room;
    if (worker) QMetaObject::invokeMethod(worker,[w=worker,what,room]{w->meet(what,room);});
}
void FileTransfer::receive(QByteArray data) {
    if (!worker && data=="Z1") {peerFast=true;emit consumed();return;}
    if (!worker && data=="Z2") {peerFolders=true;emit consumed();return;}
    auto *w=start();
    QMetaObject::invokeMethod(w,[w,data=std::move(data)]{
        w->receive(data);
        emit w->consumed();
    });
}
// Recheck consent on the worker even if an offer was replaced while the
// dialog result was waiting in the queue.
void FileTransfer::acceptForForward() {
    if (waiting) QMetaObject::invokeMethod(worker,[w=worker,n=number]{if (w->ticket()==n) w->acceptForForward();});
}
void FileTransfer::accept(QString path) {
    if (waiting) QMetaObject::invokeMethod(worker,[w=worker,n=number,path]{if (w->ticket()==n) w->accept(path);});
}
void FileTransfer::acceptInto(QString folder,QString otherwise) {
    if (waiting) QMetaObject::invokeMethod(worker,[w=worker,n=number,folder,otherwise]{
        if (w->ticket()==n) w->acceptInto(folder,otherwise);
    });
}
void FileTransfer::acceptResumable(QString path,QString partial) {
    if (waiting) QMetaObject::invokeMethod(worker,[w=worker,n=number,path,partial]{
        if (w->ticket()==n) w->acceptResumable(path,partial);
    });
}
void FileTransfer::acceptBytes(int limit) {
    if (waiting) QMetaObject::invokeMethod(worker,[w=worker,n=number,limit]{if (w->ticket()==n) w->acceptBytes(limit);});
}
void FileTransfer::pause(bool enabled) {
    if (worker) QMetaObject::invokeMethod(worker,[w=worker,n=number,enabled]{if (w->ticket()==n) w->pause(enabled);});
}
void FileTransfer::cancel() {
    if (worker) QMetaObject::invokeMethod(worker,&Transfer::cancel);
}
void FileTransfer::decline(quint64 ticket) {
    if (worker) QMetaObject::invokeMethod(worker,[w=worker,ticket]{if (w->ticket()==ticket && (w->pending() || w->canPause())) w->cancel();});
}
void FileTransfer::interrupt() {
    if (worker) QMetaObject::invokeMethod(worker,&Transfer::interrupt);
}
}
