#include "collaboration.h"
#include "home.h"
#include "folder.h"
#include "dropfolder.h"
#include "virtualscreen.h"
#include "participants.h"
#include "team.h"
#include <QLabel>
#include "recordingindex.h"
#include "recording.h"
#include "sharedinput.h"
#include "viewer.h"
#include "viewingsession.h"
#include "deviceid.h"
#include "saveddevices.h"
#include "calendar.h"
#ifdef Q_OS_MACOS
#include <CoreGraphics/CoreGraphics.h>
#endif
#include <QWidget>
#include <QtConcurrentRun>
#include <atomic>
#include <mutex>
#include <thread>
#include <QInputMethodEvent>
#include <QMenu>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QMessageBox>
#include <QListWidget>
#include <QLineEdit>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <QDateTime>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFileDialog>
#include <QProcess>
#include <QPushButton>
#include <QTabWidget>
#include <QThreadPool>
#include <QTextStream>
#include <QScopeGuard>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QtEndian>
#include <random>
#include <deque>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
void settle() {
    QEventLoop loop;
    QTimer::singleShot(230,&loop,&QEventLoop::quit);
    loop.exec();
}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QEventLoop loop;QTimer::singleShot(20,&loop,&QEventLoop::quit);loop.exec();
    }
    return true;
}
void encoding() {
    QMimeData source;
    source.setText("Hello <world>");
    source.setHtml("<b>Hello</b> &lt;world&gt;");
    auto packet=ClipboardText::encode(&source,true,false);
    auto result=ClipboardText::decode(packet);
    check(result.text==source.text() && result.html.contains("<b>Hello</b>") &&
          result.html.contains("&lt;world&gt;"),"safe bold text");
    check(ClipboardText::encode(result.mime().get(),true,true).isEmpty(),"remote echo");
    auto attack=ClipboardText::decode(QByteArray("\xff" "F[[2,\"<img src=bad>\"]]"));
    check(!attack.html.contains("<img") && attack.text=="<img src=bad>","foreign markup");
    for (const auto &bad:{QByteArray("\xff" "F[[100,\"run\"]]"),QByteArray("\xff" "Fbad"),QByteArray("a\0b",3),QByteArray(16385,'x')})
        check(ClipboardText::decode(bad).text.isEmpty(),"bad clipboard accepted");
    for (auto text:{QString("flux://auto/abc"),QString(43,'x'),QString("/watch#secret")}) {
        source.setText(text);
        check(ClipboardText::encode(&source,false,true).isEmpty(),"secret auto-sent");
    }
    source.setText(QString(16384,'x'));
    check(ClipboardText::encode(&source,true,false).size()==16384,"plain fallback");
}
void inputOwnership() {
    QList<Input> output;
    auto group=std::make_shared<SharedInput>([&](const flux::Display &,Input e){output.append(e);});
    auto a=group->participant(),b=group->participant();
    // The last one to act on a display uses it. What the one before held is let go.
    a({},{Action::Down,7,8,1});b({},{Action::Down,9,12,1});
    check(output.size()==3 && output[1].action==Action::Up && output[2].action==Action::Down && output[2].x==9,
          "taking over kept the first viewer's button down");
    a({},{Action::Release});a({},{Action::Up,5,6,1});
    check(output.size()==3,"one viewer released another's mouse button");
    b({},{Action::Release});
    check(output.size()==4 && output.last().action==Action::Up,"held button not released");
#ifdef _WIN32
    // Return and Enter are one key there.
    a({},{Action::KeyDown,0,0,Qt::Key_Return});b({},{Action::KeyDown,0,0,Qt::Key_Enter});
    check(output.size()==7 && output[5].action==Action::KeyUp && output[6].action==Action::KeyDown,"key alias not let go");
    a({},{Action::Release});
    check(output.size()==7,"one viewer released another's key");
    b({},{Action::Release});
    check(output.size()==8 && output.last().action==Action::KeyUp,"key not released");
#endif
    a({},{Action::Down,2,2,1});group->pause(true);b({},{Action::Move,1,1});
    check(output.last().action==Action::Release,"approval did not release and pause input");
    group->pause(true,SharedInput::Pause::VirtualScreen);
    group->pause(false);b({},{Action::Move,1,1});
    check(output.last().action==Action::Release,"closing Viewers unpaused the screen prompt");
    group->pause(false,SharedInput::Pause::VirtualScreen);b({},{Action::Move,1,1});
    check(output.last().action==Action::Move,"remote input did not resume");
}
// Several people use different displays at once, each display by whoever
// acted there last. There is one pointer and one keyboard focus for them all.
void displayUsers() {
    QList<std::pair<QString,Input>> output;
    auto group=std::make_shared<SharedInput>([&](const flux::Display &d,Input e){output.append({d.id,e});});
    auto a=group->participant(),b=group->participant();
    const flux::Display one{"one","One"},two{"two","Two"};
    const auto sent=[&](Action action,const QString &on){
        return !output.isEmpty() && output.last().first==on && output.last().second.action==action;
    };
    a(one,{Action::Move,10,10});b(two,{Action::Move,20,20});
    check(output.size()==2 && group->user("one")==1 && group->user("two")==2,"two displays, two people");
    // A drag on one display finishes before anyone moves the pointer on another.
    a(one,{Action::Down,10,10,1});b(two,{Action::Move,21,21});
    check(output.size()==3 && sent(Action::Down,"one"),"a move on another display broke a drag");
    a(one,{Action::Up,12,12,1});b(two,{Action::Move,22,22});
    check(output.size()==5 && sent(Action::Move,"two"),"the other display stayed blocked after the drag");
    // Typing goes to the display of the last click, whoever's window has the keyboard.
    b(two,{Action::Down,22,22,1});b(two,{Action::Up,22,22,1});
    const auto before=output.size();
    a(one,{Action::Text,0,0,'a'});
    check(output.size()==before,"typed into another person's window");
    b(two,{Action::Text,0,0,'b'});
    check(sent(Action::Text,"two") && output.last().second.code=='b',"typing on the display of the last click");
    a(one,{Action::Down,10,10,1});a(one,{Action::Up,10,10,1});a(one,{Action::Text,0,0,'a'});
    check(sent(Action::Text,"one") && output.last().second.code=='a',"a click did not bring the keyboard");
    // On the same display the newcomer takes over at once, by moving or typing.
    b(one,{Action::Text,0,0,'c'});
    check(sent(Action::Text,"one") && group->user("one")==2,"typing did not take over the display");
    a(one,{Action::Down,30,30,1});b(one,{Action::Move,31,31});
    check(output.size()>=2 && output[output.size()-2].second.action==Action::Up && sent(Action::Move,"one") &&
          group->user("one")==2,"taking over kept the other person's button down");
    a(one,{Action::Up,30,30,1});
    check(sent(Action::Move,"one"),"a button was released twice");
    // A held modifier key changes clicks on every display, so they wait.
    if (nativeKey(Qt::Key_Shift)>=0) {
        a(one,{Action::Down,10,10,1});a(one,{Action::Up,10,10,1});a(one,{Action::KeyDown,0,0,Qt::Key_Shift});
        const auto held=output.size();
        b(two,{Action::Down,20,20,1});
        check(output.size()==held,"a click on another display while Shift was held");
        a(one,{Action::KeyUp,0,0,Qt::Key_Shift});b(two,{Action::Down,20,20,1});
        check(sent(Action::Down,"two"),"clicks stayed blocked after Shift");
        b(two,{Action::Release});
    }
    a(one,{Action::Release});b(two,{Action::Release});
}
// The keyboard follows the last click or pen touch, even after its owner looks
// away. A pen that only hovers holds nobody back, and one that leaves takes
// nothing over. What the host cannot press takes nothing over either.
void displayFocus() {
    QList<std::pair<QString,Input>> output;
    auto group=std::make_shared<SharedInput>([&](const flux::Display &d,Input e){output.append({d.id,e});});
    auto a=group->participant(),b=group->participant();
    const flux::Display one{"one","One"},two{"two","Two"};
    const auto typed=[&](char c,const QString &on){
        return std::any_of(output.begin(),output.end(),[&](const auto &o){
            return o.first==on && o.second.action==Action::Text && o.second.code==c;
        });
    };
    a(one,{Action::Text,0,0,'a'});b(two,{Action::Text,0,0,'b'});
    check(typed('a',"one") && !typed('b',"two"),"two people typed into one window before any click");
    Input touch{Action::Pen,20,20};touch.pen.flags=PenState::Near|PenState::Touching;
    Input hover=touch;hover.pen.flags=PenState::Near;
    const Input gone{Action::Pen,20,20};
    b(two,touch);b(two,hover);b(two,{Action::Text,0,0,'c'});
    check(typed('c',"two"),"a pen's touch did not bring the keyboard");
    b(two,{Action::Release});a(one,{Action::Text,0,0,'d'});
    check(!typed('d',"one"),"typed into a window whose owner only looked away");
    b(two,hover);
    auto before=output.size();
    a(one,{Action::Move,10,10});
    check(output.size()==before+1,"a hovering pen held back another display");
    a(one,{Action::Down,10,10,1});b(two,gone);
    check(output.last().second.action==Action::Pen && !output.last().second.pen.flags && group->user("one")==1 &&
          std::none_of(output.end()-2,output.end(),[](const auto &o){return o.second.action==Action::Up;}),"a pen that left took over a drag");
    before=output.size();
    a(two,gone);
    check(output.size()==before,"someone lifted a pen they did not have");
    if (nativeKey(Qt::Key_Launch0)<0) {
        b(one,{Action::KeyDown,0,0,Qt::Key_Launch0});
        check(output.size()==before && group->user("one")==1,"a key the host cannot press took over a drag");
    }
    a(one,{Action::Up,10,10,1});
    if (nativeKey(Qt::Key_Shift|keypadFlag)>=0) {
        a(one,{Action::KeyDown,0,0,Qt::Key_Shift|keypadFlag});
        before=output.size();
        b(two,{Action::Down,20,20,1});
        check(output.size()==before,"Shift from the keypad did not hold back another display");
        a(one,{Action::KeyUp,0,0,Qt::Key_Shift|keypadFlag});
    }
    a(one,{Action::Release});b(two,{Action::Release});
}
void viewerScaling() {
    const QSize small(512,288);
    const auto source=(small*QApplication::primaryScreen()->devicePixelRatio())*3;
    Config cfg;
    cfg.screens.append({"test","test",{},source});
    Viewer window(0,cfg);
    auto *canvas=window.findChild<QWidget *>("desktop");
    window.resize(small);window.show();
    Picture frame;frame.codec=Codec::Weave;frame.surface=std::make_shared<Surface>();
    auto &image=frame.surface->image;
    image=QImage(source,QImage::Format_RGB32);
    // One-pixel strokes in each direction, like small type and grid lines.
    for (int y=0;y<image.height();++y) {
        auto *row=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x=0;x<image.width();++x) row[x]=qRgb(x%3 ? 0:255,y%3 ? 0:255,48);
    }
    frame.surface->changed=image.rect();window.receive(frame);
    auto reduced=canvas->grab().toImage();
    for (int i=20;i<84;++i) {
        auto pixel=reduced.pixel(i,i);
        check(qAbs(qRed(pixel)-85)<=2 && qAbs(qGreen(pixel)-85)<=2,"thin strokes lost at one-third size");
    }
    for (auto size : {QSize(1231,692),QSize(1920,1080)}) {
        window.resize(size);
        auto shot=canvas->grab().toImage();
        int blended=0,contrast=0;
        for (int x=20;x<84;++x) {
            int value=qRed(shot.pixel(x,shot.height()/2));
            if (value>12 && value<243) ++blended;
            contrast=qMax(contrast,value);
        }
        check(blended>16 && contrast>160,"fractional scaling lost antialiasing or contrast");
    }
    window.findChild<QAction *>("scale2")->trigger();
    window.resize(small*3);
    auto actual=canvas->grab().toImage().convertToFormat(QImage::Format_RGB32);
    actual.setDevicePixelRatio(1);
    check(actual==image,"actual pixels changed after resizing");
}
// Sharing builds the Viewers panel. Reading the empty team directory there
// once added a key to it, so the host looked signed in to a team and stopped
// listening for allowed devices until FluxDesk was restarted.
void personalStaysPersonal() {
    Team team(nullptr,QString());
    check(!team.signedIn() && !team.managed(),"Personal mode expected");
    Config cfg;cfg.screens.append({"generated","test",{},{320,180}});
    {Participants room(&team,cfg,QHostAddress::LocalHost,0,nullptr);}
    check(!team.signedIn() && team.directory().isEmpty(),"sharing turned a Personal session into a team");
    // Opening Viewers remotely pauses input. It must come back by itself.
    int inputs=0;
    auto controls=std::make_shared<SharedInput>([&](const flux::Display &,Input e){inputs+=e.action==Action::Move;});
    auto remote=controls->participant();
    Participants room(&team,cfg,QHostAddress::LocalHost,0,nullptr,&capture,controls);
    room.findChild<QTimer *>("unattended")->setInterval(300);
    room.show();remote({},{Action::Move,1,1});
    check(room.isVisible() && !inputs,"Viewers did not pause remote input");
    check(until(3000,[&]{return !room.isVisible();}),"unattended Viewers panel stayed open");
    remote({},{Action::Move,1,1});
    check(inputs==1,"remote input stayed paused after Viewers closed");
}
void savedAccess() {
    const auto key=Saved::publicKey(QByteArray(32,'x'));
    const auto viewer=Saved::viewerSecret(QByteArray(32,'v'),key);
    check(viewer.size()==32 && viewer==Saved::viewerSecret(QByteArray(32,'v'),key) &&
          viewer!=Saved::viewerSecret(QByteArray(32,'v'),QByteArray(32,'y')) &&
          Saved::viewerSecret({},key).isEmpty(),"viewer key must be stable and scoped to one host");
    check(key.size()==32 && Saved::port(key)>=49152,"invalid device identity");
    auto guest=Saved::fromHost(Saved::hostInfo(key,false));
    check(guest.key==key && !guest.local && guest.routes.isEmpty(),"incorrect host contact");
    const auto routes=Saved::fromHost(Saved::hostInfo(key,true,{QHostAddress("192.168.10.5"),QHostAddress("198.51.100.1")}));
    check(routes.local && routes.routes.size()==6 && routes.routes.startsWith(QByteArray::fromHex("c0a80a05")),
          "saved contact must only include authorized private routes");
    auto local=Saved::hostInfo(key,false);local[0]=2;
    check(Saved::fromHost(local).name.isEmpty(),"unreachable local contact saved");
    check(Saved::save(guest,false) && Saved::devices(false).size()==1 &&
          Saved::remove(guest,false) && Saved::devices(false).isEmpty(),"recent device persistence");
    {
        // Every invitation from one computer, over the internet, the local
        // network or without saved access, leaves one entry for it.
        auto internet=guest;internet.name="STUDIO-PC";
        auto nearby=Saved::fromHost(Saved::hostInfo(Saved::publicKey(QByteArray(32,'n')),true,{QHostAddress("192.168.10.6")}));
        nearby.name="studio-pc";
        Saved::Device once;once.name="STUDIO-PC";
        Saved::Device elsewhere;elsewhere.name="OFFICE-PC";
        check(Saved::save(internet,false) && Saved::save(elsewhere,false) && Saved::save(nearby,false),"recent contacts");
        auto list=Saved::devices(false);
        check(list.size()==2 && list[0].key==nearby.key && list[1].name=="OFFICE-PC","older entry of the same computer kept");
        check(Saved::save(once,false),"visit without saved access");
        list=Saved::devices(false);
        check(list.size()==2 && list[0].key==nearby.key,"a visit without saved access hid the saved one");
        check(Saved::remove(list[0],false) && Saved::remove(elsewhere,false) && Saved::devices(false).isEmpty(),
              "forgetting a computer left another entry of it");
    }
    check(Saved::fromHost(QByteArray(2,1)).name.isEmpty(),"malformed contact accepted");
    check(Saved::fromHost(Saved::hostInfo()).key.isEmpty(),"one visit gave saved access");
    Config offered;
    offered.screens.append({"id","Display",{0,0,640,480},{640,480}});
    offered.control=offered.audio=offered.hostMic=offered.viewerMic=true;
    offered.options.tools=allTools;offered.options.durationSeconds=120;offered.options.idleSeconds=60;
    offered.options.watermark="Private";
    auto info=Saved::viewerInfo(QByteArray(32,'x'),"invite");
    auto device=Saved::fromViewer(info,"invite",true,offered);
    check(Saved::fromViewer(info,"another invite",true,offered).key.isEmpty(),"replayed device signature accepted");
    auto tampered=info;tampered[0]^=1;
    check(Saved::fromViewer(tampered,"invite",true,offered).key.isEmpty(),"changed viewer key accepted");
    check(Saved::save(device,true) && Saved::devices(true).size()==1,"pairing did not persist");
    const auto allowed=Saved::devices(true).first();
    Config restored;
    check(allowed.local && allowed.key==key && allowed.restore(restored,offered.screens),"identity or display mismatch");
    // Its own microphone and camera for programs here come with control, but only for those.
    check(restored.viewerMic && restored.viewerMicOutput==VirtualMicrophone::id && restored.viewerCam,"a saved computer cannot lend its camera");
    lending::setWanted(false);
    Config plain;
    check(allowed.restore(plain,offered.screens) && !plain.viewerMic && !plain.viewerCam,"lending cannot be turned off");
    lending::setWanted(true);
    check(restored.control && !restored.audio && !restored.hostMic &&
          restored.options.tools==(Files|Clipboard) && restored.options.durationSeconds==120 &&
          restored.options.idleSeconds==60 && restored.options.watermark=="Private","saved permissions expanded");
    check(Saved::revokeFiles(allowed) && Saved::devices(true).first().restore(restored,offered.screens) &&
          restored.control && restored.options.tools==Clipboard,"saved file access not revoked independently");
    {
        // A display that comes back under a new number, as the placeholder of
        // a Mac without a monitor does, is still the one. Never a look-alike
        // beside it, and never one in another place or of another size.
        auto renumbered=offered.screens;renumbered[0].id="id2";
        check(allowed.restore(restored,renumbered) && restored.screens.value(0).id=="id2","renumbered display refused");
        auto moved=renumbered;moved[0].bounds.moveLeft(640);
        check(!allowed.restore(restored,moved),"display in another place accepted");
        // Someone arranged the displays. The same one is still allowed.
        auto arranged=offered.screens;arranged[0].bounds.moveTopLeft({-640,120});
        check(allowed.restore(restored,arranged) && restored.screens.value(0).bounds==arranged[0].bounds,"arranged display refused");
        auto resized=renumbered;resized[0].pixels={1280,960};
        check(!allowed.restore(restored,resized),"display of another size accepted");
        auto twins=renumbered;twins.append(renumbered[0]);twins[1].id="id3";
        check(!allowed.restore(restored,twins),"one of two identical displays accepted");
        auto stayed=offered.screens;stayed.append(renumbered[0]);stayed[0].pixels={1280,960};
        check(!allowed.restore(restored,stayed),"look-alike accepted while the display is still there");
        check(allowed.restore(restored,offered.screens) && restored.screens.value(0).id=="id","display lookup changed");
    }
    offered.options.tools=Chat|Clipboard;
    auto noFiles=Saved::fromViewer(info,"invite",true,offered);
    check(!noFiles.files && noFiles.restore(restored,offered.screens) && restored.options.tools==Clipboard,
          "Always allow without file permission enabled session tools other than the clipboard");
    QSettings prefs;
    const auto original=prefs.value("reconnect/allowed").toList();
    auto edited=original.first().toMap();
    edited["files"]=true;
    prefs.setValue("reconnect/allowed",QVariantList{edited});
    check(Saved::devices(true).isEmpty(),"modified saved file permission accepted");
    edited.remove("grantTag");edited.remove("files");
    prefs.setValue("reconnect/allowed",QVariantList{edited});
    check(Saved::devices(true).isEmpty(),"downgraded saved permission accepted");
    prefs.setValue("reconnect/allowed",original);
    offered.screens[0].hardwareId="replacement";
    check(!allowed.restore(restored,offered.screens),"substituted display accepted");
    {
        // Where the desktop itself chooses the screen, it stays allowed wherever that screen is. One that the desktop
        // makes for a visit goes with it.
        auto desk=offered;desk.screens[0].id="desk";desk.screens[0].portal=true;
        const auto there=Saved::fromViewer(info,"invite",true,desk);
        desk.screens[0].bounds.moveTopLeft({640,120});
        check(!there.key.isEmpty() && there.restore(restored,desk.screens) && restored.screens.value(0).id=="desk","a screen that the desktop chooses is not found again");
        check(!there.restore(restored,{offered.screens[0]}),"another screen stands in for the one that the desktop chooses");
        desk.screens[0].virtualScreen=true;
        check(Saved::fromViewer(info,"invite",true,desk).key.isEmpty(),"a screen made for one visit persisted");
    }
    offered.options.managed=true;
    check(Saved::fromViewer(info,"invite",false,offered).key.isEmpty(),"team policy bypassed");
    check(Saved::remove(device,true) && Saved::devices(true).isEmpty(),"revocation did not persist");
    check(Saved::revokeFiles(allowed) && Saved::devices(true).isEmpty(),"stale file revocation restored device");
}
// Real TLS, capture workers, viewer windows and menus. Inject only the OS
// monitor lease and pixels so this never touches the user's display layout.
// One side is an earlier version, which knows a single extra screen. See
// tests/abilities.cpp for several at once.
void virtualScreens(bool quic,bool oldHost) {
    flux::Display a{"a","Primary",{0,0,640,480},{640,480}},b{"b","Second",{640,0,640,480},{640,480}};
    a.hardwareId="panel1";
    auto replacement=a;replacement.hardwareId="panel2";
    check(displaysIntact({a},{a,b}) && displaysIntact({a},{a}) && !displaysIntact({a},{replacement,b}) &&
          !displaysIntact({a,b},{a}),"monitor removal was confused with replacement");
    enum Case { Legacy, Denied, Unavailable, Overlap, BadCapture, Remove, HostRemove, Disconnect, Pending };
    for (auto scenario:{Legacy,Denied,Unavailable,Overlap,BadCapture,Remove,HostRemove,Disconnect,Pending}) {
        struct Pattern final : Capture {
            QImage image{320,180,QImage::Format_RGB32};
            bool bad;
            explicit Pattern(const flux::Display &d):bad(d.id=="bad") {
                image.fill(d.virtualScreen ? Qt::green : Qt::red);
            }
            bool acquire(int) override {
                if (bad) throw std::runtime_error("Simulated hotplug failure");
                return true;
            }
            QImage pixels() override {return image;}
            void release() override {}
        };
        int prompts=0,original=0,extra=0,removed=0,inputs=0;
        bool done=false,warned=false,hostAdd=false,hostRemove=false;
        std::atomic_int created=0,released=0;
        Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>(d);},
            {},[&](const flux::Display &d,Input e){if (e.action==Action::Move && d.virtualScreen) ++inputs;});
        Link viewer;
        (oldHost?host:viewer).limitAbilities(0);
        ViewingSession session(&viewer,"Local",nullptr);
        auto wait=[&](auto condition,const char *message){
            QElapsedTimer timer;timer.start();
            while (!condition() && timer.elapsed()<(quic?10000:3500)) {
                QCoreApplication::processEvents(QEventLoop::AllEvents,10);
                QThread::msleep(2);
            }
            if (!condition()) qWarning()<<"Screen test"<<scenario<<message;
            check(condition(),message);
        };
        if (scenario!=Legacy) host.enableVirtualScreen([&](const CancelScreen &cancelled){
            ++created;
            auto lease=std::shared_ptr<void>(new int(1),[&](void *p){delete static_cast<int *>(p);++released;});
            if (scenario==Pending) {
                for (int i=0;i<500 && !cancelled->load();++i) QThread::msleep(2);
            }
            if (scenario==Unavailable) return VirtualScreen::failed("No adapter");
            flux::Display screen{scenario==BadCapture?"bad":"new","Virtual screen",
                           {scenario==Overlap?0:320,0,320,180},{320,180}};
            return VirtualScreen{screen,lease,{}};
        });
        QObject::connect(&host,&Link::virtualScreenAction,&session,[&](QString label,bool enabled){
            hostAdd=enabled && label.startsWith("Add");
            hostRemove=enabled && label.startsWith("Remove");
        });
        QObject::connect(&host,&Link::virtualScreenRequested,&session,[&]{
            ++prompts;host.answerVirtualScreen(scenario!=Denied);
        });
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::started,&session,[&](Config cfg){session.start(cfg,1);});
        QObject::connect(&viewer,&Link::finished,&session,[&](QString){done=true;});
        QObject::connect(&viewer,&Link::warning,&session,[&](QString){warned=true;});
        QObject::connect(&viewer,&Link::displayRemoved,&session,[&]{++removed;});
        QObject::connect(&viewer,&Link::frame,&session,[&](int i,Picture p){
            if (i==0 && p.image().pixel(0,0)==qRgb(255,0,0)) ++original;
            if (i==1 && p.image().pixel(0,0)==qRgb(0,255,0)) ++extra;
        });
        Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
        cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
        if (quic) {
            cfg.relays=RelayAccess::Disabled;
            host.hostInternet(cfg);
        } else host.host(cfg,QHostAddress::LocalHost,0);
        wait([&]{return original>0;},"original screen missing");
        auto action=[&]{return session.windows().first()->findChild<QAction *>("virtualScreen");};
        check(action(),"virtual screen menu missing");
        if (scenario==Legacy) {
            check(!action()->isEnabled(),"unsupported host allowed screen request");
            viewer.requestVirtualScreen();
            check(!prompts,"old host received a request");
        } else {
            wait([&]{return action()->isEnabled();},"screen extension negotiation failed");
            wait([&]{return hostAdd;},"host add action unavailable");
            // The open window keeps its place and full screen while screens come and go.
            QPointer<Viewer> first=session.windows().first();
            QRect kept;
            if (scenario==Remove) {
                first->showFullScreen();
                // The state changes before the window has the size of its monitor.
                wait([&]{return first->isFullScreen() && first->geometry()==first->screen()->geometry();},"full screen did not start");
                kept=first->geometry();
            }
            if (scenario==HostRemove || scenario==Denied) host.requestVirtualScreen();
            else {
                action()->trigger();
                viewer.requestVirtualScreen();
            }
            wait([&]{return prompts==1;},"screen approval missing");
            if (scenario==Pending) {
                wait([&]{return created==1;},"provisioning did not start");
            } else if (scenario==Remove || scenario==HostRemove || scenario==Disconnect) {
                wait([&]{return extra>0 && session.windows().size()==2;},"virtual stream missing");
                check(hostRemove && action()->text().startsWith("Remove") &&
                    session.windows().first()->findChild<QAction *>("display2"),"screen menu was not updated");
                if (scenario==Remove) check(first && first->isFullScreen() && first->geometry()==kept &&
                    session.windows()[1]->isVisible(),"adding a screen moved the open window");
                viewer.input(1,{Action::Move,10,20});
                wait([&]{return inputs==1;},"virtual input went to the wrong screen");
                if (scenario==Remove || scenario==HostRemove) {
                    if (scenario==Remove) action()->trigger();else host.removeVirtualScreen();
                    wait([&]{return removed==1 && released==1 && hostAdd && action()->isEnabled();},"removal did not release the screen");
                    check(session.windows().size()==1 && action()->text().startsWith("Add"),"display menu not restored");
                    if (scenario==Remove) check(first && first->isFullScreen() && first->geometry()==kept,
                                                "removing a screen moved the open window");
                }
            } else {
                wait([&]{return warned && action()->isEnabled();},"screen error not reported");
                check(session.windows().size()==1 && !extra && hostAdd,"failed screen was shared or host retry blocked");
                if (scenario==Denied) check(!created,"unapproved adapter created");
                if (scenario==BadCapture) check(removed==1,"failed capture remained visible");
            }
            check(prompts==1 && created<=1 && !done,"duplicate screen or disconnected original");
        }
        viewer.stop();host.stop();
        wait([&]{return released==created;},"monitor leaked after disconnect");
    }
    qInfo()<<"Virtual screen negotiation with an earlier"<<(oldHost?"host,":"viewer,")<<"consent, input, isolation, removal and cleanup passed";
}
QByteArray sampleFile(int bytes) {
    QByteArray data(bytes,Qt::Uninitialized);
    std::mt19937 rng(420);
    for (auto &b:data) b=char(rng()&255);
    return data;
}
QPushButton *named(QWidget &window,const char *id,const QString &text={}) {
    for (auto *b:window.findChildren<QPushButton *>(id)) if (text.isEmpty() || b->text()==text) return b;
    throw std::runtime_error(QString("missing button %1 %2").arg(id,text).toStdString());
}
// Connect on the card of a saved computer, or of the latest one.
QPushButton *savedButton(QWidget &home,const QByteArray &key={}) {
    for (auto *b:home.findChildren<QPushButton *>("soft"))
        if (key.isEmpty()?b->property("latest").toBool():b->property("savedKey")==key) return b;
    return nullptr;
}
// Opt-in, two authenticated QUIC endpoints on this computer. Use fresh
// identities, generated pixels and an in-memory offer. Never use a relay.
void recentBackground() {
    // An intentionally absent display proves we reached the authenticated
    // grant check without allowing this test to capture the real desktop.
    const auto host=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),host);
    const auto contact=Saved::fromHost(Saved::hostInfo(host,true,QNetworkInterface::allAddresses()));
    Config cfg;
    cfg.screens.append({"synthetic-missing","Absent",{0,0,640,480},{640,480}});
    const auto grant=Saved::fromViewer(Saved::viewerInfo(secret,"local"),"local",true,cfg);
    check(Saved::save(contact,false),"recent test contact");
    {
        // Use a bare peer here so the two ends never try to own the same
        // saved listener in this single test profile.
        Link peer;
        bool returned=false;
        QObject::connect(&peer,&Link::returning,&peer,[&](QByteArray key){returned=key==grant.key;});
        peer.openSaved(Saved::port(host),Saved::seed(Saved::Identity::LocalHost),grant.key,RelayAccess::Disabled);
        Home viewer;
        auto *recent=savedButton(viewer);
        check(recent && recent->property("savedKey")==host,"recent button missing");
        recent->click();
        QElapsedTimer wait;wait.start();
        while (wait.elapsed()<6000 && !returned) settle();
        check(returned,"recent button did not authenticate");
        peer.stop();
    }
    check(Saved::save(grant,true),"recent test grant");
    Home listener;
    listener.show();settle();
    check(!listener.close() && (listener.isHidden() || listener.isMinimized()),"idle listener quit on close");
    auto *notice=listener.findChild<QLabel *>("noticeText");
    check(notice,"missing listener notice");
    Link viewer;
    viewer.openSaved(0,secret,host+contact.routes,RelayAccess::Disabled);
    QElapsedTimer wait;wait.start();
    while (wait.elapsed()<6000 && !notice->text().contains("Displays changed")) settle();
    check(notice->text().contains("Displays changed"),"background listener did not check saved displays");
    check(Saved::remove(grant,true) && Saved::remove(contact,false),"test grant cleanup");
    qInfo()<<"Recent button authenticated and background listener rejected a missing display";
}
// The mark beside a recent computer, from a real launcher and a real host.
void recentPresence() {
    const bool preview=qApp->arguments().contains("--preview");
    const auto host=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),host);
    const auto friendKey=Saved::publicKey(secret),stranger=Saved::publicKey(QByteArray(32,'s'));
    auto contact=Saved::fromHost(Saved::hostInfo(host,true,QNetworkInterface::allAddresses()));
    check(!contact.routes.isEmpty(),"presence test requires a local private IPv4 adapter");
    contact.name="STUDIO-DESKTOP";
    auto other=contact;
    // Never existed. Its port follows from the key, like every saved route.
    other.key=Saved::publicKey(QByteArray(32,'o'));other.name="OFFICE-LAPTOP";
    for (int i=0;i<other.routes.size();i+=6) qToBigEndian(Saved::port(other.key),other.routes.data()+i+4);
    Saved::Device old;old.name="OLD-PC";
    check(Saved::save(old,false) && Saved::save(other,false) && Saved::save(contact,false),"presence contacts");
    int returned=0,ended=0;
    std::unique_ptr<Link> peer;
    auto listen=[&](const QByteArray &allowed) {
        peer=std::make_unique<Link>();
        QObject::connect(peer.get(),&Link::returning,peer.get(),[&](QByteArray key){if (key==friendKey) ++returned;});
        QObject::connect(peer.get(),&Link::finished,peer.get(),[&](QString){++ended;});
        peer->openSaved(Saved::port(host),Saved::seed(Saved::Identity::LocalHost),allowed,RelayAccess::Disabled);
    };
    listen(friendKey);
    styleApp();
    Home viewer;viewer.resize(1120,720);viewer.show();
    auto shows=[&](const char *word){return savedButton(viewer,contact.key)->property("statusText")==word;};
    auto others=[&](const char *word){return savedButton(viewer,other.key)->property("statusText")==word;};
    auto again=[&]{
        // A fresh answer is kept for five seconds.
        until(5100,[]{return false;});
        viewer.hide();viewer.show();
    };
    check(shows("Checking…"),"an unchecked computer had an answer");
    QElapsedTimer clock;clock.start();
    check(until(8000,[&]{return shows("Online");}),"a listening computer was not online");
    qInfo()<<"Online after"<<clock.elapsed()<<"ms";
    check(until(8000,[&]{return others("Offline");}),"a missing computer was not offline");
    qInfo()<<"Offline after"<<clock.elapsed()<<"ms";
    check(shows("Online") && savedButton(viewer,QByteArray())->property("savedKey")==contact.key,"wrong computer marked");
    if (preview) {
        for (bool dark:{false,true}) {
            named(viewer,"theme")->parentWidget()->findChildren<QPushButton *>("theme")[dark]->click();
            for (auto size:{QSize(1120,720),QSize(770,558)}) {
                viewer.resize(size);settle();
                const auto name=QString("presence-%1-%2").arg(dark?"dark":"light").arg(size.width());
                check(viewer.grab().save(name+".png"),"preview");
                named(viewer,"library","Computers")->click();settle();
                check(viewer.grab().save(name+"-computers.png"),"preview");
                named(viewer,"nav","Home")->click();settle();
            }
        }
        viewer.resize(1120,720);
    }
    again();again();
    check(!returned && !ended && shows("Online"),"a check disturbed the host");
    peer.reset();again();
    check(until(9000,[&]{return shows("Offline");}),"a closed computer stayed online");
    if (preview) check(viewer.grab().save("presence-offline.png"),"preview");
    listen(stranger);again();
    check(until(9000,[&]{return shows("No access");}),"removed access looked available");
    peer.reset();listen(friendKey);
    // History and Computers are the same page. Only one of them looks.
    named(viewer,"library","History")->click();
    until(5100,[]{return false;});
    check(shows("No access"),"checked while nothing was shown");
    named(viewer,"library","Computers")->click();
    check(until(9000,[&]{return shows("Online");}),"a returning computer stayed offline");
    named(viewer,"nav","Home")->click();
    // Click in the middle of a check, with both using the same identity.
    again();
    savedButton(viewer,contact.key)->click();
    check(until(8000,[&]{return returned==1;}),"a check got in the way of a connection");
    peer.reset();
    check(Saved::remove(contact,false) && Saved::remove(other,false) && Saved::remove(old,false),"presence cleanup");
    qInfo()<<"Online, offline and removed computers were told apart without disturbing the host";
}
// Opt-in, over a relay with direct UDP off. Fresh identities and no session.
void presenceOverRelay() {
    check(qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL") || qgetenv("FLUXDESK_PUBLIC_RELAYS")=="1",
          "supply a private relay or set FLUXDESK_PUBLIC_RELAYS=1");
    qputenv("FLUXDESK_RELAY_ONLY","1");
    const auto relays=qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL")?RelayAccess::Configured:RelayAccess::Automatic;
    const auto random=[]{
        QByteArray value(32,0);
        for (auto &c:value) c=char(QRandomGenerator::system()->generate());
        return value;
    };
    const auto seed=random(),host=Saved::publicKey(seed),viewer=Saved::viewerSecret(random(),host);
    const std::atomic<quint8> go{0};
    auto ask=[&](Link::Answer expected,const char *why) {
        std::atomic<int> answer=-1;
        QElapsedTimer clock;clock.start();
        QThreadPool pool;
        pool.start([&]{answer=int(Link::askSaved(viewer,host,relays,go));});
        check(until(12000,[&]{return answer>=0;}),"a relay check did not end");
        qInfo()<<why<<answer.load()<<"after"<<clock.elapsed()<<"ms";
        return answer==int(expected);
    };
    Link peer;
    peer.openSaved(Saved::port(host),seed,Saved::publicKey(viewer),relays);
    until(4000,[]{return false;}); // Give the host time to reach its relay.
    for (int i=0;i<3;++i) check(ask(Link::Answer::Ready,"Listening"),"a listening computer looked closed over a relay");
    peer.stop();
    check(ask(Link::Answer::None,"Closed"),"a closed computer answered over a relay");
}
void savedPath() {
    qunsetenv("FLUXDESK_RELAY_URL");qunsetenv("FLUXDESK_RELAY_ONLY");qunsetenv("FLUXDESK_PUBLIC_RELAYS");
    const auto secret=[]{
        QByteArray value(32,0);
        for (auto &c:value) c=char(QRandomGenerator::system()->generate());
        return value;
    };
    const auto hostKey=secret(),hostId=Saved::publicKey(hostKey);
    const auto viewer=Saved::viewerSecret(secret(),hostId);
    const auto contact=Saved::fromHost(Saved::hostInfo(hostId,false,QNetworkInterface::allAddresses()));
    check(!contact.routes.isEmpty(),"saved-path requires a local private IPv4 adapter");
    Config initial;
    initial.screens.append({"generated","test",{},{1280,720}});
    initial.options.tools=Files|Clipboard;
    auto grant=Saved::fromViewer(Saved::viewerInfo(viewer,"test"),"test",false,initial);
    check(Saved::save(grant,true),"could not save test device");
    struct Pattern final : Capture {
        QImage frame{1280,720,QImage::Format_RGB32};
        Pattern() {
            for (int y=0;y<frame.height();++y) for (int x=0;x<frame.width();++x)
                frame.setPixel(x,y,qRgb(x&255,y&255,(x+y)&255));
        }
        bool acquire(int) override {return true;}
        QImage pixels() override {return frame;}
        void release() override {}
    } pattern;
    initial.mode=Mode::Weave;
    const auto original=Encoder(pattern.frame.size(),initial).encode(pattern).data.size();
    Link host([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>();},
              {},[](const flux::Display &,Input){}),client;
    Collaboration sender(&client,false),receiver(&host,true);
    auto *upload=sender.findChild<FileTransfer *>("files"),*download=receiver.findChild<FileTransfer *>("files");
    QEventLoop loop;
    bool authenticated=false,sharp=false,permitted=false,received=false,revoked=false;
    const auto sample=sampleFile(8*1024*1024+13);
    QElapsedTimer elapsed;
    QObject::connect(&host,&Link::returning,&loop,[&](QByteArray peer){
        for (auto saved:Saved::devices(true)) {
            Config restored;
            if (saved.key!=peer || saved.local || !saved.restore(restored,initial.screens)) continue;
            authenticated=true;restored.mode=Mode::Weave;
            host.acceptSaved(restored);return;
        }
    });
    QObject::connect(&client,&Link::frame,&loop,[&](int i,Picture frame){
        qInfo()<<"Saved QUIC opening bytes, plain / received"<<original<<frame.bytes;
        sharp=frame.image()==pattern.frame && frame.sequence==1 && frame.bytes<original;
        client.presented(i,frame.sequence);
        if (revoked) loop.quit();
    });
    QObject::connect(&client,&Link::toolsChanged,&loop,[&](int flags){
        if (!flags) {revoked=true;if (sharp) loop.quit();return;}
        elapsed.start();
        permitted=(flags&~int(Clipboard))==Files && upload->offerBytes("test.bin",sample);
    });
    QObject::connect(download,&FileTransfer::offered,&loop,[&]{download->acceptBytes(int(sample.size()));});
    QObject::connect(download,&FileTransfer::receivedBytes,&loop,[&](QByteArray data){
        qInfo()<<"QUIC file, bytes / ms"<<data.size()<<elapsed.elapsed();
        received=data==sample;
    });
    QObject::connect(upload,&FileTransfer::complete,&loop,[&]{host.revokeTools();});
    for (auto *link:{&client,&host}) QObject::connect(link,&Link::finished,&loop,[&](QString why){
        if (!why.isEmpty()) qWarning()<<why;
        loop.quit();
    });
    QTimer::singleShot(12000,&loop,&QEventLoop::quit);
    host.openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Configured);
    QTimer::singleShot(100,&loop,[&]{client.openSaved(0,viewer,hostId+contact.routes,RelayAccess::Configured);});
    loop.exec();client.stop();host.stop();
    check(Saved::remove(grant,true) && authenticated && sharp && permitted && received && revoked,
          "saved QUIC first frame, file sharing or revocation failed");
    qInfo()<<"Saved device authenticated, first frame exact, Files restored alone, transfer and revocation passed";
}
// Model each direction as one FIFO. Independent timers for adjacent packets
// can fire out of order under load, unlike the reliable stream being tested.
class OrderedPipe {
    struct Packet {qint64 due;QByteArray data;};
    std::deque<Packet> queue;
    QTimer timer;
    QElapsedTimer &clock;
    void schedule() {
        if (!queue.empty()) timer.start(int(qMax<qint64>(0,queue.front().due-clock.elapsed())));
    }
public:
    OrderedPipe(QElapsedTimer &time,std::function<void(QByteArray)> deliver):clock(time) {
        timer.setSingleShot(true);
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer,&QTimer::timeout,&timer,[this,deliver]{
            while (!queue.empty() && queue.front().due<=clock.elapsed()) {
                auto packet=std::move(queue.front());queue.pop_front();
                deliver(std::move(packet.data));
            }
            schedule();
        });
    }
    void post(qint64 due,const QByteArray &data) {
        queue.push_back({due,data});
        if (queue.size()==1) schedule();
    }
};
void fileBlocks(bool slow) {
    // An ordered bottleneck, 512 kbps with an 80 ms feedback path. Inject
    // one additional two-second gap without disconnecting either endpoint.
    constexpr int block=FileWindow::chunk;
    const auto data=QByteArray(64*block,'A')+sampleFile(6*block+13);
    for (int mode:{0,1,2}) {
        const bool legacy=mode==0,corrupt=mode==2;
        if (slow && mode!=1) continue;
        Transfer tx,rx;
        tx.enableWindow();rx.enableWindow();
        QEventLoop loop;
        QElapsedTimer clock;clock.start();
        qint64 bytes=0,freeAt=0,peak=0,acked=0,sent=0;
        int packed=0,raw=0;
        QByteArray result;
        OrderedPipe forward(clock,[&](QByteArray msg){rx.receive(msg);});
        OrderedPipe reverse(clock,[&](QByteArray msg){
            if (msg[0]=='W') acked=qFromBigEndian<qint64>(msg.constData()+9);
            tx.receive(msg);
            if (!tx.busy() && !rx.busy()) loop.quit();
        });
        QObject::connect(&tx,&Transfer::send,&loop,[&](QByteArray msg){
            if (msg[0]=='C' || msg[0]=='D') {
                if (msg[0]=='C') {
                    ++packed;
                    if (corrupt && packed==2) msg.resize(10);
                } else ++raw;
                sent+=qMin<qint64>(block,data.size()-sent);
                peak=qMax(peak,sent-acked);
                bytes+=msg.size();
                if (slow) {
                    freeAt=qMax(freeAt,clock.elapsed())+(msg.size()+63)/64;
                    if (raw==2 && msg[0]=='D') freeAt+=2000;
                }
            }
            forward.post(freeAt,msg);
        });
        QObject::connect(&rx,&Transfer::send,&loop,[&](QByteArray msg){
            reverse.post(clock.elapsed()+(slow?80:0),msg);
        });
        QObject::connect(&rx,&Transfer::offered,&loop,[&]{rx.acceptBytes(int(data.size()));});
        QObject::connect(&rx,&Transfer::receivedBytes,&loop,[&](QByteArray b){result=b;});
        tx.advertiseFastFiles();
        if (!legacy) rx.advertiseFastFiles();
        check(tx.offerBytes("mixed.bin",data),"file test offer");
        QTimer::singleShot(12000,&loop,&QEventLoop::quit);
        loop.exec();
        check(!tx.busy() && !rx.busy() && peak<=FileWindow::maximum*block,"stalled or unbounded file");
        if (corrupt) check(packed>=2 && result.isEmpty(),"malformed compressed block accepted");
        else {
            check(result==data,"mixed file verification failed");
            if (legacy) check(!packed && raw==71,"older receiver got compressed data");
            else {
                check(packed==64 && raw==7 && bytes<data.size()/8,"file block compression selection");
                qInfo()<<"Mixed transfer, original / framed bytes / ms"<<data.size()<<bytes<<clock.elapsed();
            }
        }
    }
}
bool dropOn(QWidget *target,QMimeData *mime,Qt::DropActions actions=Qt::CopyAction,QPoint at={4,4}) {
    QDragEnterEvent enter(at,actions,mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(target,&enter);
    if (!enter.isAccepted()) return false;
    QDropEvent drop(at,actions,mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(target,&drop);
    return drop.isAccepted() && drop.dropAction()==Qt::CopyAction;
}
void fileDrops() {
    QTemporaryDir dir;
    const auto bytes=sampleFile(1024*1024+53);
    QFile local(dir.filePath("sample.bin"));
    check(local.open(QIODevice::WriteOnly) && local.write(bytes)==bytes.size(),"drop sample");
    local.close();
    Link one,two;
    Collaboration from(&one,false),to(&two,false);
    from.setWindowTitle("Session 1");to.setWindowTitle("Session 2");
    QWidget target;
    to.attachDropTarget(&target);target.show();
    QMimeData file;file.setUrls({QUrl::fromLocalFile(local.fileName())});
    check(!target.acceptDrops(),"drop target before permission");
    one.extendedTools();two.extendedTools();one.toolsChanged(Files);two.toolsChanged(Files);
    check(target.acceptDrops() && !dropOn(&target,&file,Qt::MoveAction),"move-only drag accepted");
    QMimeData web;web.setUrls({QUrl("https://example.org/sample.bin")});
    check(!dropOn(&target,&web),"external URL accepted");
    Transfer sender,receiver;
    sender.enableWindow();receiver.enableWindow();
    QByteArray result,request;
    QStringList offers;bool decline=false;
    QObject::connect(&sender,&Transfer::send,&from,[&](QByteArray data){one.toolReceived(char(Files)+data);});
    QObject::connect(&from,&Collaboration::outgoing,&sender,[&](QByteArray data){
        if (data[1]=='Q') request=data.mid(1);
        else sender.receive(data.mid(1));
    });
    QObject::connect(&receiver,&Transfer::send,&to,[&](QByteArray data){two.toolReceived(char(Files)+data);});
    QObject::connect(&to,&Collaboration::outgoing,&receiver,[&](QByteArray data){receiver.receive(data.mid(1));});
    QObject::connect(&receiver,&Transfer::offered,&receiver,[&]{
        offers.append(receiver.name());
        if (decline) receiver.cancel();else receiver.acceptBytes(int(bytes.size()));
    });
    QObject::connect(&receiver,&Transfer::receivedBytes,&receiver,[&](QByteArray data){result=data;});
    auto wait=[](auto ready,const char *message){
        QElapsedTimer timer;timer.start();
        while (!ready() && timer.elapsed()<4000) {QApplication::processEvents();QThread::msleep(2);}
        check(ready(),message);
    };
    check(dropOn(&target,&file),"drop should start");
    wait([&]{return result==bytes && to.fileAction().startsWith("Send");},"local drop failed");
    const auto second=dir.filePath("second.bin");
    check(QFile::copy(local.fileName(),second),"batch sample");
    QMimeData selection;selection.setUrls({QUrl::fromLocalFile(local.fileName()),QUrl::fromLocalFile(second)});
    offers.clear();
    check(dropOn(&target,&selection),"batch not accepted");
    wait([&]{return offers.size()==2 && to.fileAction().startsWith("Send");},"batch stalled");
    check(offers==QStringList{"sample.bin","second.bin"},"batch ordering");
    offers.clear();decline=true;
    check(dropOn(&target,&selection),"cancel batch start");
    wait([&]{return !offers.isEmpty() && to.fileAction().startsWith("Send");},"batch cancellation stalled");
    check(offers.size()==1,"decline should cancel remaining files");
    decline=false;result.clear();
    FileList owner(nullptr);
    QObject::connect(&owner,&FileList::send,&from,[&](QByteArray data){one.toolReceived(char(Files)+data);});
    owner.publish({local.fileName()});
    auto *list=from.findChild<FileList *>();
    auto *rows=list->findChildren<QListWidget *>().last();
    check(rows->count()==1,"missing shared item");
    std::unique_ptr<QMimeData> row(rows->model()->mimeData({rows->model()->index(0,0)}));
    check(row && !row->hasUrls() && dropOn(&target,row.get()) && request.size()==10,"session drop request");
    check(result.isEmpty() && !receiver.busy(),"drag bypassed source approval");
    check(sender.offer(local.fileName()),"source offer failed");
    wait([&]{return from.findChild<QMessageBox *>("forwardFile")!=nullptr;},"missing forward prompt");
    check(!receiver.busy(),"forward bypassed local consent");
    QString staged;
    QObject::connect(from.findChild<FileTransfer *>(),&FileTransfer::verifiedCopy,&from,
        [&](quint64,ForwardCopy copy){staged=copy->path();});
    from.findChild<QMessageBox *>("forwardFile")->button(QMessageBox::Yes)->click();
    wait([&]{return result==bytes && !staged.isEmpty() && !QFile::exists(staged);},"session forward or cleanup failed");
    one.toolReceived(char(Files)+QByteArray("L"));
    check(!dropOn(&target,row.get()),"withdrawn file accepted");
    two.toolsChanged(0);
    check(!target.acceptDrops() && !dropOn(&target,&file),"revoked drop");
    qInfo()<<"File drops verified across sessions with consent, cleanup and revocation";
}
QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray("<missing>");
}
void put(const QString &path,const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.write(data)==data.size(),"sample file");
}
// Drop on the viewer, as in a real session, and expect the files on the host
// with no window, prompt or click on either computer.
void automaticSave() {
    QTemporaryDir dir;
    const QDir from(dir.filePath("from")),to(dir.filePath("Downloads/FluxDesk"));
    const auto large=sampleFile(3*1024*1024+17);
    put(from.filePath("report.txt"),"first");
    put(from.filePath("large.bin"),large);
    put(from.filePath("empty.txt"),{});
    put(from.filePath("Photos/a.txt"),"alpha");
    put(from.filePath("Photos/Trip 2026/\u00e9t\u00e9.txt"),"nested");
    check(QDir().mkpath(from.filePath("Photos/Nothing here")),"sample folder");
    Link one,two;
    Collaboration viewer(&one,false),host(&two,true);
    host.setSaveFolder(to.path());viewer.setSaveFolder(dir.filePath("back"));
    QWidget screen,sharing;
    viewer.attachDropTarget(&screen);host.attachDropTarget(&sharing);
    bool window=false;
    auto look=[&]{window|=QApplication::activeModalWidget() || host.isVisible() || viewer.isVisible();};
    // Queued like the real transport, so both ends are ready for the first message.
    QObject::connect(&viewer,&Collaboration::outgoing,&host,[&](QByteArray b){look();two.toolReceived(b);},Qt::QueuedConnection);
    QObject::connect(&host,&Collaboration::outgoing,&viewer,[&](QByteArray b){look();one.toolReceived(b);},Qt::QueuedConnection);
    for (auto *link:{&one,&two}) {link->extendedTools();link->toolsChanged(Files);}
    const auto *ask=host.findChild<QCheckBox *>("askWhereToSave");
    check(ask && !ask->isChecked(),"files must save automatically by default");
    QString notice;
    QObject::connect(&host,&Collaboration::notice,&host,[&](QString text){notice=text;});
    auto drop=[&](QWidget &target,const QStringList &names){
        QMimeData mime;QList<QUrl> urls;
        for (const auto &name:names) urls.append(QUrl::fromLocalFile(from.filePath(name)));
        mime.setUrls(urls);
        check(dropOn(&target,&mime),"drop refused");
    };
    auto arrives=[&](const QDir &folder,const QString &name,const QByteArray &data,const char *message){
        check(until(8000,[&]{look();return contents(folder.filePath(name))==data;}),message);
    };
    drop(screen,{"report.txt"});
    arrives(to,"report.txt","first","dropped file was not saved");
    check(until(2000,[&]{return notice.contains("report.txt") && notice.startsWith("Saved");}),"host was not told where");
    // Never replace a file, and queue a second drop made during a transfer.
    put(from.filePath("report.txt"),"second");
    drop(screen,{"large.bin","Photos","empty.txt"});
    drop(screen,{"report.txt"});
    arrives(to,"report (1).txt","second","queued drop was lost");
    check(contents(to.filePath("report.txt"))=="first","existing file replaced");
    arrives(to,"large.bin",large,"large file");
    arrives(to,"empty.txt",{},"empty file");
    arrives(to,"Photos/a.txt","alpha","folder was not restored");
    arrives(to,"Photos/Trip 2026/\u00e9t\u00e9.txt","nested","nested file");
    check(QFileInfo(to.filePath("Photos/Nothing here")).isDir(),"empty subfolder");
    drop(screen,{"Photos"});
    arrives(to,"Photos (1)/a.txt","alpha","second copy of a folder");
    // The other direction uses the same path.
    drop(sharing,{"Photos","report.txt"});
    arrives(QDir(dir.filePath("back")),"report.txt","second","host drop was not saved on the viewer");
    check(contents(dir.filePath("back/Photos/a.txt"))=="alpha","host folder drop");
    check(until(2000,[&]{return to.entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot).size()==6;}),
          "temporary files left behind");
    check(!window,"a window opened during an automatic transfer");
    two.toolsChanged(0);one.toolsChanged(0);
    check(!screen.acceptDrops(),"drop still allowed after file sharing ended");
    qInfo()<<"Dropped files and folders saved automatically both ways, without windows or replaced files";
}
// A drop lands in the folder under the pointer on the other computer. Uses a
// real viewer window and a made-up desktop with folders at known positions.
void dropPlaces() {
    QTemporaryDir dir;
    const QDir from(dir.filePath("from")),saved(dir.filePath("saved"));
    const auto large=sampleFile(4*1024*1024+5);
    put(from.filePath("note.txt"),"note");
    put(from.filePath("large.bin"),large);
    put(from.filePath("Album/one.txt"),"one");
    for (auto name:{"Desktop","Projects"}) check(QDir().mkpath(dir.filePath(name)),"sample places");
    Link one,two;
    ViewingSession session(&one,"Direct",nullptr);
    Collaboration host(&two,true);
    host.setSaveFolder(saved.path());
    // The shared display does not start at the desktop's origin.
    Config cfg;cfg.toolsOffered=true;cfg.control=true;
    cfg.screens.append({"left","Left",{-1920,40,1920,1080},{1920,1080}});
    QPoint asked;
    std::atomic<int> slow{0};
    host.setFolderLookup([&](QPoint p){
        QThread::msleep(slow);asked=p;
        if (p.x()<-960) return dir.filePath("Desktop");
        return p.y()<580?dir.filePath("Projects"):p.y()<900?QString():dir.filePath("gone");
    });
    auto *viewer=session.findChild<Collaboration *>();
    if (!viewer) for (auto *w:QApplication::topLevelWidgets()) if (auto *c=qobject_cast<Collaboration *>(w);c && c!=&host) viewer=c;
    check(viewer,"viewer tools");
    QObject::connect(viewer,&Collaboration::outgoing,&host,[&](QByteArray b){two.toolReceived(b);},Qt::QueuedConnection);
    QObject::connect(&host,&Collaboration::outgoing,viewer,[&](QByteArray b){one.toolReceived(b);},Qt::QueuedConnection);
    QString said;
    QObject::connect(viewer,&Collaboration::notice,viewer,[&](QString text){said=text;});
    two.started(cfg,true);one.started(cfg,false);session.start(cfg,1);
    for (auto *link:{&two,&one}) {link->extendedTools();link->toolsChanged(Files);}
    auto *screen=session.windows().first();
    screen->resize(960,540);settle();
    auto *canvas=screen->findChild<QWidget *>("desktop");
    auto drop=[&](double x,double y,const QStringList &names){
        QMimeData mime;QList<QUrl> urls;
        for (const auto &name:names) urls.append(QUrl::fromLocalFile(from.filePath(name)));
        mime.setUrls(urls);
        // The picture is letterboxed in the window. Aim at the picture itself.
        const QSize fit=QSize(1920,1080).scaled(canvas->size(),Qt::KeepAspectRatio);
        QRect picture(QPoint(),fit);picture.moveCenter(canvas->rect().center());
        const auto at=canvas->mapTo(screen,picture.topLeft()+QPoint(int(fit.width()*x),int(fit.height()*y)));
        QDragEnterEvent enter(at,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(screen,&enter);
        QDropEvent event(at,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(screen,&event);
        check(enter.isAccepted() && event.isAccepted(),"drop refused");
    };
    auto arrives=[&](const QString &path,const QByteArray &data,const char *message){
        check(until(8000,[&]{return contents(dir.filePath(path))==data;}),message);
    };
    drop(0.25,0.5,{"note.txt"});
    arrives("Desktop/note.txt","note","file did not land on the desktop");
    check(qAbs(asked.x()+1440)<=6 && qAbs(asked.y()-580)<=6,"drop position was not mapped to the shared display");
    check(until(3000,[&]{return said.startsWith("Sent") && said.endsWith("to Desktop");}),"viewer was not told where it went");
    // Two drops in a row keep their own places, even with a slow file manager
    // and a large file ahead of the second one.
    slow=400;
    drop(0.25,0.5,{"large.bin","Album"});
    drop(0.75,0.2,{"note.txt"});
    arrives("Projects/note.txt","note","queued drop went to the wrong folder");
    arrives("Desktop/large.bin",large,"large file");
    arrives("Desktop/Album/one.txt","one","folder did not land on the desktop");
    slow=0;
    drop(0.75,0.65,{"note.txt"});
    arrives("saved/note.txt","note","no folder under the pointer");
    drop(0.75,0.95,{"note.txt"});
    arrives("saved/note (1).txt","note","folder that is gone");
    check(!QFile::exists(dir.filePath("gone")),"a missing folder was created");
    // Without control the viewer does not choose where files go.
    asked={};
    two.controlRevoked();
    drop(0.25,0.5,{"note.txt"});
    arrives("saved/note (2).txt","note","view-only drop");
    check(asked.isNull() && !QFile::exists(dir.filePath("Desktop/note (1).txt")),"view-only viewer chose a folder");
    for (auto name:{"Desktop","Projects","saved"})
        check(QDir(dir.filePath(name)).entryList({".fluxdesk*"},QDir::AllEntries|QDir::Hidden).isEmpty(),"temporary file left behind");
#ifdef Q_OS_WIN
    check(!(GetFileAttributesW(QDir::toNativeSeparators(dir.filePath("Desktop/note.txt")).toStdWString().c_str())&FILE_ATTRIBUTE_HIDDEN) &&
          !(GetFileAttributesW(QDir::toNativeSeparators(dir.filePath("Desktop/Album")).toStdWString().c_str())&FILE_ATTRIBUTE_HIDDEN),"saved file is hidden");
#endif
    two.toolsChanged(0);one.toolsChanged(0);
    qInfo()<<"Drops saved in the folder under the pointer, in order, with a safe fallback";
}
#ifdef Q_OS_WIN
HWND openExplorer(const QString &path) {
    const auto title=QFileInfo(path).fileName();
    QProcess::startDetached("explorer.exe",{QDir::toNativeSeparators(path)});
    HWND window=nullptr;
    check(until(15000,[&]{
        for (HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"CabinetWClass",nullptr));) {
            wchar_t text[400]{};GetWindowTextW(w,text,400);
            if (QString::fromWCharArray(text).contains(title)) window=w;
        }
        return window!=nullptr;
    }),"Explorer did not open");
    until(1500,[]{return false;});
    return window;
}
// Opt-in. Opens an Explorer window and asks what is under many points of it.
void realFolders() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QTemporaryDir dir(QDir::temp().filePath("FluxDrop-XXXXXX"));
    const auto home=QFileInfo(dir.path()).canonicalFilePath();
    for (auto name:{"Inner","Other"}) QDir(home).mkdir(name);
    put(home+"/file.txt","x");
    const HWND window=openExplorer(home);
    SetWindowPos(window,HWND_TOPMOST,120,120,1000,640,SWP_SHOWWINDOW);
    until(1500,[]{return false;});
    const auto desktop=QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    QHash<QString,int> seen;
    QElapsedTimer clock;clock.start();
    int points=0;
    qint64 slowest=0;
    auto look=[&](const char *where,QRect area,int step) {
        for (int y=area.top();y<area.bottom();y+=step) for (int x=area.left();x<area.right();x+=70) {
            QElapsedTimer one;one.start();
            const auto folder=folderAt({x,y});
            slowest=qMax(slowest,one.elapsed());++points;
            ++seen[where+(folder.startsWith(home)?"~"+folder.mid(home.size()):folder)];
        }
    };
    look("window: ",{130,130,980,620},11);
    SetWindowPos(window,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    PostMessageW(window,WM_CLOSE,0,0);
    // An empty extra screen shows nothing but the desktop.
    {
        auto screen=createVirtualScreen(std::make_shared<std::atomic_bool>(false));
        check(bool(screen.lease),"no empty desktop to test");
        until(2500,[]{return false;});
        look("desktop: ",screen.display.bounds.adjusted(200,200,-200,-200),300);
    }
    qInfo()<<points<<"points, average"<<clock.elapsed()/qMax(1,points)<<"ms, slowest"<<slowest<<"ms";
    for (auto it=seen.cbegin();it!=seen.cend();++it) qInfo().noquote()<<"  "<<it.value()<<"x"<<it.key();
    check(seen.value("window: ~") && seen.value("window: ~/Inner") && seen.value("window: ~/Other"),"open folder or folder icon not found");
    check(seen.value("desktop: "+desktop),"desktop not recognized");
    qInfo()<<"Open folder, folder icons and desktop recognized";
}
#endif
void folderArchives() {
    QTemporaryDir dir;
    put(dir.filePath("in/Box/one/two.txt"),"data");
    const auto good=packFolder(dir.filePath("in/Box")).zip;
    const auto out=dir.filePath("out");QDir().mkpath(out);
    auto unpack=[&](QByteArray zip,const QString &name="Box"){
        QBuffer buffer(&zip);buffer.open(QIODevice::ReadOnly);
        return unpackFolder(buffer,out,name);
    };
    const auto path=unpack(good);
    check(path==QDir(out).filePath("Box") && contents(path+"/one/two.txt")=="data","folder round trip");
    const QByteArray entry="one/two.txt";
    check(good.contains(entry),"archive entry");
    // Same length replacements keep every other field of the archive valid.
    for (const QByteArray &bad:{QByteArray("../../a.txt"),QByteArray("/ne/two.txt"),QByteArray("one//wo.txt"),
                                QByteArray("C:/two2.txt"),QByteArray("one\\two.txt"),QByteArray("one/nul.txt"),
                                QByteArray("one/two.tx."),QByteArray("one/t\0o.txt",11)}) {
        auto zip=good;zip.replace(entry,bad);
        check(bad.size()==entry.size() && zip!=good,"unsafe path sample");
        check(unpack(zip).isEmpty(),"unsafe archive path accepted");
    }
    for (const auto &name:{"..","a/b","","con"}) check(unpack(good,name).isEmpty(),"unsafe folder name accepted");
    check(unpack(good.left(good.size()/3)).isEmpty() && unpack({}).isEmpty() && unpack("not an archive").isEmpty(),
          "damaged archive accepted");
    check(QDir(out).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot)==QStringList{"Box"} &&
          !QFile::exists(dir.filePath("a.txt")),"refused archive left files behind");
    // A peer without folder support still gets an ordinary ZIP file.
    for (bool modern:{false,true}) {
        Transfer sender,receiver;sender.enableWindow();receiver.enableWindow();
        QObject::connect(&sender,&Transfer::send,&receiver,[&](QByteArray b){receiver.receive(b);});
        if (modern) QObject::connect(&receiver,&Transfer::send,&sender,[&](QByteArray b){sender.receive(b);});
        receiver.advertiseFastFiles();
        check(sender.offerFolder("Box.zip",good) && receiver.pending() &&
              receiver.name()==(modern?"Box":"Box.zip"),"folder offer for this peer");
    }
}
// Opt back in to the Save window, with print preview and partial files.
struct AskWhereToSave {
    AskWhereToSave() {QSettings().setValue("askWhereToSave",true);}
    ~AskWhereToSave() {QSettings().remove("askWhereToSave");}
};
void fileNavigation() {
    AskWhereToSave ask;
    Link link;
    ViewingSession session(&link,"Direct",nullptr);
    Config cfg;cfg.toolsOffered=true;cfg.control=true;
    cfg.screens.append({"test","test",{},{800,600}});
    link.started(cfg,false);
    session.start(cfg,1);
    auto *view=session.windows().first();
    auto *action=view->findChild<QPushButton *>("sendFile");
    check(action && !action->isEnabled(),"file button available before permission");
    link.extendedTools();link.toolsChanged(Chat|Files);
    check(view->acceptDrops() && action->isEnabled() && action->text().startsWith("Send file"),"missing file shortcut");
    QKeyEvent key(QEvent::KeyPress,Qt::Key_F,Qt::ControlModifier|Qt::AltModifier);
    QApplication::sendEvent(view,&key);
    auto *picker=qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    check(picker && picker->fileMode()==QFileDialog::ExistingFile,"shortcut did not open local picker");
    check(!picker->testOption(QFileDialog::DontUseNativeDialog) &&
          picker->acceptMode()==QFileDialog::AcceptOpen,"Send file disabled the system picker");
    for (auto location:{QStandardPaths::DocumentsLocation,QStandardPaths::DownloadLocation}) {
        const auto path=QStandardPaths::writableLocation(location);
        check(path.isEmpty() || picker->sidebarUrls().contains(QUrl::fromLocalFile(path)),
              "missing standard folder in offscreen picker");
    }
    auto *tools=qobject_cast<Collaboration *>(picker->parentWidget());
    auto *tabs=tools?tools->findChild<QTabWidget *>():nullptr;
    check(tabs && tabs->tabText(tabs->currentIndex())=="Files","shortcut opened wrong tab");
    picker->reject();tools->hide();
    auto *transfer=tools->findChild<FileTransfer *>("files");
    QByteArray offer="O12345678"+QByteArray(8,0)+"report.txt";
    link.toolReceived(char(Files)+offer);settle();
    auto incoming=[](){return qobject_cast<QFileDialog *>(QApplication::activeModalWidget());};
    QPointer<QFileDialog> save=incoming();
    check(transfer->pending() && save && save->acceptMode()==QFileDialog::AcceptSave &&
          QFileInfo(save->selectedFiles().value(0)).fileName()=="report.txt","missing direct Save As");
    save->reject();settle();
    check(!transfer->busy() && !tools->isVisible(),"cancel did not release the session");
    link.toolReceived(char(Files)+offer);settle();
    save=incoming();
    const auto ticket=transfer->ticket();
    link.toolReceived(char(Files)+QByteArray("X12345678"));settle();
    check(!save || !save->isVisible(),"stale destination dialog");
    link.toolReceived(char(Files)+offer);settle();
    check(transfer->pending() && ticket!=transfer->ticket(),"wire ID reused local consent");
    link.toolsChanged(0);settle();
    check(!transfer->busy() && !action->isEnabled() && !tools->isVisible(),"file revocation did not close tools");
    tools->sendFile();
    check(!QApplication::activeModalWidget() && !tools->isVisible(),"revoked file picker opened");
}
void directFileSave() {
    AskWhereToSave ask;
    QTemporaryDir dir;
    Link link;
    Collaboration host(&link,true);
    link.extendedTools();link.toolsChanged(Files);
    bool complete=false;
    Transfer sender;sender.enableWindow();
    QObject::connect(&sender,&Transfer::send,&host,[&](QByteArray b){host.deliver(char(Files)+b);});
    QObject::connect(&host,&Collaboration::outgoing,&sender,[&](QByteArray b){sender.receive(b.mid(1));});
    QEventLoop loop;
    QObject::connect(&sender,&Transfer::complete,&loop,[&](bool received){complete=!received;loop.quit();});
    const QByteArray data(5*1024*1024,'f');
    check(sender.offerBytes("example.bin",data),"offer failed");settle();
    auto *save=qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    check(save && save->acceptMode()==QFileDialog::AcceptSave,"missing host Save window");
    const auto target=dir.filePath("local.bin");
    save->setDirectory(dir.path());
    auto *edit=save->findChild<QLineEdit *>("fileNameEdit");
    check(edit,"save dialog filename field");
    edit->setText("local.bin");
    check(save->selectedFiles().value(0)==target,"save dialog destination");
    static_cast<QDialog *>(save)->accept();
    check(!host.isVisible() && !QApplication::activeModalWidget(),"windows left open after Save");
    int ticks=0;
    QTimer heartbeat;
    QObject::connect(&heartbeat,&QTimer::timeout,&loop,[&]{++ticks;});
    heartbeat.start(10);
    QTimer::singleShot(10000,&loop,&QEventLoop::quit);
    loop.exec();
    QFile result(target);
    check(complete && ticks>1 && result.open(QIODevice::ReadOnly) && result.readAll()==data,
          "file did not save correctly while processing UI events");
    // Worker completion and the peer's receipt are separate queued events.
    settle();
    host.sendFile();
    auto *picker=qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    check(picker && !picker->testOption(QFileDialog::DontUseNativeDialog),"host send picker missing");
    picker->reject();
    check(!host.isVisible(),"tools left open after cancelling file selection");
    host.sendFile();
    picker=qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    check(picker,"host picker did not reopen");
    picker->selectFile(target);
    static_cast<QDialog *>(picker)->accept();
    check(!host.isVisible(),"tools left open after sending");
}
void keyboardProfiles() {
    Config cfg;cfg.control=true;
    cfg.screens.append({"test","test",{},{800,600}});
    Viewer window(0,cfg);
    QList<int> codes;
    QObject::connect(&window,&Viewer::input,[&](Input e){
        if (e.action==Action::KeyDown || e.action==Action::KeyUp) codes.append(e.code);
    });
    auto press=[&](int code,Qt::KeyboardModifiers modifiers){
        QKeyEvent down(QEvent::KeyPress,code,modifiers);
        QKeyEvent up(QEvent::KeyRelease,code,Qt::NoModifier);
        QApplication::sendEvent(&window,&down);QApplication::sendEvent(&window,&up);
    };
    press(Qt::Key_Control,Qt::ControlModifier);
#ifdef Q_OS_MACOS
    window.setKeyboard(1);
#else
    window.setKeyboard(2);
#endif
    press(Qt::Key_Meta,Qt::MetaModifier);
    press(Qt::Key_7,Qt::KeypadModifier);
    const int keypad=keypadFlag|int(Qt::Key_7);
    check(codes==QList<int>{Qt::Key_Control,Qt::Key_Control,Qt::Key_Control,Qt::Key_Control,keypad,keypad},
          "shortcut mapping or numeric keypad release failed");
    window.revokeControl();press(Qt::Key_2,Qt::NoModifier);
    check(codes.size()==6,"keyboard accepted after control was revoked");
}
void internationalInput() {
    Config cfg;cfg.control=cfg.unicodeInput=true;
    cfg.screens.append({"test","test",{},{800,600}});
    Viewer window(0,cfg);
    QMenu menu;
    window.inputMenu(&menu);
    QList<int> codes;
    QObject::connect(&window,&Viewer::input,[&](Input e){if (e.action==Action::Text) codes.append(e.code);});
    QKeyEvent text(QEvent::KeyPress,Qt::Key_E,Qt::NoModifier,"é");
    QApplication::sendEvent(&window,&text);
    // A letter that an earlier version has no key for goes as text by itself.
    check(codes==QList<int>{0xe9} && menu.actions().first()->isCheckable(),"an accented letter was lost");
    codes.clear();
    menu.actions().first()->trigger();
    QApplication::sendEvent(&window,&text);
    QInputMethodEvent commit;
    commit.setCommitString("あ🌍");
    QApplication::sendEvent(&window,&commit);
    QKeyEvent shortcut(QEvent::KeyPress,Qt::Key_A,Qt::ControlModifier,"a");
    QApplication::sendEvent(&window,&shortcut);
    window.revokeControl();
    QApplication::sendEvent(&window,&text);
    check(codes==QList<int>{0xe9,0x3042,0x1f30d},"Unicode scalar, IME, shortcut or revocation failed");
}
void personalIdentity() {
    const auto lan=Invite{QHostAddress::LocalHost,43132,QByteArray(16,'p'),QByteArray(16,'k'),{}}.text();
    check(DeviceId::signIfEnabled(lan)==lan && !DeviceId::verify(lan).matches({}),"identity not opt-in");
    check(DeviceId::verify(lan+"#fd1.invalid").link.isEmpty(),"invalid signature accepted");
#ifdef _WIN32
    check(DeviceId::enable(true),"cannot protect local key");
    const auto id=DeviceId::local();
    check(DeviceId::valid(id) && !DeviceId::valid(id+"0"),"invalid ID length");
    const auto signedLink=DeviceId::signIfEnabled(lan);
    auto verified=DeviceId::verify(signedLink);
    check(verified.matches(id) && verified.link==lan && !DeviceId::verify(lan).matches(id),"wrong saved host");
    auto tampered=signedLink;
    tampered.replace("43132","43133");
    check(DeviceId::verify(tampered).link.isEmpty(),"changed endpoint accepted");
    auto modified=signedLink;
    modified.back()=modified.back()=='A'?'B':'A';
    check(DeviceId::verify(modified).link.isEmpty(),"changed signature accepted");
    check(DeviceId::enable(false) && DeviceId::signIfEnabled(lan)==lan && DeviceId::local()==id,"opt out");
    check(DeviceId::forget() && DeviceId::enable(true) && !verified.matches(DeviceId::local()),"rotation");
    QSettings().setValue("personalIdentity/key","broken");
    check(DeviceId::signIfEnabled(lan).isEmpty() && DeviceId::forget(),"silent downgrade on key loss");
#endif
}
void calendarEdits() {
    QUrl origin("https://team.example");
    QJsonArray times{1893456000,1893542400};
    auto file=Calendar::exportBookings(origin,12,times);
    auto read=[&](QByteArray input){return Calendar::readEdits(input,origin,12,times);};
    check(read(file)==times && Calendar::readEdits(file,origin,14,times).isEmpty(),"wrong ticket calendar");
    file.replace("DTSTART:20300101T000000Z","DTSTART:20300101T010000Z");
    check(read(file).isEmpty(),"invalid appointment length");
    file.replace("DTEND:20300101T003000Z","DTEND:20300101T013000Z");
    check(read(file)==QJsonArray{1893459600,1893542400},"edited appointment not imported");
    auto bad=file;
    check(read(bad.replace("SUMMARY:","RRULE:")).isEmpty(),"external recurrence accepted");
    check(read(file.replace("DTSTART:","DTSTART;TZID=X:")).isEmpty(),"unhandled timezone accepted");
}
void recordings(const QString &path) {
    using namespace RecordingIndex;
    auto writer=MovieFile::make(MovieFile::Kind::WAV);
    check(writer->start({path,{},true}) && writer->sound(QByteArray(128,0)) && writer->finish(1000),"sample wave");
    check(remember(path,"WAV") && entries().isEmpty(),"index must be opt-in");
    QSettings().setValue("indexRecordings",true);
    check(remember(path,"WAV") && remember(path,"WAV") && entries().size()==1,"index duplicate");
    auto row=entries().first().toObject();
    auto directory=QFileInfo(path).absolutePath();
    const auto archived=archive(row,directory);
    QFile copy(archived),original(path);
    check(copy.open(QIODevice::ReadOnly) && original.open(QIODevice::ReadOnly),"missing archive file");
    const auto contents=original.readAll();
    check(copy.readAll()==contents && archived.endsWith(
        QCryptographicHash::hash(contents,QCryptographicHash::Sha256).toHex()+".wav"),"archive verification");
    copy.close();original.close();
    check(archive(row,directory).isEmpty() && entries().size()==1,"archive overwritten or indexed for cleanup");
    const auto now=row["at"].toInteger()+86400;
    check(unchanged(row) && expired(entries(),0,now).isEmpty() && expired(entries(),1,now-1).isEmpty()
          && expired(entries(),1,now).size()==1,"retention boundary");
    row["keep"]=true;
    check(expired({row},1,now).isEmpty(),"protected recording");
    QFile replacement(path);check(replacement.open(QIODevice::WriteOnly) && replacement.write("replacement")==11,"replace");
    replacement.close();
    check(archive(row,directory).isEmpty() && QFile::exists(archived),"changed recording archived");
    check(expired(entries(),1,now).isEmpty() && !unchanged(row),"changed recording");
    check(save({}) && entries().isEmpty() && QFile::exists(path),"forget touched recording");
}
void syncConsent() {
    auto *clipboard=qApp->clipboard();
    clipboard->setText("existing");
    Link link;Collaboration tools(&link,true);
    QList<QByteArray> sent;
    QObject::connect(&tools,&Collaboration::outgoing,&tools,[&](QByteArray p){sent.append(p);});
    link.extendedTools();tools.openTools(Clipboard);
    auto *sync=tools.findChild<QCheckBox *>("syncClipboard");
    check(sync && !sync->isEnabled() && !sync->isChecked(),"legacy peer");
    auto receive=[&](QByteArray packet){tools.deliver(char(Clipboard)+QByteArray("\xff",1)+packet);};
    receive("?");
    check(sync->isEnabled() && sync->isChecked() && sent.contains(char(Clipboard)+QByteArray("\xff+",2)),
          "sync did not start on its own");
    sent.clear();clipboard->setText("one side");settle();
    receive("Tdenied");check(clipboard->text()=="one side" && sent.isEmpty(),"one-sided sync");
    receive("+");settle();check(sent.isEmpty(),"copied existing contents");
    clipboard->setText("new");settle();
    check(sent.size()==1 && sent.first().mid(1)==QByteArray("\xffTnew"),"missing automatic change");
    receive("Tinbound");settle();check(clipboard->text()=="inbound" && sent.size()==1,"clipboard loop");
    receive("-");receive("Tdenied");check(clipboard->text()=="inbound","peer withdrew");
    receive("+");clipboard->setText("queued");tools.openTools(0);settle();
    receive("Trevoked");check(clipboard->text()=="queued" && sent.size()==1 && !sync->isChecked(),"sync after revocation");
}
#ifdef Q_OS_WIN
// Opt-in. Adds and removes a real monitor on this computer with the installed
// driver, without sending its picture anywhere.
void realScreen() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto rates=[]{
        QStringList list;
        for (const auto &d:displays()) {
            DEVMODEW mode{};mode.dmSize=sizeof(mode);
            EnumDisplaySettingsW(d.id.toStdWString().c_str(),ENUM_CURRENT_SETTINGS,&mode);
            list.append(QString("%1 %2x%3 at %4 Hz").arg(d.id).arg(mode.dmPelsWidth).arg(mode.dmPelsHeight).arg(mode.dmDisplayFrequency));
        }
        return list;
    };
    const auto original=displays();
    const auto before=rates();
    qInfo()<<"Screens"<<before;
    // Twice without a pause, as someone would who removes and adds a screen.
    for (int round=0;round<2;++round) {
        QElapsedTimer clock;clock.start();
        auto screen=createVirtualScreen(std::make_shared<std::atomic_bool>(false));
        qInfo()<<"Virtual screen"<<screen.display.id<<screen.display.bounds<<screen.error<<clock.elapsed()<<"ms";
        check(screen.lease && screen.error.isEmpty(),"virtual screen was not added");
        check(displaysIntact(original,displays()) && displays().size()==original.size()+1,"another display changed");
        screen.display.virtualScreen=true;
        auto source=capture(screen.display,0,{});
        QImage frame;
        clock.restart();
        while (frame.isNull() && clock.elapsed()<8000) if (source->acquire(50)) {frame=source->pixels().copy();source->release();}
        check(frame.size()==screen.display.pixels,"no picture from the virtual screen");
        qInfo()<<"First picture"<<frame.size()<<clock.elapsed()<<"ms"<<rates();
    }
    check(until(10000,[&]{return displays().size()==original.size() && displaysIntact(original,displays()) && rates()==before;}),
          "original screens were not restored");
    qInfo()<<"Added, captured and removed twice. Original screens unchanged";
}
// Opt-in as well. Several at once, then one out of the middle.
void realScreens(int count) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto original=displays();
    struct Extra {
        VirtualScreen screen;
        std::unique_ptr<Capture> source;
        bool frame(int ms,QImage *copy=nullptr) {
            QElapsedTimer clock;clock.start();
            while (clock.elapsed()<ms) if (source->acquire(50)) {
                const auto image=source->pixels();
                if (copy) *copy=image.copy();
                source->release();
                return image.size()==screen.display.pixels;
            }
            return false;
        }
    };
    auto add=[]{
        QElapsedTimer clock;clock.start();
        Extra extra;
        extra.screen=createVirtualScreen(std::make_shared<std::atomic_bool>(false));
        qInfo()<<"Virtual screen"<<extra.screen.display.id<<extra.screen.display.bounds<<extra.screen.error<<clock.elapsed()<<"ms";
        check(extra.screen.lease && extra.screen.error.isEmpty(),"a virtual screen was not added");
        extra.screen.display.virtualScreen=true;
        extra.source=capture(extra.screen.display,0,{});
        return extra;
    };
    // Something to see, so that every capture has to deliver.
    auto paint=[](const QRect &area){
        auto window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP|WS_VISIBLE|SS_WHITERECT,
                                    area.x()+80,area.y()+80,200,200,nullptr,nullptr,nullptr,nullptr);
        ::UpdateWindow(window);
        return window;
    };
    std::vector<Extra> extras;
    for (int i=0;i<count;++i) {
        extras.push_back(add());
        check(displaysIntact(original,displays()) && displays().size()==original.size()+i+1,"another display changed");
        for (auto &e:extras) {
            auto window=paint(e.screen.display.bounds);
            check(e.frame(8000),"no picture from a virtual screen");
            DestroyWindow(window);
        }
    }
    auto middle=std::move(extras[size_t(count)/2]);
    const auto gone=middle.screen.display.bounds;
    extras.erase(extras.begin()+count/2);
    middle.source.reset();middle.screen={};
    QElapsedTimer clock;clock.start();
    auto where=[&](const Extra &e){
        for (const auto &d:displays()) if (d.hardwareId==e.screen.display.hardwareId) return d.bounds;
        return QRect();
    };
    auto closed=[&]{
        if (displays().size()!=original.size()+int(extras.size()) || !displaysIntact(original,displays())) return false;
        for (const auto &e:extras) {
            const auto before=e.screen.display.bounds;
            if (where(e)!=before.translated(before.x()>gone.x()?-gone.width():0,0)) return false;
        }
        return true;
    };
    const bool moved=until(15000,closed);
    for (const auto &d:displays()) qInfo()<<d.id<<d.bounds;
    check(moved,"the other screens did not move up");
    qInfo()<<"The gap closed after"<<clock.elapsed()<<"ms";
    for (auto &e:extras) {
        auto window=paint(where(e));
        QImage image;
        // The first picture after the change may still be from before it.
        check(until(8000,[&]{return e.frame(200,&image) && image.pixel(150,150)==0xffffffff;}),"a screen that moved shows the wrong place");
        DestroyWindow(window);
    }
    extras.push_back(add());
    extras.clear();
    check(until(15000,[&]{return displays().size()==original.size() && displaysIntact(original,displays());}),"original screens were not restored");
    qInfo()<<count<<"screens at once, one removed from the middle, one added again. Original screens unchanged";
}
#endif
// The complete recent-computer path, using two real launchers in separate
// processes and profiles. Pair once, disconnect, then reconnect repeatedly.
// View only, on this computer, with internet access turned off.
void say(const QString &line) {QTextStream(stdout)<<line<<Qt::endl;}
int reconnectHost(const QString &profile,const QString &folder) {
#ifdef Q_OS_WIN
    // The headless plugin leaves scaled desktops virtualized. Match the app.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
    QCoreApplication::setApplicationName(profile);
    QSettings().setValue("publicRelays",false);
    Home host;host.show();settle();
    named(host,"nav","Share")->click();settle();
    QLineEdit *invite=nullptr;
    for (auto *field:host.findChildren<QLineEdit *>()) if (field->accessibleName()=="Your private invitation") invite=field;
    host.findChild<QCheckBox *>("fileSharing")->setChecked(true);
    host.findChild<QCheckBox *>("allowControl")->setChecked(qApp->arguments().contains("--with-screen"));
    for (auto *b:host.findChildren<QPushButton *>("primary")) if (b->isVisible() && b->text()=="Show code") {b->click();break;}
    if (!until(12000,[&]{return !invite->text().isEmpty();})) return 3;
    // Ready before anyone can connect.
    const auto safe=QFileInfo(folder).canonicalFilePath();
#ifdef Q_OS_WIN
    // A folder open in Explorer in the middle of the shared screen.
    HWND explorer=nullptr;
    if (qApp->arguments().contains("--with-screen")) {
        const auto open=safe+"/Open-"+QFileInfo(safe).fileName();
        QDir().mkpath(open);
        explorer=openExplorer(open);
        const auto area=displays().first().bounds;
        SetWindowPos(explorer,HWND_TOPMOST,area.x()+area.width()/4,area.y()+area.height()/4,area.width()/2,area.height()/2,SWP_SHOWWINDOW);
        say("EXPLORER "+open);
    }
    const auto closeExplorer=qScopeGuard([&]{if (explorer) PostMessageW(explorer,WM_CLOSE,0,0);});
#endif
    // Never let a test file reach a real folder of this computer.
    auto lookup=[safe](QPoint point){
        const auto found=folderAt(point);
        return found.startsWith(safe+'/')?found:safe+"/Missed";
    };
    QDir().mkpath(safe+"/Missed");
    auto fence=[&]{
        for (auto *w:QApplication::topLevelWidgets()) if (auto *tools=qobject_cast<Collaboration *>(w)) {
            tools->setSaveFolder(folder);tools->setFolderLookup(lookup);
        }
    };
    fence();
    say("LINK "+invite->text());
    auto *always=host.findChild<QCheckBox *>("alwaysAllow");
    if (!until(20000,[&]{return !always->isHidden();})) return 4;
    always->setChecked(true);
    named(host,"primary","Allow")->click();
    auto *notice=host.findChild<QLabel *>("noticeText");
    QString last;
    until(60000,[&]{
        if (notice->text()!=last) {last=notice->text();say("NOTICE "+last);}
        // Nobody is at this computer. Any window here would strand a file.
        if (QApplication::activeModalWidget()) say("WINDOW "+QApplication::activeModalWidget()->windowTitle());
        fence();
        return false;
    });
    return 0;
}
int reconnectViewer(const QString &profile,const QString &link,const QString &folder) {
    QCoreApplication::setApplicationName(profile);
    QSettings().setValue("publicRelays",false);
    Home viewer;viewer.show();settle();
    auto screens=[]{
        QList<Viewer *> list;
        for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<Viewer *>(w)) if (v->isVisible()) list.append(v);
        return list;
    };
    auto *notice=viewer.findChild<QLabel *>("noticeText");
    for (auto *field:viewer.findChildren<QLineEdit *>()) if (field->accessibleName()=="Code from the other computer") field->setText(link);
    named(viewer,"primary","Connect")->click();
    if (!until(20000,[&]{return !screens().isEmpty();})) {say("FAIL first "+notice->text());return 3;}
    QTemporaryDir source;
    int visit=0;
    auto sendFiles=[&]{
        auto *screen=screens().first();
        const auto name=QString("visit%1").arg(++visit);
        const auto data=sampleFile(300000+visit);
        put(source.filePath(name+".bin"),data);
        put(source.filePath(name+"/inside/note.txt"),name.toUtf8());
        if (!until(5000,[&]{return screen->acceptDrops();})) return false;
        settle();
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(source.filePath(name)),QUrl::fromLocalFile(source.filePath(name+".bin"))});
        // With control, files go to the folder open in the middle of the screen.
        const auto into=qApp->arguments().contains("--with-screen")?folder+"/Open-"+QFileInfo(folder).fileName():folder;
        // Beside the names, where files that arrived earlier are listed.
        const QPoint at(screen->width()*7/10,screen->height()*7/10);
        return dropOn(screen,&mime,Qt::CopyAction,at) && until(8000,[&]{
            return contents(into+'/'+name+".bin")==data && contents(into+'/'+name+"/inside/note.txt")==name.toUtf8();
        });
    };
    if (!sendFiles()) {say("FAIL first files");return 7;}
    // Ask for a real extra monitor from the viewer. The host has nobody at it.
    auto addScreen=[&]{
        auto *add=screens().first()->findChild<QAction *>("virtualScreen");
        if (!until(8000,[&]{return add->isEnabled() && add->text().startsWith("Add");})) return false;
        QElapsedTimer clock;clock.start();
        add->trigger();
        if (!until(70000,[&]{return screens().size()==2;})) return false;
        say(QString("SCREEN added in %1 ms").arg(clock.elapsed()));
        auto stuck=[&](const char *step){
            say(QString("%1: \"%2\" enabled %3, windows %4, %5").arg(step,add->text()).arg(add->isEnabled()).arg(screens().size()).arg(notice->text()));
            return false;
        };
        if (!until(8000,[&]{return add->isEnabled() && add->text().startsWith("Remove");})) return stuck("not ready to remove");
        settle();add->trigger();
        return until(15000,[&]{return screens().size()==1 && add->isEnabled() && add->text().startsWith("Add");}) || stuck("not removed");
    };
    const bool extra=qApp->arguments().contains("--with-screen");
    if (extra) {
        if (!addScreen()) {say("FAIL virtual screen");return 9;}
        until(5000,[]{return false;}); // Hosts ignore requests within five seconds.
        if (!addScreen()) {say("FAIL second virtual screen");return 9;}
    }
    for (int pause:{1500,0,0,400,0,3000,0}) {
        for (auto *v:screens()) v->close();
        if (!until(5000,[&]{return screens().isEmpty() && !viewer.isHidden();})) {say("FAIL close");return 4;}
        if (pause) until(pause,[]{return false;});
        auto *recent=savedButton(viewer);
        if (!recent || recent->isHidden()) {say("FAIL no recent computer");return 5;}
        if (pause>=1500 && !until(12000,[&]{return recent->property("statusText")=="Online";})) {
            say("FAIL presence "+recent->property("statusText").toString());return 11;
        }
        QElapsedTimer clock;clock.start();
        recent->click();
        const bool ok=until(25000,[&]{return !screens().isEmpty() || (clock.elapsed()>50 && !notice->text().isEmpty());}) && !screens().isEmpty();
        say(QString("%1 after %2 ms pause: %3 ms %4").arg(ok?"OK":"FAIL").arg(pause).arg(clock.elapsed()).arg(ok?QString():notice->text()));
        if (!ok) return 6;
        if (!sendFiles()) {say("FAIL files after reconnecting");return 8;}
        if (extra && pause==1500 && !addScreen()) {say("FAIL virtual screen after reconnecting");return 10;}
    }
    return 0;
}
int reconnects() {
    QProcess host,viewer;
    QTemporaryDir received;
    QStringList base{"-platform","offscreen"};
    if (qApp->arguments().contains("--with-screen")) base<<"--with-screen";
    for (auto *p:{&host,&viewer}) p->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    // Real window system events, such as monitors coming and going.
    auto visible=base;
    if (qApp->arguments().contains("--visible-host")) visible=QStringList{"--visible-host"}+base.mid(2);
    host.start(QCoreApplication::applicationFilePath(),visible+QStringList{"--reconnect-host","ReconnectHost",received.path()});
    QByteArray link;
    while (link.isEmpty() && (host.canReadLine() || host.waitForReadyRead(20000)))
        while (host.canReadLine()) if (const auto line=host.readLine().trimmed();line.startsWith("LINK ")) link=line.mid(5);
    if (!link.isEmpty()) {
        viewer.start(QCoreApplication::applicationFilePath(),
                     base+QStringList{"--reconnect-viewer","ReconnectViewer",QString::fromLatin1(link),QFileInfo(received.path()).canonicalFilePath()});
        viewer.waitForFinished(170000);
    }
    const auto report=viewer.readAllStandardOutput();
    const bool ok=!link.isEmpty() && viewer.state()==QProcess::NotRunning &&
        viewer.exitStatus()==QProcess::NormalExit && !viewer.exitCode();
#ifdef Q_OS_WIN
    const auto title=("Open-"+QFileInfo(received.path()).fileName()).toStdWString();
    for (HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"CabinetWClass",nullptr));) {
        wchar_t text[400]{};GetWindowTextW(w,text,400);
        if (wcsstr(text,title.c_str())) PostMessageW(w,WM_CLOSE,0,0);
    }
