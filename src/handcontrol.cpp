#include "handcontrol.h"
#include "handmodel.h"
#include "handmouse.h"
#include "log.h"
#include <QBuffer>
#include <QImageReader>
#include <QSettings>
#include <QVideoFrame>
#include <QVideoFrameFormat>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
#ifdef Q_OS_MACOS
void keepHandsQuick(bool on); // maccamera.mm
#endif
namespace {
using Clock=std::chrono::steady_clock;
double seconds() {return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
// Sleeps until somebody rings or a time comes, to the millisecond.
class Alarm {
public:
#ifdef Q_OS_WIN
    Alarm() : bell(CreateEventW(nullptr,FALSE,FALSE,nullptr)),timer(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS)) {
        if (!timer) timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
    }
    ~Alarm() {CloseHandle(bell);if (timer) CloseHandle(timer);}
    void ring() {SetEvent(bell);}
    void wait(double until) {
        LARGE_INTEGER due;
        due.QuadPart=-LONGLONG(std::clamp(until-seconds(),0.,3600.)*1e7);
        HANDLE all[]{bell,timer};
        const bool timed=timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE);
        WaitForMultipleObjects(timed?2:1,all,FALSE,timed?INFINITE:DWORD(std::clamp((until-seconds())*1000,1.,3600e3)));
    }
private:
    HANDLE bell,timer;
#else
    void ring() {{std::lock_guard guard(lock);rung=true;}bell.notify_one();}
    void wait(double until) {
        std::unique_lock guard(lock);
        bell.wait_until(guard,Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::min(until,seconds()+3600)))),[&]{return rung;});
        rung=false;
    }
private:
    std::mutex lock;
    std::condition_variable bell;
    bool rung=false;
