#include "stream.h"
#include "rhythm.h"
#include "workload.h"
#include "language.h"
#include "scale.h"
#include "crew.h"
#include "screen.h"
#include "log.h"
#include <future>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QPainter>
#include <cmath>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__) && !defined(Q_OS_IOS)
#include <ApplicationServices/ApplicationServices.h>
#endif
extern "C" void fx_prompt(int on);
namespace flux {
namespace {
// Waits are precise while one of these exists, also in a minimized window.
struct Prompt {
    Prompt() {fx_prompt(1);}
    ~Prompt() {fx_prompt(0);}
};
// White letters on nothing. Qt draws text only in a program with windows. The
// ones that answer before anyone signs in have none, so there the system does.
QImage lettering(QString text,int pixels,int room) {
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        QFont font;
        font.setPixelSize(pixels);font.setBold(true);
        const QFontMetrics metrics(font);
        text=metrics.elidedText(text,Qt::ElideRight,room);
        QImage image(qMax(1,metrics.horizontalAdvance(text)),metrics.height(),QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter paint(&image);
        if (!paint.isActive()) return {};
        paint.setFont(font);paint.setPen(Qt::white);paint.drawText(image.rect(),Qt::AlignCenter,text);
        return image;
    }
#ifdef _WIN32
    const auto words=text.toStdWString();
    auto dc=CreateCompatibleDC(nullptr);
    auto font=CreateFontW(-pixels,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    QImage image;
    if (dc && font) {
        const auto before=SelectObject(dc,font);
        RECT box{};
        DrawTextW(dc,words.c_str(),-1,&box,DT_CALCRECT|DT_SINGLELINE|DT_NOPREFIX);
        const int width=std::clamp(int(box.right),1,room),height=std::max(1,int(box.bottom));
        BITMAPINFO about{};
        about.bmiHeader={sizeof(BITMAPINFOHEADER),width,-height,1,32,BI_RGB,0,0,0,0,0};
        void *bits=nullptr;
        if (auto bitmap=CreateDIBSection(dc,&about,DIB_RGB_COLORS,&bits,nullptr,0)) {
            const auto old=SelectObject(dc,bitmap);
            SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));
            box={0,0,width,height};
            DrawTextW(dc,words.c_str(),-1,&box,DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS|DT_VCENTER);
            GdiFlush();
            image=QImage(width,height,QImage::Format_ARGB32_Premultiplied);
            // GDI knows no transparency. How bright a pixel became is how much of a letter it has.
            for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
                const auto ink=static_cast<const quint32 *>(bits)[y*width+x]&0xff;
                reinterpret_cast<quint32 *>(image.scanLine(y))[x]=ink*0x01010101u;
            }
            SelectObject(dc,old);DeleteObject(bitmap);
        }
        SelectObject(dc,before);
    }
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    return image;
#elif defined(__APPLE__) && !defined(Q_OS_IOS)
    const auto font=CTFontCreateUIFontForLanguage(kCTFontUIFontEmphasizedSystem,pixels,nullptr);
    const void *keys[]{kCTFontAttributeName,kCTForegroundColorFromContextAttributeName},*values[]{font,kCFBooleanTrue};
    const auto style=CFDictionaryCreate(nullptr,keys,values,font?2:0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const auto line=[&](const QString &words) {
        const auto string=words.toCFString();
        const auto rich=CFAttributedStringCreate(nullptr,string,style);
        const auto result=CTLineCreateWithAttributedString(rich);
        CFRelease(rich);CFRelease(string);
        return result;
    };
    auto all=line(text);
    CGFloat up=0,down=0;
    double width=CTLineGetTypographicBounds(all,&up,&down,nullptr);
    if (width>room) {
        const auto dots=line(QString(QChar(0x2026)));
        if (const auto less=CTLineCreateTruncatedLine(all,room,kCTLineTruncationEnd,dots)) {
            CFRelease(all);all=less;
            width=CTLineGetTypographicBounds(all,&up,&down,nullptr);
        }
        CFRelease(dots);
    }
    QImage image(std::clamp(int(std::ceil(width)),1,room),qMax(1,int(std::ceil(up+down))),QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    const auto colors=CGColorSpaceCreateDeviceRGB();
    const auto context=CGBitmapContextCreate(image.bits(),size_t(image.width()),size_t(image.height()),8,size_t(image.bytesPerLine()),colors,
                                             uint32_t(kCGImageAlphaPremultipliedFirst)|uint32_t(kCGBitmapByteOrder32Host));
    if (context) {
        CGContextSetRGBFillColor(context,1,1,1,1);
        CGContextSetTextPosition(context,0,down);
        CTLineDraw(all,context);
        CGContextRelease(context);
    } else image={};
    CGColorSpaceRelease(colors);CFRelease(all);CFRelease(style);
    if (font) CFRelease(font);
    return image;
#else
    return {};
#endif
}
// Never expose the original texture. Repaint the mark only on pixels that
// have just been replaced, so translucent ink cannot accumulate over time.
class MarkedCapture final : public Capture {
    std::unique_ptr<Capture> input;
    QString mark;
    QImage image,letters;
    bool incremental=false;
public:
    MarkedCapture(std::unique_ptr<Capture> source,QString text)
        : input(std::move(source)),mark(std::move(text)) {}
    bool acquire(int timeout) override { return input->acquire(timeout); }
    void showPointer(bool on) override { input->showPointer(on); }
    void release() override { input->release(); }
    bool nativeDamage() const override { return input->nativeDamage(); }
    std::span<const weave::Box> damage() const override {
        return incremental ? input->damage() : std::span<const weave::Box>{};
    }
    QImage pixels() override {
        return replace(input->pixels());
    }
    QImage sparsePixels() override {
        if (!nativeDamage() || image.isNull()) return pixels();
        auto frame=input->sparsePixels();
        if (!nativeDamage() || input->damage().empty()) return replace(frame);
        if (image.size()!=frame.size() || frame.depth()!=32 || image.format()!=frame.format()) {
            qCWarning(lcCapture).noquote()<<QString("The watermarked capture changed from %1x%2 in format %3 to %4x%5 in format %6.")
                .arg(image.width()).arg(image.height()).arg(int(image.format())).arg(frame.width()).arg(frame.height()).arg(int(frame.format()));
            throw std::runtime_error("The marked display format changed.");
        }
        QRegion dirty;
        auto *dst=image.bits();
        for (auto r:input->damage()) {
            if (r.width<=0 || r.height<=0) continue;
            if (r.x<0 || r.y<0 || r.width>frame.width()-r.x || r.height>frame.height()-r.y)
                throw std::runtime_error("Invalid watermark update.");
            for (int y=r.y;y<r.y+r.height;++y)
                memcpy(dst+y*image.bytesPerLine()+r.x*4,frame.constScanLine(y)+r.x*4,r.width*4);
            dirty|=QRect(r.x,r.y,r.width,r.height);
        }
        incremental=true;
        if (!dirty.isEmpty()) draw(dirty);
        return image;
    }
private:
    QImage replace(const QImage &frame) {
        incremental=false;
        if (image.width()!=frame.width()) letters={};
        image=frame.copy();
        if (image.isNull()) throw std::runtime_error("Could not watermark the desktop.");
        draw(image.rect());
        return image;
    }
    void draw(const QRegion &dirty) {
        if (letters.isNull()) {
            letters=lettering(mark,qBound(11,image.width()/80,28),qMax(1,image.width()-16));
            // A little transparent already here. With an opacity, a part of it would be rounded in another way than the whole.
            if (letters.isNull()) throw std::runtime_error("Cannot draw the required watermark.");
            QPainter fade(&letters);
            fade.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            fade.fillRect(letters.rect(),QColor(0,0,0,205));
        }
        QPainter paint(&image);
        if (!paint.isActive()) throw std::runtime_error("Cannot draw the required watermark.");
        paint.setClipRegion(dirty);
        const int width=letters.width()+12,height=letters.height()+8;
        for (int y=image.height()-height-4;y>=0;y-=height*10) {
            const QRect area(image.width()-width-4,y,width,height);
            if (!dirty.intersects(area)) continue;
            paint.fillRect(area,QColor(10,23,39,135));
            paint.drawImage(area.topLeft()+QPoint(6,4),letters);
        }
        paint.end();
    }
};
}
struct Pacer {
#ifdef _WIN32
    HANDLE timer = CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    ~Pacer() { if (timer) CloseHandle(timer); }
#endif
    void wait(Clock::time_point next,std::unique_lock<std::mutex> &lock,std::condition_variable &wake,
              const bool &stop,const int &rate) {
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(next-Clock::now()).count();
        if (ns<=0 || stop) return;
#ifdef _WIN32
        // A per-thread deadline avoids changing system-wide timer resolution.
        if (timer && ns<=34000000) {
            LARGE_INTEGER due{}; due.QuadPart=-qMax<qint64>(1,ns/100);
            if (SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) {
                lock.unlock(); WaitForSingleObject(timer,50); lock.lock(); return;
            }
        }
#endif
        waitPrecisely(wake,lock,next,[&]{return stop || !rate;});
    }
};
std::unique_ptr<Capture> markedCapture(std::unique_ptr<Capture> source,QString text) {
    return std::make_unique<MarkedCapture>(std::move(source),std::move(text));
}
Sender::Sender(Config c,int i,Sound s,CaptureFactory f,std::shared_ptr<Pipe> p) : cfg(std::move(c)),index(i),audio(std::move(s)),source(f),
    frameRate(cfg.fps),delay(cfg.fps,cfg.mbps),pipe(std::move(p)),localRate(cfg.mbps*125000LL) {}
Sender::~Sender() { stop(); wait(); }
void Sender::setFrameRate(int fps) {
    std::lock_guard lock(mutex);
    if (frameRate==fps || fps<0 || fps>cfg.fps) return;
    frameRate=fps;
    rateChangedAt=micros();
    delay.setFrameRate(fps);
    wake.notify_one();
}
void Sender::path(int rttUs,bool changed) {
    std::lock_guard lock(mutex);
    internet=true;
    if (changed) rateChangedAt=micros();
    delay.path(rttUs,changed);
    wake.notify_one();
}
Report Sender::ack(quint32 seq,int viewerUs) {
    std::lock_guard lock(mutex);
    auto now=micros();
    if (seq>confirmed && seq<=sent) {
        while(confirmed!=seq) {
            auto frame=inFlight.front();
            bytesInFlight-=frame.bytes;inFlight.pop_front();++confirmed;
            if (confirmed==seq && frameRate && frame.acquired>=rateChangedAt) delay.delivered(frame,now,viewerUs);
            // On a local network, large updates show how fast it is.
            if (confirmed==seq && frame.bytes>=32768)
                localRate+=(std::clamp<std::int64_t>(frame.bytes*1000000/std::max<std::int64_t>(500,now-frame.encoded),125000,125000000)-localRate)/4;
        }
    }
    wake.notify_one();
    if (!delay.reportDue(now)) return {};
    auto report=delay.report();
    if (upgraded) report.mbps=int(std::clamp<std::int64_t>((measure().rate+62500)/125000,1,500));
    return report;
}
bool Sender::release(const Config &agreed) {
    std::lock_guard lock(mutex);
    if (broken) return false;
    cfg.compactStart=agreed.compactStart;cfg.compactUpdates=agreed.compactUpdates;
    held=false;
    wake.notify_one();
    return true;
}
bool Sender::failed() {
    std::lock_guard lock(mutex);
    return broken;
}
void Sender::fail(const QString &why) {
    {std::lock_guard lock(mutex);broken=true;}
    emit failure(translated(why));
}
void Sender::upgrade() {
    std::lock_guard lock(mutex);
    upgraded=true;
    wake.notify_one();
}
void Sender::deepen(bool on,bool full,bool newer,Encoder::Shows shows) {
    std::lock_guard lock(mutex);
    deep=on;hevc444=full;finer=newer;shown=shows;deepKnown=true;
    wake.notify_one();
}
// Called with the lock held.
Flow Sender::measure() const {
    const qint64 ceiling=cfg.mbps*125000LL;
    if (!internet || !pipe) return {localRate,bytesInFlight};
    auto flow=pipe->flow();
    flow.waiting+=pipe->passing;
    // Four megabits until the first acknowledgements say otherwise.
    flow.rate=qMin(flow.rate?flow.rate:500000,ceiling);
    return flow;
}
void Sender::stop() {
    std::lock_guard lock(mutex);
    stopping = true;
    wake.notify_one();
}
void Sender::run() {
    // Threads that Qt starts have a window, and a thread with a window cannot
    // follow Windows to the desktop of the sign-in screen.
    if (cfg.unattended) {
        try {std::thread(&Sender::work,this).join();return;}
        catch (const std::system_error &) {} // No more threads. Better this than nothing.
    }
    work();
}
void Sender::work() {
    const Prompt prompt;
    try {
        auto d=cfg.screens.at(index);
        d.control=cfg.control;
        const QSize size=cfg.streamSize(index);
#ifdef __APPLE__
        // ScreenCaptureKit can produce the requested dimensions directly.
        if (source==&capture) d.pixels=size;
#endif
        if (cfg.otherVideo) {
            // It has no H.264, so its answer decides between Motion as something
            // else and Weave. Every version since 1.0 answers right away.
            std::unique_lock lock(mutex);
            wake.wait_for(lock,std::chrono::seconds(1),[&]{return stopping || deepKnown;});
            if (shown.vp9 || shown.av1) cfg.mode=Mode::Motion;
        }
        const bool exact=cfg.mode==Mode::Weave || cfg.mode==Mode::Exact;
        // The memory of the screen takes a few milliseconds to set up. That can
        // happen while the capture starts.
        std::future<std::unique_ptr<weave::HostScreen>> ready;
        if (exact) ready=std::async(std::launch::async,[size]{return std::make_unique<weave::HostScreen>(size.width(),size.height());});
        auto src = source(d,cfg.fps,std::move(audio));
        if (size!=d.pixels) src=std::make_unique<ScaledCapture>(std::move(src),d.pixels,size,
            cfg.mode==Mode::Weave || cfg.mode==Mode::Exact);
        if (!cfg.options.watermark.isEmpty())
            src=markedCapture(std::move(src),cfg.options.watermark);
        Pacer pacer;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock,[&]{return stopping || !held;});
            if (stopping) return;
        }
        if (exact) {
            // A viewer that understands Weave 2 says so right after it
            // accepts. Its first picture is worth this short wait.
            std::unique_lock lock(mutex);
            // What else it understands follows at once.
            wake.wait_for(lock,std::chrono::milliseconds(60),[&]{return stopping || (upgraded && deepKnown);});
        } else if (src->white()>0 || (cfg.mode==Mode::Studio && Encoder::supportsHevc444()) ||
                   (cfg.mode==Mode::Motion && (Encoder::supportsAv1() || Encoder::supportsVp9()))) {
            // The same for HDR, for Studio, which may need H.265 4:4:4, and for
            // Motion, which may be AV1 or VP9.
            // Changing over later costs a second full picture.
            std::unique_lock lock(mutex);
            wake.wait_for(lock,std::chrono::milliseconds(150),[&]{return stopping || deepKnown;});
        }
        Encoder encoder(size,cfg);
        Rhythm rhythm;
        auto next = rhythm.due;
        for (;;) {
            int target=cfg.mbps*1000,hz=0;
            bool wide=false,full=false;
            Encoder::Shows shows;
            {
                std::unique_lock lock(mutex);
                if (exact && upgraded) {
                    const bool newer=finer;
                    lock.unlock();
                    const auto screen=ready.get();
                    if (newer) screen->refine();
                    return live(*src,*screen,size,pacer);
                }
                wake.wait(lock,[&]{
                    if (stopping) return true;
                    if (!frameRate) return false;
                    auto window=internet ? delay.window() : 2;
                    auto maxBytes=internet ? delay.byteLimit() : 4*1024*1024;
                    return sent-confirmed<quint32(window) && bytesInFlight<maxBytes;
                });
                pacer.wait(next,lock,wake,stopping,frameRate);
                if (stopping) return;
                if (!frameRate) continue;
                hz=frameRate;wide=deep;full=hevc444;shows=shown;
                if (internet) target=delay.kbps();
            }
            encoder.setTargetKbps(target);
            encoder.allowDeep(wide);
            encoder.allowHevc444(full);
            encoder.allowVideo(shows);
            src->showPointer(pointerDrawn);
            // A coarse picture gets sharp while nothing moves.
            const auto asked=Clock::now();
            const bool coarse=encoder.coarse(),moved=src->acquire(coarse?25:45);
            if (!moved && !coarse) continue;
            const auto acquired=micros();
            const auto start=Clock::now();
            const std::chrono::nanoseconds step(1000000000/hz);
            if (moved) rhythm.took(asked,start,step);
            else rhythm.due=start+step;
            next=rhythm.due;
            auto packetData = moved ? encoder.encode(*src) : encoder.refine();
            if (moved) src->release();
            // The processor needs time for other things too.
            if (const auto rest=encoder.spacingUs()) next=std::max(next,start+std::chrono::microseconds(rest));
            if (packetData.data.isEmpty()) continue;
            {
                std::lock_guard lock(mutex);
                if (stopping) return;
                if (internet && sent>0) {
                    // Overlap encoding with the previous frame's transmission.
                    // Wait before acquiring the next frame, never queue raw images.
                    next=std::max(next,start+std::chrono::microseconds(delay.spacing(packetData.data.size())));
                } else if (packetData.codec==Codec::Weave && sent>0) {
                    auto budget=std::chrono::microseconds(qMin<qint64>(250000,packetData.data.size()*8/cfg.mbps));
                    next=std::max(next,start+budget);
                }
                packetData.sequence = ++sent;
                inFlight.push_back({acquired,micros(),packetData.data.size()});
                bytesInFlight+=inFlight.back().bytes;
            }
            emit packet(std::move(packetData),encoder.name());
        }
    } catch (const std::exception &e) { fail(QString::fromUtf8(e.what())); }
    catch (...) { fail("The picture ended with an error of the system."); } // Such as an exception of macOS.
}
// Weave 2. Wait until the connection wants more, then look at the display,
// then encode what matters most at that moment. Nothing that leaves is older
// than one turn of this loop, however slow the connection is.
void Sender::live(Capture &src,weave::HostScreen &screen,QSize size,Pacer &pacer) {
    Rhythm rhythm;
    const auto &due=rhythm.due;
    auto myTurn=due;    // Only counts beside someone's work.
    qint64 acquired=0,polishAfter=0,filmAfter=0;
    quint32 inputs=0;
    bool opened=false,resting=false,aside=false;
    const QString label=cfg.mode==Mode::Exact?"Lossless Weave 2":"Weave 2";
    qint64 sentAt=0;
    // What this display takes from the processors, and what is left for it.
    struct Place {
        Workload::Turn turn;
        Place() {Workload::shared().join(&turn);}
        ~Place() {Workload::shared().leave(&turn);weave::Crew::patient()=false;}
    } place;
    double cost=0,strain=0,tileTime=0;
    qint64 changedAt=0,askedAt=0;
    bool imposed=false;
    bool brisk=false,scarce=false,filmed=false,behindOthers=false;
    for (;;) {
        Flow flow;
        int hz=0;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock,[&]{return stopping || frameRate;});
            if (stopping) return;
            hz=frameRate;
            flow=measure();
            // Keep a few milliseconds of data ready, so that the connection
            // never idles while something is left to send, and no more.
            // While someone works on another display, that one goes first.
            aside=pipe && pipe->elsewhere(index);
            weave::Crew::patient()=aside;
            // Below a megabit per second even one full packet is too much of it.
            const qint64 full=qMin<qint64>(1500,flow.rate*12/1000),cushion=full+(aside ? flow.rate/1000 : flow.rate*6/1000);
            // Only pictures wait for pictures. With none of them on the way,
            // what waits is a file or a copied image, which goes after them.
            // Waiting for that would freeze the display for as long as it takes.
            const bool ours=!inFlight.empty() || (aside && micros()-sentAt<250000);
            qint64 wait=ours && flow.waiting>cushion ? (flow.waiting-cushion)*1000000/flow.rate+200 : 0;
            // A viewer that cannot keep up must not collect a backlog either.
            if (inFlight.size()>6 && micros()-inFlight.front().encoded>1500000) wait=qMax<qint64>(wait,10000);
            if (wait) {
                pacer.wait(Clock::now()+std::chrono::microseconds(qMin<qint64>(wait,20000)),lock,wake,stopping,frameRate);
                continue;
            }
        }
        const bool behind=screen.behind() && opened;
        bool fresh=false;
        // Look again every few milliseconds: the display may be the one in use by
        // then, which waits for nobody.
        const auto now=Clock::now(),ready=aside?qMax(due,myTurn):due;
        if (now<ready && (!behind || resting)) {
            std::unique_lock lock(mutex);
            pacer.wait(qMin(ready,now+std::chrono::milliseconds(20)),lock,wake,stopping,frameRate);
            // Nor does it sharpen what the next picture of a film replaces.
            if (!behind || (aside && Clock::now()<myTurn)) continue;
        }
        if (Clock::now()>=ready) {
            // Video and sharpening take turns with the connection. Be back as
            // soon as it is theirs again, or when something settles.
            const auto turn=(qMax(polishAfter,filmAfter)-micros())/1000+1;
            // The display that is worked on also comes first here.
            if (std::exchange(behindOthers,aside)!=aside) setPriority(aside?QThread::NormalPriority:QThread::HighestPriority);
            src.showPointer(pointerDrawn);
            // From the first look after the last picture. Later ones only follow
            // because this one waits in short steps.
            if (!askedAt) askedAt=micros();
            const auto asked=Clock::now();
            if (src.acquire(!behind ? 45 : resting ? int(turn>0 ? qMin<qint64>(turn,12) : 12) : 0)) {
                rhythm.took(asked,Clock::now(),std::chrono::nanoseconds(1000000000/hz));
                acquired=micros();
                // Letters beside a film take nothing worth counting.
                if (cost>0 && (aside || filmed)) {
                    // How often does something change there? If it had to be waited
                    // for, the time between two pictures tells. If not, there may
                    // be as many as are asked for. After a pause of ours it is what
                    // it was before, or a little more each time.
                    const auto waited=acquired-askedAt;
                    const double seen=1e6/double(qMax<qint64>(1,acquired-changedAt));
                    const double wanted=waited>=(imposed?8000:2000)?qMin<double>(hz,seen):
                                        imposed && place.turn.wanted>0?qMin<double>(hz,qMax(place.turn.wanted,seen*1.3)):hz;
                    const auto pause=Workload::shared().done(&place.turn,cost,wanted,!aside,acquired);
                    // Beside someone's work everything takes turns. Where they
                    // work only films do, as letters must not wait for them.
                    // The time counts from the picture that took so long.
                    if (aside) myTurn=Clock::now()+std::chrono::microseconds(pause);
                    else filmAfter=qMax(filmAfter,changedAt+pause);
                    scarce=imposed=pause>0;
                    screen.pace(aside?pause:0);
                } else if (cost>0) scarce=imposed=false;
                cost=0;changedAt=acquired;askedAt=0;filmed=false;
                weave::Crew::helped()=0;
                // The last of these keys may not show yet. The viewer allows
                // for that. Counting too few would hide that one arrived.
                inputs=pipe?pipe->inputs.load():0;
                const auto image=opened ? src.sparsePixels() : src.pixels();
                if (image.size()!=size || image.depth()!=32) {
                    qCWarning(lcCapture).noquote()<<QString("The capture of %1 gave a picture of %2x%3 with %4 bits per pixel, not %5x%6.")
                        .arg(cfg.displayName(index)).arg(image.width()).arg(image.height()).arg(image.depth()).arg(size.width()).arg(size.height());
                    throw std::runtime_error("The display size changed. Share it again.");
                }
                const auto damage=src.damage();
                screen.update({image.constBits(),image.width(),image.height(),int(image.bytesPerLine())},
                              opened?damage:std::span<const weave::Box>{},opened && src.nativeDamage(),acquired);
                if (pipe) {
                    // What changes right after a key press is where the
                    // person is typing. Otherwise look near the pointer.
                    const int at=pipe->pointer.load();
                    if (acquired-pipe->typedAt.load()<400000 && !damage.empty() && damage.size()<8)
                        screen.focus(damage.front().x+qMin(damage.front().width,64)/2,damage.front().y+damage.front().height/2);
                    else if (at>=0 && at>>26==index)
                        screen.focus((at>>13&8191)*size.width()/8192,(at&8191)*size.height()/8192);
                }
                src.release();
                opened=fresh=true;
            } else if (!behind) continue;
        }
        weave::Allowance allowance;
        allowance.room=size_t(qMax<qint64>(1100,flow.rate*(aside?5:12)/1000));
        // Past some size the processor takes longer than the connection. Show
        // a page of photographs a shade early and make it exact right after.
        if (cfg.mode!=Mode::Exact) allowance.soon=size_t(qMin<qint64>(flow.rate/(aside?25:10),300000));
        // A fast connection waits for the processors, not the other way round.
        // Share large updates between a few of them, a few milliseconds each.
        allowance.pens=flow.rate>=1500000?weave::Crew::usual():1;
        allowance.text=allowance.pens*25000;allowance.tiles=allowance.pens*96;
        // With a slow processor the quick way is the better one: it takes a third
        // of the time and hardly more of the connection.
        allowance.brisk=brisk || scarce;
        allowance.finest=scarce?16:allowance.brisk?12:10;
        // A letter beside a film waits no longer than this for a part of it.
        if (tileTime>0) allowance.scene=int(qBound(64.0,8000/tileTime,1e6));
        const auto begun=micros();
        allowance.polish=begun>=polishAfter;
        allowance.film=begun>=filmAfter;
        auto bytes=screen.next(allowance,begun);
        resting=bytes.empty();
        if (resting) continue;
        const auto progress=screen.progress();
        Packet out;
        out.codec=Codec::Weave2;
        out.whole=progress.whole;
        out.inputs=inputs;
        out.data=FrameBytes(std::move(bytes));
        const auto done=micros();
        out.encodeUs=quint32(done-(fresh?acquired:begun));
        const auto count=out.data.size();
        // Who takes longer, the processor or the connection? The careful way
        // takes about three times as long, so leave room between the two.
        if (const double took=double(done-begun);took>2000) {
            strain+=(took*double(flow.rate)/(double(count)*1e6)-strain)/4;
            brisk=strain>(brisk?.2:.6);
        }
        filmed|=progress.film;
        if (progress.film && progress.photo) tileTime+=(double(done-begun)/progress.photo-tileTime)/(tileTime?8:1);
        // Video and sharpening leave some of the connection free. Without a
        // standing queue, the next key press or scroll goes straight through.
        const auto share=[&](int percent){return done+count*100000000/qMax<qint64>(1,flow.rate*percent);};
        // Beside someone's work a film gets by with less, so that a letter hardly
        // ever finds a picture in its way.
        if (progress.film || (progress.working && progress.photo)) filmAfter=share(aside || progress.working?45:85);
        if (progress.polished) polishAfter=share(aside?35:progress.step>3?90:70);
        {
            std::lock_guard lock(mutex);
            if (stopping) return;
            out.sequence=++sent;
            inFlight.push_back({fresh?acquired:begun,done,count});
            bytesInFlight+=count;sentAt=done;
        }
        if (pipe) pipe->passing+=count;
        const bool last=out.whole;
        emit packet(std::move(out),label);
        // Filing away what was sent can wait until the viewer has all of it,
        // unless the connection takes longer than this does anyway.
        if (last || allowance.pens==1) screen.tidy();
        cost+=double(micros()-(fresh?acquired:begun))+std::exchange(weave::Crew::helped(),0);
    }
}
Receiver::Receiver(QSize s,int maxFrames,bool exact) : size(s),capacity(size_t(maxFrames)),weave(exact) {}
Receiver::~Receiver() { stop(); wait(); }
void Receiver::stop() {
    std::lock_guard lock(mutex);
    stopping = true;
    wake.notify_one();
}
bool Receiver::push(Packet pkt) {
    std::lock_guard lock(mutex);
    if (queue.size()>=(pkt.codec==Codec::Weave2 ? 1024 : capacity)) return false;
    // Nor more than fits in memory, if they come faster than they can be shown.
    qint64 held=pkt.data.size();
    for (const auto &p:queue) held+=p.data.size();
    if (queue.size()>1 && held>256ll*1024*1024) return false;
    queue.push_back(std::move(pkt));
    wake.notify_one();
    return true;
}
// Where the viewer said that it decodes this, and the host has another way.
static bool replaceable(Codec c) {return c==Codec::VP9 || c==Codec::AV1 || c==Codec::Deep || c==Codec::HEVC444;}
void Receiver::run() {
    const Prompt prompt;
    try {
        Decoder dec(size);
        int beyond=0; // What it cannot decode, by the number of the codec.
        // Setting up takes longer than drawing. Do it before the first picture
        // arrives.
        if (weave) dec.prepare();
        qsizetype skippedBytes=0;
        quint32 skippedUs=0;
        auto shown=Clock::now();
        for (;;) {
            Packet pkt;
            {
                std::unique_lock lock(mutex);
#ifdef FLUX_PHONE_VIDEO
                // The decoder of a phone can finish a picture after its packet.
                // When nothing follows, that is the picture to end with.
                while (!stopping && queue.empty() && dec.behind()) {
                    lock.unlock();
                    if (auto more=dec.late(4);more.video) emit picture(std::move(more));
                    lock.lock();
                }
#endif
                wake.wait(lock,[&]{return stopping || !queue.empty();});
                if (stopping) return;
                pkt = std::move(queue.front());
                queue.pop_front();
            }
            const int bit=1<<int(pkt.codec);
            Picture image;
            if (!(beyond&bit)) try {image=dec.decode(pkt);}
            catch (...) {
                if (!replaceable(pkt.codec)) throw;
                beyond|=bit;
                emit unable(pkt.codec);
            }
            if (beyond&bit) {
                image.sequence=pkt.sequence;image.codec=pkt.codec;image.missing=true;
                emit picture(std::move(image));
                continue;
            }
            if (pkt.codec==Codec::Weave2 && !image.little) {
                // One picture may take several packets. Show it when it is
                // complete, or after a moment if the rest is slow to come. A
                // letter beside a film is shown at once and leaves its rhythm alone.
                std::unique_lock lock(mutex);
                const auto since=Clock::now()-shown;
                if (!pkt.whole && queue.empty() && since<std::chrono::milliseconds(40))
                    wake.wait_for(lock,std::chrono::milliseconds(8),[&]{return stopping || !queue.empty();});
                if (stopping) return;
                if (!queue.empty() && since<std::chrono::milliseconds(40)) {
                    skippedBytes+=image.bytes;skippedUs+=image.decodeUs;continue;
                }
                image.decodeUs+=std::exchange(skippedUs,0);
                shown=Clock::now();
            } else {
                std::lock_guard lock(mutex);
                // Decode every reference. Only submit the newest available
                // picture when several already arrived in the same burst.
                if (capacity>2 && !queue.empty()) { skippedBytes+=image.bytes; continue; }
            }
            image.bytes+=std::exchange(skippedBytes,0);
            emit picture(std::move(image));
        }
    } catch (const std::exception &e) { emit failure(translated(QString::fromUtf8(e.what()))); }
    catch (...) { emit failure(translated("The picture ended with an error of the system.")); } // Such as an exception of macOS.
}
}