#endif
    for (auto *p:{&viewer,&host}) if (p->state()!=QProcess::NotRunning) {p->kill();p->waitForFinished(5000);}
    qInfo().noquote()<<report;
    check(ok,"could not reconnect to a recent computer or save its files");
    check(!host.readAllStandardOutput().contains("WINDOW "),"a dropped file opened a window on the host");
    const bool placed=qApp->arguments().contains("--with-screen");
    const auto folder=QFileInfo(received.path()).canonicalFilePath();
    auto count=[](const QString &path){return QDir(path).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot).size();};
    check(count(placed?folder+"/Open-"+QFileInfo(folder).fileName():folder)==(placed?16:17) && !count(folder+"/Missed"),
          "files were saved in the wrong folder");
    return 0;
}
}
#ifdef Q_OS_MACOS
// Opt-in. Adds and removes real virtual screens on this Mac while display 1 is
// captured, as in a session, and sends no picture anywhere. On a Mac without a
// monitor a stand-in takes the place of the placeholder display of macOS.
// With --visible-host, a mark on display 1 must show there and nowhere else.
void realScreensMac(int rounds,int together) {
    if (!CGPreflightScreenCaptureAccess()) throw std::runtime_error("this program may not record the screen");
    const auto list=[](const QVector<Display> &displays){
        QStringList text;
        for (const auto &d:displays) text<<QString("%1 %2 %3x%4 at %5,%6").arg(d.id,d.hardwareId).arg(d.pixels.width())
            .arg(d.pixels.height()).arg(d.bounds.x()).arg(d.bounds.y());
        return text.join("; ");
    };
    const auto original=displays();
    check(!original.isEmpty(),"no display");
    qInfo().noquote()<<"Displays:"<<list(original);
    const auto first=original.first();
    const bool marked=QGuiApplication::platformName()=="cocoa";
    QWidget mark;
    if (marked) {
        mark.setWindowFlags(Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|Qt::Tool|Qt::WindowDoesNotAcceptFocus);
        mark.setAttribute(Qt::WA_ShowWithoutActivating);
        mark.setStyleSheet("background:#ff00ff");
        mark.setGeometry(first.bounds.x()+120,first.bounds.y()+120,240,240);
        mark.show();
    }
    // Where the mark is in a picture of a display of the same size.
    const auto magenta=[&](const QImage &image){
        const QPoint at(240*image.width()/first.bounds.width(),240*image.height()/first.bounds.height());
        const QColor c=image.pixelColor(at);
        return c.red()>200 && c.green()<70 && c.blue()>200;
    };
    std::mutex lock;
    std::string failure;
    QImage latest;
    std::atomic<bool> stop{false};
    std::atomic<int> frames{0};
    std::atomic<qint64> gap{0};
    auto main=capture(first,30,{});
    std::thread watcher([&]{
        try {
            auto last=micros();
            while (!stop) if (main->acquire(50)) {
                const auto image=main->pixels();
                if (image.size()!=first.pixels) throw std::runtime_error("the picture of display 1 changed size");
                const auto now=micros();
                gap=qMax<qint64>(gap.load(),now-last);last=now;
                if (++frames%10==1) {std::lock_guard guard(lock);latest=image.copy();}
                main->release();
            }
        } catch (const std::exception &e) {std::lock_guard guard(lock);failure=e.what();}
    });
    const auto finish=qScopeGuard([&]{stop=true;if (watcher.joinable()) watcher.join();});
    const auto ok=[&]{std::lock_guard guard(lock);return failure.empty();};
    const auto why=[&]{std::lock_guard guard(lock);return failure;};
    // Display 1 goes on showing itself, apart from a short break.
    const auto alive=[&](const char *when){
        const int seen=frames;
        if (!until(4000,[&]{return frames>seen+3 || !ok();}) || !ok())
            throw std::runtime_error(std::string("display 1 stopped ")+when+(ok()?"":": "+why()));
        if (!marked) return;
        // Frames of a still desktop may stop. The mark itself doesn't move.
        until(1500,[&]{std::lock_guard guard(lock);return !latest.isNull() && magenta(latest);});
        std::lock_guard guard(lock);
        if (latest.isNull() || !magenta(latest)) throw std::runtime_error(std::string("display 1 shows something else ")+when);
    };
    alive("at first");
    // Each virtual screen shows a square of its own color, with a corner that
    // changes, so that its capture has to deliver all the time. A capture
    // that shows another virtual screen has the wrong color. macOS may give a
    // new display the number of one that is still there after another went.
    struct Extra {VirtualScreen screen;std::unique_ptr<Capture> source;std::unique_ptr<QWidget> mark;QColor color;};
    const QList<QColor> colors{QColor("#ff2020"),QColor("#20ff20"),QColor("#2020ff"),QColor("#ffff20"),QColor("#20ffff")};
    int made=0;
    const auto look=[&](Extra &e,int ms){
        QImage image;
        until(ms,[&]{
            if (!e.source->acquire(0)) return false;
            if (e.source->pixels().size()==e.screen.display.pixels) image=e.source->pixels().copy();
            e.source->release();
            return !image.isNull();
        });
        return image;
    };
    const auto own=[&](std::vector<Extra> &extras,const char *when){
        if (!marked) return;
        for (auto &e:extras) {
            QColor seen;
            const bool right=until(4000,[&]{
                const auto image=look(e,1000);
                if (image.isNull()) return false;
                seen=image.pixelColor(420,420);
                return qAbs(seen.red()-e.color.red())<60 && qAbs(seen.green()-e.color.green())<60 && qAbs(seen.blue()-e.color.blue())<60;
            });
            if (!right) throw std::runtime_error(QString("virtual screen %1 shows %2, not its %3, %4").arg(e.screen.display.id,seen.name(),
                                                 e.color.name(),QString::fromUtf8(when)).toStdString());
        }
    };
    const auto units=[]{
        QStringList text;
        for (const auto &d:displays()) text<<QString("%1:%2").arg(d.id).arg(CGDisplayUnitNumber(macDisplay(d.id)));
        return text.join(" ");
    };
    const auto add=[&](int round){
        QElapsedTimer clock;clock.start();
        // Off the main thread, as in a session. A Mac app learns about new
        // displays only while its main thread handles events.
        auto making=QtConcurrent::run([]{return createVirtualScreen(std::make_shared<std::atomic_bool>(false));});
        until(60000,[&]{return making.isFinished();});
        Extra extra{making.result(),{},{},colors[made++%colors.size()]};
        qInfo().noquote()<<QString("Round %1: virtual screen %2 at %3,%4 in %5 ms%6").arg(round+1).arg(extra.screen.display.id)
            .arg(extra.screen.display.bounds.x()).arg(extra.screen.display.bounds.y()).arg(clock.elapsed())
            .arg(extra.screen.error.isEmpty()?QString():", "+extra.screen.error);
        check(extra.screen.lease && extra.screen.error.isEmpty(),"a virtual screen was not added");
        qInfo().noquote()<<"  Displays:"<<list(displays())<<"  units"<<units();
        extra.screen.display.virtualScreen=true;
        extra.source=capture(extra.screen.display,30,{});
        const auto frame=look(extra,8000);
        check(frame.size()==extra.screen.display.pixels,"no picture from the virtual screen");
        if (marked) check(!magenta(frame),"the virtual screen shows display 1");
        if (marked) {
            extra.mark=std::make_unique<QWidget>();
            auto *w=extra.mark.get();
            w->setWindowFlags(Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|Qt::Tool|Qt::WindowDoesNotAcceptFocus);
            w->setAttribute(Qt::WA_ShowWithoutActivating);
            w->setStyleSheet("background:"+extra.color.name());
            w->setGeometry(extra.screen.display.bounds.x()+300,extra.screen.display.bounds.y()+300,200,200);
            auto *corner=new QWidget(w);
            corner->setGeometry(0,0,50,50);
            corner->setStyleSheet("background:#000000");
            auto *timer=new QTimer(w);
            QObject::connect(timer,&QTimer::timeout,corner,[corner]{
                corner->setStyleSheet(corner->styleSheet().contains("#000000")?"background:#ffffff":"background:#000000");
            });
            timer->start(80);
            w->show();
        }
        return extra;
    };
    for (int round=0;round<rounds;++round) {
        gap=0;
        std::vector<Extra> extras;
        for (int n=0;n<together;++n) {
            extras.push_back(add(round));
            check(displaysIntact(original,displays()) && displays().size()==original.size()+n+1,"another display changed");
            alive("after a virtual screen came");
            own(extras,"after a virtual screen came");
        }
        qInfo().noquote()<<QString("  Longest break of display 1: %1 ms").arg(gap.load()/1000);
        if (together>1) {
            // One out of the middle and a new one, which may get the number
            // of one that stayed.
            extras.erase(extras.begin()+qsizetype(extras.size()/2));
            alive("after a virtual screen went");
            own(extras,"after one in the middle went");
            extras.push_back(add(round));
            alive("after a virtual screen came again");
            own(extras,"after a new one came in its place");
        }
        // Out of the middle first, as someone might close them.
        while (!extras.empty()) {
            extras.erase(extras.begin()+qsizetype(extras.size()/2));
            alive("after a virtual screen went");
            own(extras,"after a virtual screen went");
        }
        check(until(8000,[&]{return displays().size()==original.size();}),"a virtual screen stayed");
        check(displaysIntact(original,displays()),"display 1 changed after the virtual screens went");
        alive("after the last virtual screen went");
    }
    stop=true;watcher.join();
    check(ok(),"display 1 failed at the end");
    main.reset();
    // A stand-in goes a few seconds after the last capture, and then the
    // placeholder is back, under the id it had.
    const auto vendor=CGDisplayVendorNumber(macDisplay(first.id));
    QElapsedTimer clock;clock.start();
    check(until(20000,[&]{
        const auto now=displays();
        return now.size()==original.size() && displaysIntact(original,now) && CGDisplayVendorNumber(macDisplay(first.id))!=0x4644;
    }),"displays did not settle at the end");
    qInfo().noquote()<<QString("Displays settled %1 ms after the last capture: %2 (vendor %3 before, %4 now)").arg(clock.elapsed())
        .arg(list(displays())).arg(vendor).arg(CGDisplayVendorNumber(macDisplay(first.id)));
}
#endif
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    // Never touch the desktop clipboard or real user settings in this test.
    if (app.platformName()!="offscreen" && !app.arguments().contains("--visible-host")) return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_LINUX
    qputenv("XDG_DATA_HOME",temp.path().toUtf8());