#endif
};
// When a picture was taken, on our clock. The camera says it on a clock of its
// own, and pictures arrive less evenly than they are taken. The quickest one
// shows how far both clocks are apart.
class Shutter {
public:
    double at(double arrived,qint64 stamp) {
        if (stamp<=0 || stamp==last) return arrived;
        const bool back=stamp<last;
        last=stamp;
        const double off=arrived-double(stamp)*1e-6;
        // One late picture was held up. When all are, that clock was changed.
        behind=off-apart>.25?behind+1:0;
        if (!known || back || off<apart || behind>15) {apart=off;known=true;behind=0;}
        else if (!behind) apart+=(off-apart)*.002; // Clocks drift.
        return double(stamp)*1e-6+apart;
    }
private:
    double apart=0;
    qint64 last=0;
    int behind=0;
    bool known=false;
};
// Gives the camera's picture to the models as it is, where they can read it.
class Shown {
public:
    explicit Shown(const QVideoFrame &source) : frame(source) {
        using F=QVideoFrameFormat;
        using L=hand::Picture::Layout;
        const auto format=frame.pixelFormat();
        if (format==F::Format_Jpeg) {
            // Half as large is quicker to unpack and enough.
            if (!frame.map(QVideoFrame::ReadOnly)) return;
            auto bytes=QByteArray::fromRawData(reinterpret_cast<const char *>(frame.bits(0)),frame.mappedBytes(0));
            QBuffer buffer(&bytes);
            QImageReader reader(&buffer,"jpeg");
            if (const auto s=reader.size();s.width()>1000) reader.setScaledSize(s/2);
            image=reader.read().convertToFormat(QImage::Format_RGB32);
            frame.unmap();
            use(image);
            return;
        }
        L layout{};
        std::array<std::uint8_t,3> place{0,1,2};
        switch (format) {
        case F::Format_NV12: layout=L::TwoPlanes;place={0,0,1};break;
        case F::Format_NV21: layout=L::TwoPlanes;place={0,1,0};break;
        case F::Format_YUV420P: case F::Format_YV12: layout=L::ThreePlanes;break;
        case F::Format_YUYV: layout=L::Packed;place={0,1,3};break;
        case F::Format_UYVY: layout=L::Packed;place={1,0,2};break;
        case F::Format_BGRA8888: case F::Format_BGRA8888_Premultiplied: case F::Format_BGRX8888: place={2,1,0};break;
        case F::Format_RGBA8888: case F::Format_RGBX8888: break;
        case F::Format_ARGB8888: case F::Format_ARGB8888_Premultiplied: case F::Format_XRGB8888: place={1,2,3};break;
        case F::Format_ABGR8888: case F::Format_XBGR8888: place={3,2,1};break;
        default:
            image=frame.toImage().convertToFormat(QImage::Format_RGB32);
            use(image);
            return;
        }
        if (!frame.map(QVideoFrame::ReadOnly)) return;
        mapped=true;
        picture.layout=layout;picture.place=place;picture.width=frame.width();picture.height=frame.height();
        picture.wholeRange=frame.surfaceFormat().colorRange()==F::ColorRange_Full;
        for (int i=0;i<std::min(3,frame.planeCount());++i) {picture.plane[i]=frame.bits(i);picture.stride[i]=frame.bytesPerLine(i);}
        if (format==F::Format_YV12) {std::swap(picture.plane[1],picture.plane[2]);std::swap(picture.stride[1],picture.stride[2]);}
        const int needed=layout==L::ThreePlanes?3:layout==L::TwoPlanes?2:1,least=picture.width*(layout==L::Rgb?4:layout==L::Packed?2:1);
        good=picture.width>=64 && picture.height>=64 && frame.planeCount()>=needed && picture.stride[0]>=least &&
            frame.mappedBytes(0)>=picture.stride[0]*(picture.height-1)+least;
        for (int i=1;i<needed;++i) good=good && picture.plane[i] && frame.mappedBytes(i)>=picture.stride[i]*((picture.height+1)/2-1);
        if (layout==L::Rgb && frame.surfaceFormat().scanLineDirection()==F::BottomToTop) {
            picture.plane[0]+=std::ptrdiff_t(picture.stride[0])*(picture.height-1);picture.stride[0]=-picture.stride[0];
        }
    }
    ~Shown() {if (mapped) frame.unmap();}
    Shown(const Shown &)=delete;
    explicit operator bool() const {return good;}
    hand::Picture picture;
private:
    void use(const QImage &i) {
        if (i.isNull()) return;
        picture.width=i.width();picture.height=i.height();picture.plane[0]=i.constBits();picture.stride[0]=int(i.bytesPerLine());
        picture.place=QSysInfo::ByteOrder==QSysInfo::LittleEndian?std::array<std::uint8_t,3>{2,1,0}:std::array<std::uint8_t,3>{1,2,3};
        good=picture.width>=64 && picture.height>=64;
    }
    QVideoFrame frame;
    QImage image;
    bool mapped=false,good=false;
};
}
// Two threads. One looks at pictures, always the newest. The other moves the
// pointer, also between pictures, so that it glides.
struct HandControl::Work {
    using Mood=hand::Pilot::State;
    Work(HandControl *owner,HandModel::Source model,Stage s,Choices c) : home(owner),source(std::move(model)),stage(std::move(s)),choices(std::move(c)) {
        moving=std::thread([this]{steer();});
        looking=std::thread([this]{look();});
    }
    ~Work() {
        ending=true;
        eye.ring();arm.ring();
        looking.join();moving.join();
    }
    void show(const QVideoFrame &frame) {
        const double arrived=seconds();
#ifdef Q_OS_MACOS
        const auto stamp=frame.endTime(); // There the start is that of the picture before.
#else
        const auto stamp=frame.startTime();
#endif
        {std::lock_guard guard(lock);newest=frame;newestAt=shutter.at(arrived,stamp);fresh=true;}
        eye.ring();
    }
    void choose(const Choices &c) {
        {std::lock_guard guard(lock);choices=c;chosen=true;}
        arm.ring();
    }
    void tell(State s,bool isRight=true) {
        QMetaObject::invokeMethod(home,[h=home,w=this,s,isRight]{
            if (h->work.get()!=w) return;
            h->right=isRight;h->set(s);
        },Qt::QueuedConnection);
    }
    void look() {
        hand::Helpers::prompt();
        std::unique_ptr<hand::Tracker> tracker;
        try {
            const auto bytes=stage.model.isEmpty()?HandModel(nullptr,source).data():stage.model;
            tracker=std::make_unique<hand::Tracker>(std::span(reinterpret_cast<const std::uint8_t *>(bytes.constData()),size_t(bytes.size())));
        } catch (const std::exception &e) {
            qCWarning(lcInput)<<"Hand control cannot use its model:"<<e.what();
            return tell(State::Broken);
        }
        double searched=0,seen=seconds(),told=seconds(),busy=0,longest=0;
        int pictures=0;
        const auto report=[&] {
            if (pictures) qCInfo(lcInput).noquote()<<QString("Hand control: %1 pictures a second, %2 ms for each, %3 at most, %4 threads.")
                .arg(pictures/std::max(.1,seconds()-told),0,'f',1).arg(1000*busy/pictures,0,'f',2).arg(1000*longest,0,'f',1).arg(tracker->threads());
            told=seconds();busy=longest=0;pictures=0;
        };
        while (!ending) {
            eye.wait(seconds()+3600);
            if (ending) break;
            QVideoFrame frame;
            double at=0;
            {
                std::lock_guard guard(lock);
                if (!std::exchange(fresh,false)) continue;
                frame=std::exchange(newest,{});at=newestAt;
                tracker->prefer(choices.side);
            }
            const double begun=seconds();
            const Shown shown(frame);
            if (!shown) continue;
            // Ten times a second is soon enough for a new hand, and less when there was none for a while.
            // One that was just here is searched in every picture.
            const bool search=begun-searched>=(begun-seen>20?.24:.09);
            const bool searching=!tracker->following() && !tracker->guessing() && search;
            const auto hand=tracker->look(shown.picture,search);
            if (searching) searched=begun;
            if (hand) seen=begun;
            {
                std::lock_guard guard(lock);
                sights.push_back({at,hand,{double(shown.picture.width),double(shown.picture.height)}});
                if (sights.size()>4) sights.erase(sights.begin());
            }
            arm.ring();
            busy+=seconds()-begun;++pictures;
            longest=std::max(longest,seconds()-begun);
            if (begun-told>300) report();
        }
        report();
    }
    void steer() {
        hand::Helpers::prompt();
        const auto mouse=stage.mouse?stage.mouse():HandMouse::make();
        if (!mouse) return tell(State::NotHere);
        hand::Pilot pilot;
        double looked=-10,next=0,last=0;
        std::optional<State> said;
        bool isRight=true;
        while (!ending) {
            arm.wait(next);
            if (ending) break;
            const double t=seconds();
            std::vector<Sight> news;
            {
                std::lock_guard guard(lock);
                news.swap(sights);
                if (std::exchange(chosen,false) || looked<0) pilot.adapt(choices.habits());
            }
            // Screens come and go. Asking now and then costs little.
            const auto mood=pilot.state();
            if (t-looked>(mood==Mood::Nobody?5:2) && !news.empty()) {looked=t;pilot.screens(mouse->screens(),.004);}
            for (const auto &s:news) {
                last=t;
                if (s.hand) isRight=(s.hand->right>.5)!=mirrored();
                pilot.see(t,s.at,s.hand,s.size);
            }
            // The camera went away with somebody's hand in the picture.
            if (mood!=Mood::Nobody && t-last>.5) pilot.leave();
            const auto turn=pilot.turn(t,mouse->position());
            if (turn.move) mouse->move(*turn.move);
            for (const auto &d:turn.deeds) {
                if (d.kind==hand::Pilot::Deed::Wheel) mouse->wheel(d.x,d.y);
                else mouse->button(d.button,d.kind==hand::Pilot::Deed::Press,d.again);
            }
            next=pilot.state()==Mood::Nobody && turn.deeds.empty()?t+3600:std::min(turn.next,t+.25);
            State state=State::Looking;
            switch (pilot.state()) {
            case Mood::Nobody: case Mood::Arriving: break;
            case Mood::Moving: case Mood::Clicked: state=State::Following;break;
            case Mood::Holding: state=State::Holding;break;
            case Mood::Scrolling: state=State::Scrolling;break;
            case Mood::Resting: state=State::Resting;break;
            case Mood::Yielding: state=State::MouseInUse;
            }
            if (!news.empty() && said!=state) {said=state;tell(state,isRight);}
        }
        // Nothing stays pressed.
        pilot.leave();
        for (const auto &d:pilot.turn(seconds(),mouse->position()).deeds) if (d.kind==hand::Pilot::Deed::Release) mouse->button(d.button,false);
    }
    bool mirrored() {std::lock_guard guard(lock);return choices.mirrored;}
    struct Sight {double at;std::optional<hand::Hand> hand;hand::Point size;};
    HandControl *home;
    HandModel::Source source;
    Stage stage;
    std::mutex lock;
    Choices choices;
    QVideoFrame newest;
    double newestAt=0;
    Shutter shutter;
    bool fresh=false,chosen=false;
    std::vector<Sight> sights;
    std::atomic<bool> ending{false};
    Alarm eye,arm;
    std::thread moving,looking;
};
HandControl::Choices HandControl::Choices::load() {
    const QSettings s;
    Choices c;
    const auto percent=[&](const char *key){return std::clamp(s.value(key,50).toInt(),0,100);};
    c.camera=s.value("handCamera").toByteArray();
    c.side=hand::Tracker::Side(std::clamp(s.value("handSide",0).toInt(),0,2));
    // Under new names since the steering changed. What fitted the old one would be far too fast now.
    c.speed=percent("handPointerSpeed");c.calm=percent("handSteadiness");c.touch=percent("handClickDistance");
    c.rightClick=s.value("handRightClick",true).toBool();c.doubleClick=s.value("handDoubleClick",true).toBool();
    c.scroll=s.value("handScroll",true).toBool();
    c.reversed=s.value("handReversed",false).toBool();c.mirrored=s.value("handMirrored",false).toBool();
    return c;
}
void HandControl::Choices::save() const {
    QSettings s;
    s.setValue("handCamera",camera);s.setValue("handSide",int(side));
    s.setValue("handPointerSpeed",speed);s.setValue("handSteadiness",calm);s.setValue("handClickDistance",touch);
    for (const char *old:{"handSpeed","handCalm","handTouch"}) s.remove(old);
    s.setValue("handRightClick",rightClick);s.setValue("handDoubleClick",doubleClick);s.setValue("handScroll",scroll);
    s.setValue("handReversed",reversed);s.setValue("handMirrored",mirrored);
}
hand::Habits HandControl::Choices::habits() const {
    hand::Habits h;
    h.reach=.24*std::pow(.25,speed/100.); // From 24 centimeters for a screen to 6.
    h.calm=calm/100.;h.touch=touch/100.;
    h.rightClick=rightClick;h.doubleClick=doubleClick;h.scroll=scroll;h.reversed=reversed;h.mirrored=mirrored;
    return h;
}
HandControl::HandControl(QObject *parent,HandModel::Source source) : QObject(parent),files(new HandModel(this,std::move(source))),chosen(Choices::load()) {
    connect(files,&HandModel::changed,this,&HandControl::update);
    access.setInterval(1500);
    connect(&access,&QTimer::timeout,this,&HandControl::update);
}
HandControl::~HandControl() {on=false;stop();}
bool HandControl::wanted() {return QSettings().value("handControl",false).toBool();}
void HandControl::setWanted(bool want) {
    QSettings().setValue("handControl",want);
    qCInfo(lcInput)<<"Hand control is"<<(want?"on.":"off.");
    on=want;
    if (!on) {files->cancel();stop();return set(State::Off);}
    if (HandMouse::access(true)!=HandMouse::Access::Never && !files->ready()) files->download();
    update();
}
void HandControl::start() {
    on=wanted();
    if (!on) return;
    // It was there when they turned it on, so it may come again without asking.
    if (!files->ready()) files->download();
    update();
}
void HandControl::set(State state) {
    if (now==state && state!=State::Downloading) return;
    now=state;
    emit changed();
}
void HandControl::update() {
    if (!on || staged) return;
    const auto may=HandMouse::access();
    if (may==HandMouse::Access::Never) {stop();return set(State::NotHere);}
    switch (files->state()) {
    case HandModel::State::Missing: stop();return set(State::NeedsModel);
    case HandModel::State::Downloading: return set(State::Downloading);
    case HandModel::State::Checking: return set(State::Checking);
    case HandModel::State::Failed: return set(State::DownloadFailed);
    case HandModel::State::Ready: break;
    }
    if (may==HandMouse::Access::Ask) {
        // They may allow it at any moment.
        stop();access.start();
        return set(State::NeedsAccess);
    }
    access.stop();
    if (!work) run();
}
void HandControl::run() {
    set(State::Starting);
    work=std::make_unique<Work>(this,files->from(),stage,chosen);
#ifdef Q_OS_MACOS
    keepHandsQuick(true);
#endif
    if (staged) return;
    CameraFeed::Wish wish{chosen.camera,{960,540},30,true};
    watch=CameraFeed::shared().watch(wish,this,[w=work.get()](const QVideoFrame &frame){w->show(frame);},
        [this](CameraFeed::State state,const QString &name){
            using S=CameraFeed::State;
            cameraName=name;
            switch (state) {
            case S::Denied: set(State::CameraDenied);break;
            case S::Missing: set(State::NoCamera);break;
            case S::Busy: set(State::CameraBusy);break;
            case S::Starting: set(State::Starting);break;
            case S::Running: if (now!=State::Broken && now<State::Looking) set(State::Looking);break;
            case S::Off: break;
            }
        });
}
void HandControl::stop() {
    access.stop();
    watch.reset(); // First, so that no picture comes any more.
    work.reset();
#ifdef Q_OS_MACOS
    keepHandsQuick(false);
#endif
}
void HandControl::choose(const Choices &c) {
    const bool other=c.camera!=chosen.camera;
    chosen=c;chosen.save();
    if (!work) return;
    if (other) {stop();run();} else work->choose(c);
}
void HandControl::help() {
    switch (now) {
    case State::NeedsModel: case State::DownloadFailed: files->download();break;
    case State::NeedsAccess: HandMouse::access(true);HandMouse::openSettings();break;
    case State::CameraDenied: CameraFeed::openSettings();break;
    case State::Broken: stop();files->remove();files->download();break;
    default: break;
    }
}
void HandControl::startWith(Stage s) {stop();stage=std::move(s);staged=on=true;run();}
void HandControl::feed(const QVideoFrame &frame) {if (work) work->show(frame);}
}
