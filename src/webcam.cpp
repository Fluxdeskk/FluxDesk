#include "webcam.h"
#include "log.h"
#include "model.h"
#include "screen.h"
#include "virtualmic.h"
#include <QPainter>
#include <QSettings>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <future>

namespace flux {
namespace {
constexpr int frameTime=1000000/VirtualCamera::rate;
// Bytes a second. Up to 8 Mbit/s, which is more than a webcam's picture gains from.
constexpr double slowest=25000,fastest=1000000;
// A reduced picture looks better than a large one below this rate. The gap keeps
// it from changing back and forth.
constexpr double smallBelow=85000,largeAbove=170000;
constexpr qsizetype mostWaiting=512*1024;
QImage canvas(QSize size) {
    QImage image(size,QImage::Format_RGB32);
    image.fill(Qt::black);
    return image;
}
// Until the first picture arrives, and after the last one.
QImage placeholder() {
    auto image=canvas({VirtualCamera::width,VirtualCamera::height});
    image.fill(QColor(24,24,24));
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    // A camera with a line through it. Text would need a language and a font.
    p.setPen(QPen(QColor(150,150,150),10,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    p.translate(image.width()/2.0,image.height()/2.0);
    p.drawRoundedRect(QRectF(-110,-65,150,130),18,18);
    p.drawPolygon(QPolygonF{{58,-18},{108,-52},{108,52},{58,18}});
    p.drawLine(QPointF(-130,95),QPointF(130,-95));
    return image;
}
}
bool lending::wanted() {return QSettings().value("lendCameraMicrophone",true).toBool();}
void lending::setWanted(bool on) {QSettings().setValue("lendCameraMicrophone",on);}
void lending::allow(Config &cfg,bool on) {
    if (!on || !cfg.control) return;
    cfg.viewerCam=true;
    // For programs here, not for the speakers.
    if (!cfg.viewerMic) {cfg.viewerMic=true;cfg.viewerMicOutput=VirtualMicrophone::id;}
}
QSize webcam::fit(QSize picture,QSize box) {
    if (picture.isEmpty()) return {};
    // A phone held upright keeps its shape and gets bars at its sides there.
    auto size=picture.scaled(box,Qt::KeepAspectRatio);
    if (size.width()>picture.width()) size=picture;
    return {qMax(64,size.width()&~1),qMax(64,size.height()&~1)};
}

WebcamSender::WebcamSender():worker([this]{run();}) {}
WebcamSender::~WebcamSender() {
    {std::lock_guard lock(guard);stopping=true;}
    wake.notify_all();
    worker.join();
}
void WebcamSender::offer(Frame frame) {
    {std::lock_guard lock(guard);waiting=std::move(frame);}
    wake.notify_one();
}
void WebcamSender::lost() {
    std::lock_guard lock(guard);
    restart=true;flights.clear();bytesOut=0;
    speed=qMax(slowest,speed*.7);
}
int WebcamSender::rate() const {
    std::lock_guard lock(guard);
    return int(speed);
}
// Enough on its way to keep the connection busy, and no more. What waits in a
// queue is a picture that arrives late.
bool WebcamSender::room() const {
    if (flights.empty()) return true;
    const double window=speed*(double(std::clamp<qint64>(best,20000,400000))+90000)/1e6;
    return flights.size()<24 && bytesOut<window;
}
void WebcamSender::acknowledge(quint16 of,quint32 number) {
    {
        std::lock_guard lock(guard);
        if (of!=stream || flights.empty() || number>flights.back().number) return;
        const auto now=micros();
        bool full=false;
        qint64 took=0;
        while (!flights.empty() && flights.front().number<=number) {
            took=now-flights.front().at;full=flights.front().full;
            arrivals.push_back({now,flights.front().bytes});
            bytesOut-=flights.front().bytes;
            flights.pop_front();
        }
        // The shortest way there and back so far. It may slowly become longer.
        best=best?qMin(best+best/2000+1,took):took;
        const auto queued=took-best;
        while (now-arrivals.front().at>700000) arrivals.pop_front();
        late=queued>70000?late+1:0;
        // One late answer is a busy processor. Several in a row are pictures
        // that wait somewhere.
        if (late>=3 && now-slowedAt>300000) {
            // What arrived lately is what the connection takes, and a little less
            // lets the queue drain. Pictures that were reduced say little about it,
            // so never more than half at once.
            double through=0;
            for (const auto &a:arrivals) through+=a.bytes;
            const auto span=now-arrivals.front().at;
            through=span>200000?(through-arrivals.front().bytes)*1e6/double(span):speed;
            before=speed;
            speed=std::clamp(std::max(std::min(speed,through)*.85,speed*.5),slowest,fastest);slowedAt=now;
        } else if (full && queued<30000 && now-slowedAt>700000 && now-quickenedAt>100000) {
            // Back to what worked before quickly, and on from there with care.
            speed=qMin(fastest,speed*(speed<before*.8?1.12:1.04));quickenedAt=now;
        }
    }
    wake.notify_one();
}
void WebcamSender::run() {
    std::unique_ptr<weave::HostScreen> screen;
    QSize size;
    quint32 number=0;
    for (;;) {
        Frame frame;
        double bytesPerSecond=0;
        bool again=false,little=false;
        {
            std::unique_lock lock(guard);
            // Without an answer for this long, the pictures are lost or the
            // connection is stuck. A new stream shows which.
            const auto ready=[this]{return stopping || (waiting && room());};
            if (!wake.wait_for(lock,std::chrono::seconds(4),ready)) {
                if (!flights.empty() && micros()-flights.front().at>8000000) {restart=true;flights.clear();bytesOut=0;}
                continue;
            }
            if (stopping) return;
            frame=std::exchange(waiting,{});
            const auto now=micros();
            if (speed<smallBelow) {if (!smallSince) smallSince=now;} else smallSince=0;
            if (speed>largeAbove) {if (!largeSince) largeSince=now;} else largeSince=0;
            if (!reduced && smallSince && now-smallSince>2000000) reduced=true;
            if (reduced && largeSince && now-largeSince>5000000) reduced=false;
            again=std::exchange(restart,false);little=reduced;bytesPerSecond=speed;
        }
        auto image=frame();
        if (image.isNull()) {
            if (again) {std::lock_guard lock(guard);restart=true;}
            continue;
        }
        const auto wanted=webcam::fit(image.size(),little?QSize(640,360):QSize(VirtualCamera::width,VirtualCamera::height));
        if (image.size()!=wanted) image=image.scaled(wanted,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
        if (image.format()!=QImage::Format_RGB32) image=image.convertToFormat(QImage::Format_RGB32);
        const auto now=micros();
        quint16 which=0;
        bool first=false;
        if (!screen || again || size!=wanted) {
            screen=std::make_unique<weave::HostScreen>(wanted.width(),wanted.height(),true);
            screen->pace(frameTime);
            size=wanted;number=0;first=true;
            std::lock_guard lock(guard);
            ++stream;flights.clear();bytesOut=0;
        }
        screen->update({image.constBits(),image.width(),image.height(),int(image.bytesPerLine())},{},false,now);
        weave::Allowance allowance;
        // The first pictures may take a little more, so that a face shows soon.
        const double share=bytesPerSecond*frameTime/1e6*(number<8?2:1);
        allowance.room=std::size_t(qBound(1100.0,share,double(webcam::most-webcam::head)));
        allowance.soon=allowance.room*3;
        // A camera never rests, so making it exact would only cost bytes. One
        // processor and the quick way are plenty for a picture of this size.
        allowance.polish=false;allowance.brisk=true;allowance.finest=12;
        const auto bytes=screen->next(allowance,now);
        screen->tidy();
        if (bytes.empty()) {
            if (first) {std::lock_guard lock(guard);restart=true;}
            continue;
        }
        QByteArray message(webcam::head,Qt::Uninitialized);
        {
            std::lock_guard lock(guard);
            // The stream ended while this picture was worked out.
            if (restart) continue;
            which=stream;
            flights.push_back({number,now,int(bytes.size()),double(bytes.size())>.6*double(allowance.room)});
            bytesOut+=int(bytes.size());
        }
        qToBigEndian(which,message.data());
        qToBigEndian(quint16(size.width()),message.data()+2);
        qToBigEndian(quint16(size.height()),message.data()+4);
        qToBigEndian(number++,message.data()+6);
        message[10]=char(first?webcam::First:0);
        message.append(reinterpret_cast<const char *>(bytes.data()),qsizetype(bytes.size()));
        emit packet(std::move(message));
    }
}

WebcamReceiver::WebcamReceiver():worker([this]{run();}) {}
WebcamReceiver::~WebcamReceiver() {
    {std::lock_guard lock(guard);stopping=true;}
    wake.notify_all();
    worker.join();
}
void WebcamReceiver::share(bool on) {
    {
        std::lock_guard lock(guard);
        shared=on;
        if (!on) {packets.clear();held=0;}
    }
    wake.notify_one();
}
bool WebcamReceiver::receive(QByteArray message) {
    if (message.size()<=webcam::head || message.size()>webcam::most) return false;
    const int w=qFromBigEndian<quint16>(message.constData()+2),h=qFromBigEndian<quint16>(message.constData()+4);
    if (w<64 || h<64 || w>VirtualCamera::width || h>VirtualCamera::height || (w|h)&1) return false;
    {
        std::lock_guard lock(guard);
        // It may cross the end of sharing.
        if (!shared) return true;
        // The viewer waits for answers long before this much is on its way.
        if (held+message.size()>mostWaiting) return false;
        held+=message.size();
        packets.push_back(std::move(message));
    }
    wake.notify_one();
    return true;
}
void WebcamReceiver::run() {
    using webcam::Status;
    using namespace std::chrono_literals;
    std::unique_ptr<VirtualCamera> camera;
    std::unique_ptr<weave::ViewerScreen> screen;
    // Setting up asks a person and takes as long as they do, so it runs beside
    // this thread. A session that ends doesn't wait for it.
    struct Setup {std::atomic_bool over{false},done{false};};
    std::shared_ptr<Setup> setup;
    Status told=Status::Off;
    QImage picture,shown;
    int stream=-1;
    qint64 askedAt=0,usedAt=0,shownAt=0,newsAt=0,openedAt=0;
    bool live=false;
    const auto tell=[&](Status now){if (std::exchange(told,now)!=now) emit status(now);};
    const auto put=[&](const QImage &what){camera->show(what);shownAt=micros();};
    for (;;) {
        std::deque<QByteArray> arrived;
        bool on=false;
        {
            std::unique_lock lock(guard);
            wake.wait_for(lock,camera?40ms:setup?200ms:1000ms,[&]{return stopping || !packets.empty() || shared!=(told!=Status::Off);});
            if (stopping) break;
            arrived.swap(packets);held=0;on=shared;
        }
        const auto now=micros();
        if (!on) {
            camera.reset();screen.reset();stream=-1;setup.reset();live=false;
            told=Status::Off;
            continue;
        }
        if (!camera) {
            if (setup && !setup->over) continue;
            if (told==Status::Declined || told==Status::Failed) continue;
            QString why;
            const auto state=VirtualCamera::setup(&why);
            if (state==VirtualCamera::Setup::Needed && !setup) {
                setup=std::make_shared<Setup>();
                tell(Status::Asking);
                (void)QtConcurrent::run([setup]{
                    QString why;
                    setup->done=VirtualCamera::setUp(&why);
                    if (!setup->done) qCWarning(lcVideo).noquote()<<"The camera for programs here was not set up:"<<why;
                    setup->over=true;
                });
                continue;
            }
            if (state!=VirtualCamera::Setup::Done) {
                if (!setup) qCWarning(lcVideo).noquote()<<"There can be no camera for programs here:"<<why;
                tell(setup?Status::Declined:Status::Failed);
                continue;
            }
            camera=VirtualCamera::open(&why);
            if (!camera) {
                qCWarning(lcVideo).noquote()<<"Could not make the camera for programs here:"<<why;
                tell(Status::Failed);
                continue;
            }
            qCInfo(lcVideo).noquote()<<"Programs here can now choose the camera"<<VirtualCamera::label()+".";
            openedAt=now;usedAt=0;live=false;
            shown=placeholder();put(shown);
            tell(Status::Ready);
        }
        if (camera->broken()) {
            qCWarning(lcVideo)<<"The camera for programs here went away.";
            camera.reset();
            // Once more, but not for ever.
            if (now-openedAt<10000000) tell(Status::Failed);
            continue;
        }
        if (now-askedAt>150000) {
            askedAt=now;
            if (camera->inUse()) {
                usedAt=now;
                if (told!=Status::InUse) qCInfo(lcVideo)<<"A program here uses the viewer's camera.";
                tell(Status::InUse);
            } else if (told==Status::InUse && now-usedAt>3000000) {
                // Programs close and open a camera while they set it up, so wait a little.
                qCInfo(lcVideo)<<"No program here uses the viewer's camera any more.";
                tell(Status::Ready);
                live=false;stream=-1;screen.reset();
                shown=placeholder();put(shown);
            }
        }
        bool news=false;
        for (const auto &message:arrived) {
            const auto *b=message.constData();
            const int of=qFromBigEndian<quint16>(b);
            const auto number=qFromBigEndian<quint32>(b+6);
            const QSize size(qFromBigEndian<quint16>(b+2),qFromBigEndian<quint16>(b+4));
            if (b[10]&webcam::First) {
                stream=of;picture=canvas(size);
                screen=std::make_unique<weave::ViewerScreen>(size.width(),size.height());
            }
            if (!screen || of!=stream || size!=picture.size()) continue;
            try {
                screen->decode({reinterpret_cast<const weave::Byte *>(b)+webcam::head,std::size_t(message.size()-webcam::head)},&picture,
                    [](void *to,weave::Box area,const weave::Pixel *pixels,int stride){
                        auto &image=*static_cast<QImage *>(to);
                        const int w=qMin(area.width,image.width()-area.x),h=qMin(area.height,image.height()-area.y);
                        for (int y=0;y<h && w>0;++y)
                            std::copy_n(pixels+std::ptrdiff_t(y)*stride,w,reinterpret_cast<QRgb *>(image.scanLine(area.y+y))+area.x);
                    });
            } catch (const std::exception &e) {
                // No answer from here on makes the viewer start a new stream.
                qCWarning(lcVideo).noquote()<<"A picture of the viewer's camera is damaged:"<<e.what();
                screen.reset();stream=-1;
                continue;
            }
            news=true;
            emit acknowledge(quint16(of),number);
        }
        if (news) {
            live=true;newsAt=now;
            const QSize full(VirtualCamera::width,VirtualCamera::height);
            if (picture.size()==full) shown=picture;
            else {
                if (!shown.isDetached() || shown.size()!=full) shown=canvas(full);
                const QRect place(QPoint(),picture.size().scaled(full,Qt::KeepAspectRatio));
                if (place.size()!=full) shown.fill(Qt::black);
                QPainter p(&shown);
                p.setRenderHint(QPainter::SmoothPixmapTransform);
                p.drawImage(place.translated(QRect(QPoint(),full).center()-place.center()),picture);
            }
            put(shown);
        } else if (now-shownAt>(live && now-newsAt>200000?frameTime:200000)) {
            // Programs wait for pictures. The last one again is better than none,
            // but not for long: it would look as if somebody were still there.
            if (live && now-newsAt>4000000) {live=false;shown=placeholder();}
            put(shown);
        }
    }
}
}
