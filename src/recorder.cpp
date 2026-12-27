#include "recorder.h"
#include "language.h"
#include "log.h"
#include "crew.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <QPainterPath>
#include <QScopeGuard>
#include <QStorageInfo>
#include <algorithm>
#include <cmath>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace flux {
namespace {
constexpr int frameBytes=4;
QString shownPath(const QString &path) {return QDir::toNativeSeparators(path);}
qint64 freeSpace(const QString &folder) {
    const QStorageInfo disk(folder);
    return disk.isValid() && disk.isReady()?disk.bytesAvailable():-1;
}
// Until the disk has it, a power cut takes what the system still holds.
void settleOnDisk(const QString &path) {
#ifdef _WIN32
    const auto file=CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()),GENERIC_WRITE,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if (file==INVALID_HANDLE_VALUE) return;
    FlushFileBuffers(file);CloseHandle(file);
#else
    const int file=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CLOEXEC);
    if (file<0) return;
    ::fsync(file);::close(file);
#endif
}
// Whether it goes there pixel for pixel. Otherwise it has to be made smaller.
bool fits(const QImage &image,QSize room) {return image.width()<=room.width() && image.height()<=room.height() && image.depth()==32;}
// Both have the same format, or 32 bits a pixel.
void copy(const QImage &from,QRect area,QImage &to,QPoint corner={}) {
    area&=from.rect();
    const int wide=from.depth()/8;
    for (int y=area.top();y<=area.bottom();++y)
        memcpy(to.scanLine(y+corner.y())+(area.left()+corner.x())*wide,from.constScanLine(y)+area.left()*wide,size_t(area.width())*wide);
}
// The same sound with a few samples more or less. Nobody hears one in five hundred.
QByteArray stretched(const QByteArray &pcm,int more) {
    const int from=int(pcm.size()/frameBytes),to=from+more;
    if (from<2 || to<2 || !more) return pcm;
    QByteArray result(qsizetype(to)*frameBytes,Qt::Uninitialized);
    const auto *in=reinterpret_cast<const qint16 *>(pcm.constData());
    auto *out=reinterpret_cast<qint16 *>(result.data());
    for (int i=0;i<to;++i) {
        const double at=double(i)*(from-1)/(to-1);
        const int left=qMin(int(at),from-2);
        const double part=at-left;
        for (int c=0;c<2;++c) out[2*i+c]=qint16(std::lround(in[2*left+c]*(1-part)+in[2*left+2+c]*part));
    }
    return result;
}
}
void SoundLine::add(const QByteArray &pcm,qint64 us) {
    if (pcm.isEmpty() || pcm.size()%frameBytes || pcm.size()>1<<20) return;
    // Ten seconds that nobody took mean that the writer is stuck. Keep the newest.
    if (waiting.size()>4000) waiting.pop_front();
    waiting.push_back({pcm,us*rate/1000000});
}
void SoundLine::quiet(QByteArray &out,qint64 samples) {
    if (samples<=0) return;
    out.append(QByteArray(samples*frameBytes,0));
    written+=samples;silent=true;drift=0;
}
QByteArray SoundLine::settle(qint64 until,bool all) {
    if (until-written>most) {until=written+most;all=false;}
    QByteArray out;
    while (!waiting.empty()) {
        const auto &front=waiting.front();
        const auto count=front.pcm.size()/frameBytes;
        // A piece may have been held up, but none comes early. So its place is
        // the earliest that it or those right behind it allow.
        qint64 place=front.at-count,behind=0;
        for (size_t i=1;i<waiting.size() && waiting[i].at<=front.at+delay*rate/1000000;++i) {
            behind+=waiting[i].pcm.size()/frameBytes;
            place=qMin(place,waiting[i].at-behind-count);
        }
        if (!all && place>until) break;
        auto pcm=std::move(waiting.front().pcm);
        waiting.pop_front();
        const auto off=qMax<qint64>(place,0)-written;
        if (silent?off>0:off>rate/20) quiet(out,off);
        else if (silent?off<0:off<-rate/10) {
            // It would sound later than it should. That part of it is gone.
            const auto skip=qMin<qint64>(-off,count);
            pcm.remove(0,skip*frameBytes);
            drift=0;
        } else if (!silent) {
            drift+=(double(off)-drift)/32;
            if (std::abs(drift)>rate/150.) pcm=stretched(pcm,int(std::clamp(drift*double(count)/rate/4,-3.,3.)));
        }
        if (pcm.isEmpty()) continue;
        out.append(pcm);written+=pcm.size()/frameBytes;silent=false;
    }
    if (all) {
        if (written>until) {
            // What came before this call is in the file already, so only this part can go.
            const auto extra=qMin<qint64>((written-until)*frameBytes,out.size());
            out.chop(extra);written-=extra/frameBytes;
        } else quiet(out,until-written);
    } else if (until-written>rate/10) quiet(out,until-written);
    return out;
}