#endif
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("LocalTest");
    try {
        const auto args=app.arguments();
        if (const auto i=args.indexOf("--reconnect-host");i>0) return reconnectHost(args.value(i+1),args.value(i+2));
        if (const auto i=args.indexOf("--reconnect-viewer");i>0) return reconnectViewer(args.value(i+1),args.value(i+2),args.value(i+3));
        if (args.contains("--reconnect")) return reconnects();
#ifdef Q_OS_WIN
        if (args.contains("--real-screen")) {realScreen();return 0;}
        if (const auto i=args.indexOf("--real-screens");i>0) {realScreens(qBound(2,args.value(i+1).toInt(),maxVirtualScreens));return 0;}
        if (args.contains("--real-folders")) {realFolders();return 0;}
#endif
#ifdef Q_OS_MACOS
        if (const auto i=args.indexOf("--real-screens");i>0) {
            realScreensMac(qBound(1,args.value(i+1).toInt(),5),qBound(1,args.value(i+2).toInt(),maxVirtualScreens));
            qInfo()<<"Virtual screens added, captured and removed";
            return 0;
        }
#endif
        if (app.arguments().contains("--presence")) {recentPresence();return 0;}
        if (app.arguments().contains("--presence-relay")) {presenceOverRelay();return 0;}
        if (app.arguments().contains("--virtual-screen")) {
            for (bool oldHost:{false,true}) virtualScreens(app.arguments().contains("--virtual-quic"),oldHost);
            return 0;
        }
        calendarEdits();personalIdentity();personalStaysPersonal();savedAccess();fileDrops();automaticSave();dropPlaces();folderArchives();fileNavigation();directFileSave();fileBlocks(false);
        inputOwnership();displayUsers();displayFocus();viewerScaling();
        keyboardProfiles();internationalInput();encoding();syncConsent();recordings(temp.filePath("sample.wav"));
        if (app.arguments().contains("--saved-path")) {savedPath();recentBackground();recentPresence();}
        if (app.arguments().contains("--slow-file")) fileBlocks(true);
    }
    catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