Recorder::Recorder(Plan p):plan(std::move(p)),kind(plan.kind) {
    setObjectName("Recorder");
    outcome.path=plan.path;outcome.kind=plan.kind;
}
Recorder::~Recorder() {end();wait();}
void Recorder::picture(const Picture &p) {
    std::lock_guard lock(mutex);
    if (stopping || !plan.pictures || p.empty()) return;
    next=p;fresh=true;
    wake.notify_one();
}
void Recorder::sound(const QByteArray &pcm) {
    std::lock_guard lock(mutex);
    if (stopping || !plan.sound) return;
    if (arrived.size()<4000) arrived.push_back({pcm,micros()});
    // It is written a few times a second. Nothing has to wake up for each piece.
}
void Recorder::pointer(const Pointer &p) {
    std::lock_guard lock(mutex);
    if (stopping || !plan.pictures || (p.at==point.at && p.image.cacheKey()==point.image.cacheKey())) return;
    point=p;moved=true;
    wake.notify_one();
}
void Recorder::end() {
    std::lock_guard lock(mutex);
    if (stopping) return;
    stopping=true;stoppedAt=micros();
    wake.notify_one();
}
void Recorder::conclude(const QString &why) {
    std::lock_guard lock(mutex);
    if (outcome.message.isEmpty()) outcome.message=why;
    if (!stopping) {stopping=true;stoppedAt=micros();}
}
bool Recorder::open(const Picture &first) {
    const auto wanted=plan.path;
    // Opening an encoder takes a moment. That belongs to the recording.
    const auto begun=micros();
    QSize display;
    if (plan.pictures) {
        display=first.surface?first.surface->image.size():
#ifndef FLUX_LITE
            first.yuv?QSize(first.yuv->width,first.yuv->height):
#endif
            first.image().size();
        if (display.isEmpty()) return false;
    }
    QStringList why;
    QList<MovieFile::Kind> kinds{kind};
    if (kind==MovieFile::Kind::MP4 || kind==MovieFile::Kind::WebM)
        for (const auto other:MovieFile::kinds()) if (!kinds.contains(other)) kinds.append(other);
    if (const auto folder=QFileInfo(wanted).absolutePath();!QFileInfo(folder).isDir()) QDir().mkpath(folder);
    for (const auto k:kinds) for (bool once=true;;once=false) {
        auto path=wanted;
        if (k!=plan.kind) path=QFileInfo(wanted).dir().filePath(QFileInfo(wanted).completeBaseName()+"."+MovieFile::suffix(k));
        path=Recordings::numbered(path);
        file=MovieFile::make(k);
        const auto size=plan.pictures?MovieFile::fitting(k,display):QSize();
        canvas=size.isEmpty()?QImage():QImage(size,QImage::Format_RGB32);
        if (!canvas.isNull()) canvas.fill(Qt::black);
        shown={};surface.reset();seen=0;
        line=SoundLine();lastUs=-1;fileAt=begun;
        // Shared memory goes on changing while the encoder opens.
        held=first;plain=false;
        if (first.surface) draw(first);
        // Only the first picture shows whether an encoder works.
        if (file && file->start({path,size,plan.sound,&failed}) && (!plan.pictures || (first.surface?compose(0):show(first,0)))) {
            if (plan.pictures) lastUs=0;
            kind=k;
            std::lock_guard lock(mutex);
            outcome.path=path;outcome.kind=k;
            if (!zero) zero=fileAt;
            return true;
        }
        why<<MovieFile::title(k)+": "+(file?file->problem:QString("not in this edition"));
        // It opened and failed at its very first picture. The encoder after it may do, see Plan::failed.
        const bool other=once && file && file->again;
        file.reset();
        QFile::remove(path);
        if (!other) break;
    }
    qCWarning(lcRecording).noquote()<<"Could not start the recording"<<shownPath(wanted)+":"<<why.join("; ");
    return false;
}
// The display as it is now, on the canvas.
void Recorder::draw(const Picture &p) {
    if (!p.surface) {
        surface.reset();copied={};
        const auto image=p.image();
        return place(image,image.rect());
    }
    QRect news;
    {
        // Decoding and painting wait for this lock. So it is held for a copy of
        // what changed and no longer, and not by a thread that all others push aside.
        setPriority(HighPriority);
        const auto back=qScopeGuard([this]{setPriority(LowPriority);});
        std::lock_guard lock(p.surface->guard);
        const auto &image=p.surface->image;
        if (surface.lock()!=p.surface) {surface=p.surface;seen=0;shown={};}
        news=p.surface->since(seen);
        if (fits(image,canvas.size())) {copied={};return place(image,news);}
        if (copied.size()!=image.size() || copied.format()!=image.format()) {copied=QImage(image.size(),image.format());news=image.rect();}
        copy(image,news,copied);
    }
    place(copied,news); // This makes it smaller, which takes many times as long.
}
void Recorder::place(const QImage &image,QRect news) {
    if (image.isNull()) return;
    if (image.size()!=shown) {
        // Another size than before. What is around it stays black.
        shown=image.size();news=image.rect();canvas.fill(Qt::black);
    }
    const auto room=canvas.size();
    // In the middle once the display is smaller than it was.
    if (fits(image,room)) return copy(image,news,canvas,{(room.width()-image.width())/2&~1,(room.height()-image.height())/2&~1});
    if (news.isEmpty()) return;
    const auto fit=image.size().scaled(room,Qt::KeepAspectRatio).expandedTo({1,1});
    QPainter paint(&canvas);
    paint.setRenderHint(QPainter::SmoothPixmapTransform);
    paint.drawImage(QRect(QPoint((room.width()-fit.width())/2,(room.height()-fit.height())/2),fit),image);
}
// The canvas with the pointer on it, into the file.
bool Recorder::compose(qint64 us) {
    QRect under;QImage before;
    if (!arrow.image.isNull() && arrow.at.x()>=0 && !shown.isEmpty()) {
        const auto room=canvas.size();
        const auto fit=shown.width()<=room.width() && shown.height()<=room.height()?shown:shown.scaled(room,Qt::KeepAspectRatio);
        const QPoint corner((room.width()-fit.width())/2&~1,(room.height()-fit.height())/2&~1);
        const auto at=corner+QPoint(arrow.at.x()*fit.width()/shown.width(),arrow.at.y()*fit.height()/shown.height())-arrow.hot;
        under=QRect(at,arrow.image.size())&canvas.rect();
        if (!under.isEmpty()) {
            before=canvas.copy(under);
            QPainter(&canvas).drawImage(at,arrow.image);
        }
    }
    const bool done=file->picture(canvas,us);
    if (!under.isEmpty()) QPainter(&canvas).drawImage(under.topLeft(),before);
    return done;
}
bool Recorder::show(const Picture &p,qint64 us) {
    plain=false;held=p;
#ifndef FLUX_LITE
    // Video goes from one codec to the other without a detour.
    if (p.yuv && p.codec!=Codec::Deep) {
        MovieFile::Mark mark;
        if (arrow.at.x()>=0) mark={arrow.image,arrow.at-arrow.hot};
        if (file->film(*p.yuv,us,mark)) {plain=true;shown={};return true;}
        if (!file->problem.isEmpty()) return false;
    }
#endif
    draw(p);
    return compose(us);
}
void Recorder::look() {
    const auto now=micros();
    if (now-syncedAt>5000000) {
        syncedAt=now;
        if (file && !file->empty) settleOnDisk(outcome.path);
    }
    if (now-lookedAt<2000000) return;
    lookedAt=now;
    const auto folder=QFileInfo(outcome.path).absolutePath();
    const auto left=plan.room?plan.room(folder):freeSpace(folder);
    if (left<0) return;
    if (left<plan.least) {
        qCWarning(lcRecording).noquote()<<"Ending the recording"<<shownPath(outcome.path)<<"with"<<Log::size(left)<<"left on the disk.";
        conclude(tr("The disk is nearly full, so the recording ended. What was recorded is saved."));
    } else if (left<plan.scarce && !std::exchange(warned,true)) {
        qCInfo(lcRecording).noquote()<<"The disk with"<<shownPath(outcome.path)<<"has"<<Log::size(left)<<"left.";
        emit notice(tr("The disk with your recordings fills up. %1 GB are free.").arg(double(left)/(1LL<<30),0,'f',1));
    }
}
bool Recorder::cope() {
    const bool again=file->again && ++files<4;
    qCWarning(lcRecording).noquote()<<"The recording"<<shownPath(outcome.path)<<"stopped with"<<file->maker+":"<<file->problem;
    // It may be because the computer slept, and that is no part of it.
    const auto length=micros()-fileAt;
    finish(plan.pictures?qMin(length,lastUs+plan.pause):length);
    if (again) {
        // The same picture opens the next file.
        std::lock_guard lock(mutex);
        if (!fresh) {next=held;fresh=plan.pictures;}
        return true;
    }
    conclude(stuck());
    return false;
}
QString Recorder::stuck() const {
    const auto folder=QFileInfo(plan.path).absolutePath();
    const auto left=plan.room?plan.room(folder):freeSpace(folder);
    return left>=0 && left<plan.least?tr("The disk is full, so the recording ended."):tr("The recording ended because it could not be written any further.");
}
void Recorder::finish(qint64 us) {
    if (!file) return;
    const bool worth=!file->empty,done=file->finish(us);
    const auto why=file->problem,maker=file->maker;
    const bool kept=done || (worth && !file->empty);
    file.reset();
    std::lock_guard lock(mutex);
    if (kept) {
        outcome.saved=true;outcome.paths.append(outcome.path);
        qCInfo(lcRecording).noquote()<<"Saved the recording"<<shownPath(outcome.path)+":"<<Log::duration(us/1000)+","
                                     <<Log::size(QFileInfo(outcome.path).size())<<"with"<<maker+"."<<(done?QString():"It was not completed: "+why);
    } else {
        QFile::remove(outcome.path);
        qCWarning(lcRecording).noquote()<<"No recording was saved as"<<shownPath(outcome.path)+":"<<why;
    }
}
bool Recorder::hear(qint64 us,bool all) {
    for (;;) {
        const auto pcm=all?line.end(us):line.take(us);
        if (!file->sound(pcm)) return false;
        if (pcm.size()/frameBytes<SoundLine::most/2) return true;
    }
}
void Recorder::run() {
    // The session comes first. Pictures can wait here, input and drawing cannot.
    setPriority(LowPriority);
    try {work();}
    catch (const std::exception &e) {
        // Such as no memory. That ends the recording, and nothing else.
        qCWarning(lcRecording).noquote()<<"The recording"<<shownPath(path())<<"failed:"<<e.what();
        conclude(tr("The recording ended because it could not be written any further."));
        try {finish(lastUs+1);} catch (const std::exception &) {file.reset();}
    }
    emit done();
}
void Recorder::work() {
    const auto crew=weave::Crew::shared(); // For HDR pictures, after the work for the session.
    weave::Crew::patient()=true;
    qint64 due=0,repeatAt=0,heardAt=0,before=0;
    int repeats=0;
    const auto failed=[]{return tr("The recording could not start. Check the folder for recordings in Settings.");};
    if (!plan.pictures) {
        if (open({})) {heardAt=fileAt;emit started(file->coding,{});}
        else conclude(failed());
    }
    while (plan.pictures || file) {
        Picture picture;
        std::deque<std::pair<QByteArray,qint64>> heard;
        bool news=false,pointed=false,last=false;
        {
            std::unique_lock lock(mutex);
            while (!stopping) {
                const auto now=micros();
                const bool something=fresh || (moved && file);
                auto until=now+500000;
                if (something) until=qMin(until,due);
                if (file && plan.sound) until=qMin(until,heardAt+100000);
                if (file && repeatAt) until=qMin(until,repeatAt);
                if (until<=now) break;
                wake.wait_for(lock,std::chrono::microseconds(until-now));
            }
            last=stopping;
            const bool ready=last || micros()>=due;
            if (fresh && ready) {picture=std::exchange(next,{});fresh=false;news=true;}
            if (moved && (news || (ready && file))) {arrow=point;moved=false;pointed=true;}
            if (file) heard.swap(arrived);
            else if (!news) arrived.clear(); // From before the first picture.
        }
        if (!file && !news) {if (last) break;continue;}
        const auto moment=micros();
        // The clock went on meanwhile. The recording goes on where it was.
        if (const auto gap=moment-before;file && before && gap>plan.pause) {
            qCInfo(lcRecording).noquote()<<"Nothing happened here for"<<Log::duration(gap/1000)+". The recording"<<shownPath(outcome.path)<<"goes on without that time.";
            fileAt+=gap;
            std::lock_guard lock(mutex);
            zero+=gap;
        }
        before=moment;
        bool good=true;
        if (!file) {
            // Not the first file: the words are those of an end, as something was saved.
            if (!open(picture)) {conclude(files?stuck():failed());break;}
            due=moment+file->patience();repeats=0;repeatAt=fileAt+150000;heardAt=fileAt;
            qCInfo(lcRecording).noquote()<<"Recording"<<shownPath(outcome.path)<<QString("at %1x%2 as %3 with %4%5.").arg(canvas.width()).arg(canvas.height())
                .arg(file->coding,file->maker,plan.sound?QString():QString(", without sound"));
            if (kind!=plan.kind && !files) emit notice(kind==MovieFile::Kind::WebM?tr("This computer has no encoder for H.264 video, so it records WebM instead of MP4."):
                tr("This computer has no encoder for VP9 or AV1 video, so it records MP4 instead of WebM."));
            emit started(file->coding,canvas.size());
        } else {
            for (const auto &[pcm,at]:heard) if (at>=fileAt) line.add(pcm,at-fileAt);
            if (news || (pointed && !held.empty())) {
                // Shared memory shows the present. A video picture has a time of its own.
                const auto us=qMax(lastUs+1,(news && !picture.surface && picture.at>fileAt?picture.at:moment)-fileAt);
                good=news?show(picture,us):plain?show(Picture(held),us):compose(us);
                if (good) lastUs=us;
                // A little faster than the pace, so that sixty of sixty a second fit.
                due=moment+qMax<qint64>(1000000/MovieFile::pace(kind)*9/10,file->patience());
                repeats=0;repeatAt=moment+150000;
            } else if (repeatAt && moment>=repeatAt) {
                // The picture is still there. Encoders sharpen it, and the file never falls far behind.
                const auto us=qMax(lastUs+1,moment-fileAt);
                good=file->picture({},us);
                if (good) lastUs=us;
                repeatAt=moment+(++repeats<3?300000:1000000);
            }
            if (good && plan.sound && moment-heardAt>=100000) {
                heardAt=moment;
                good=hear(moment-fileAt);
            }
        }
        if (good && file->full()) conclude(tr("The recording ended because its format can hold no more."));
        if (good) look();
        if (good && last) {
            const auto length=qMax(stoppedAt-fileAt,lastUs+1);
            good=!plan.sound || hear(length,true);
            if (good) {finish(length);break;}
        }
        if (!good) {
            due=repeatAt=0;
            if (!cope() || last) break;
        }
    }
}
QImage pointerPicture(int system,QPoint *hot) {
    if (system==Qt::BlankCursor) return {};
    QImage image(24,24,QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter paint(&image);
    paint.setRenderHint(QPainter::Antialiasing);
    if (system==Qt::IBeamCursor) {
        *hot={12,11};
        for (const bool edge:{true,false}) {
            paint.setPen(QPen(edge?Qt::white:Qt::black,edge?3.5:1.5,Qt::SolidLine,Qt::SquareCap));
            paint.drawLine(QPointF(12,4),QPointF(12,18));
            paint.drawLine(QPointF(9.5,3),QPointF(14.5,3));paint.drawLine(QPointF(9.5,19),QPointF(14.5,19));
        }
        return image;
    }
    *hot={2,1};
    QPainterPath arrow;
    arrow.addPolygon(QPolygonF({{2.5,1.5},{2.5,17.5},{6.3,14.1},{8.8,19.9},{11.6,18.7},{9.1,13},{14.2,12.7}}));
    arrow.closeSubpath();
    paint.setPen(QPen(Qt::black,1.2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));paint.setBrush(Qt::white);
    paint.drawPath(arrow);
    return image;
}
}
