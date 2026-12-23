#include "home.h"
#include <QAction>
#include <QAbstractButton>
#include <QEventLoop>
#include <QMenu>
#include <QPushButton>
#include <QApplication>
#include <QDebug>
#include <QKeyEvent>
#include <QTimer>
#include <QPainter>
#include <QScreen>
#include <QSurfaceFormat>
#include <QPointer>
using namespace flux;

struct Bars : Capture {
    QImage image{1280,720,QImage::Format_RGB32};
    Bars() {
        image.fill(QColor("#192338"));
        QPainter p(&image);
        const QColor colors[]={Qt::red,Qt::green,Qt::blue,Qt::white};
        for (int i=0;i<4;++i) p.fillRect(60+300*i,70,260,550,colors[i]);
    }
    bool acquire(int) override {return true;}
    void release() override {}
    QImage pixels() override {return image;}
};
bool checkControls(const QVector<QPointer<Viewer>> &views,bool preview) {
    QList<Viewer *> windows;
    for (auto &v:views) windows.append(v.data());
    auto *w=windows[0];
    QObject guard;
    auto sendKey=[](Viewer *v,int key,Qt::KeyboardModifiers mods=Qt::NoModifier) {
        QKeyEvent down(QEvent::KeyPress,key,mods);QApplication::sendEvent(v,&down);
        QKeyEvent up(QEvent::KeyRelease,key,mods);QApplication::sendEvent(v,&up);
    };
    int rates[4]={120,120,120,120};
    for (int i=0;i<4;++i) {
        auto *v=windows[i];
        QObject::connect(v,&Viewer::frameRate,&guard,[&,i](int fps){rates[i]=fps;});
        QObject::connect(v,&Viewer::layoutRequested,&guard,[&,v](Viewer::Layout layout,int target){
            Viewer::arrange(windows,v,layout,target);
        });
    }
    auto *cap=w->findChild<QAction *>("fps30");
    if (!cap) return false;
    cap->trigger();
    sendKey(w,Qt::Key_1,Qt::ControlModifier|Qt::AltModifier);
    if (rates[0]!=30 || rates[1] || rates[2] || rates[3] || windows[1]->isVisible()) {
        qCritical()<<"Rate or focus failed"<<rates[0]<<rates[1]<<rates[2]<<rates[3];return false;
    }
    w->showMinimized();QApplication::processEvents();
    if (rates[0]) {qCritical()<<"Minimize did not suspend";return false;}
    w->showNormal();QApplication::processEvents();
    if (rates[0]!=30) return false;
    w->resize(780,480);
    auto *canvas=w->findChild<QWidget *>("desktop");
    auto *actual=w->findChild<QAction *>("scale2");
    auto *pan=w->findChild<QAction *>("pan");
    if (!canvas || !actual || !pan) return false;
    actual->trigger();
    pan->trigger();
    int clicks=0;quint16 x=0;
    QObject::connect(w,&Viewer::input,&guard,[&](Input e){if (e.action==Action::Down) {++clicks;x=e.x;}});
    auto mouse=[&](QEvent::Type type,QPoint pos){
        auto btn=type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent e(type,pos,canvas->mapToGlobal(pos),btn,type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&e);
    };
    mouse(QEvent::MouseButtonPress,{100,100});
    mouse(QEvent::MouseMove,{900,120});
    mouse(QEvent::MouseButtonRelease,{900,120});
    if (clicks) return false;
    pan->trigger();
    mouse(QEvent::MouseButtonPress,{0,canvas->height()/2});
    mouse(QEvent::MouseButtonRelease,{0,canvas->height()/2});
    if (canvas->width()<1280/canvas->devicePixelRatioF() && (clicks!=1 || x!=0)) {
        qCritical()<<"Bad mapping after pan"<<clicks<<x;return false;
    }
    w->findChild<QAction *>("scale0")->trigger();
    auto *handle=w->findChild<QAbstractButton *>("sessionHandle");
    auto *menu=w->findChild<QFrame *>("sessionMenu");
    if (!handle || !menu || menu->isVisible() || canvas->geometry()!=w->rect() || handle->width()>30) {
        qCritical()<<"Missing compact controls or cropped video";return false;
    }
    auto wait=[](int ms) {
        QEventLoop wait;QTimer::singleShot(ms,&wait,&QEventLoop::quit);wait.exec();
    };
    auto hotkey=[&]{sendKey(w,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);};
    auto *sendFile=menu->findChild<QPushButton *>("sendFile");
    if (!sendFile || sendFile->isEnabled()) return false;
    int fileRequests=0;
    QObject::connect(w,&Viewer::fileRequested,&guard,[&]{++fileRequests;});
    w->setFileAction("Send file…");
    hotkey();sendFile->click();
    if (fileRequests!=1 || menu->isVisible()) return false;
    sendKey(w,Qt::Key_F,Qt::ControlModifier|Qt::AltModifier);
    if (fileRequests!=2) return false;
    QEnterEvent enter(QPointF(9,9),QPointF(17,17),handle->mapToGlobal(QPoint(9,9)));
    QApplication::processEvents();
    QApplication::sendEvent(handle,&enter);wait(280);
    if (!menu->isVisible()) {
        qCritical()<<"Hover did not show menu"<<w->isVisible()<<w->isMinimized()
                   <<QApplication::activePopupWidget()<<QApplication::mouseButtons();
        return false;
    }
    if (preview) w->grab().save("overlay.png");
    sendKey(w,Qt::Key_H);
    QApplication::processEvents();
    QEvent leave(QEvent::Leave);QApplication::sendEvent(handle,&leave);wait(400);
    if (menu->isVisible()) {qCritical()<<"Hover menu stayed open";return false;}
    handle->click();menu->findChild<QPushButton *>("hideHandle")->click();
    if (handle->isVisible() || menu->isVisible()) return false;
    hotkey();
    if (!handle->isVisible() || !menu->isVisible()) return false;
    int beforeMenu=clicks;
    mouse(QEvent::MouseButtonPress,canvas->rect().center());
    mouse(QEvent::MouseButtonRelease,canvas->rect().center());
    if (menu->isVisible() || clicks!=beforeMenu) {qCritical()<<"Menu click leaked to host";return false;}
    hotkey();menu->findChild<QPushButton *>("fullscreen")->click();QApplication::processEvents();
    if (!w->isFullScreen() || menu->isVisible() || canvas->geometry()!=w->rect()) return false;
    hotkey();sendKey(w,Qt::Key_Escape);
    if (!w->isFullScreen() || menu->isVisible()) return false;
    // Escape goes to the remote computer. Only F11 or the menu leaves.
    sendKey(w,Qt::Key_Escape);QApplication::processEvents();
    if (!w->isFullScreen()) {qCritical()<<"Escape left full screen";return false;}
    sendKey(w,Qt::Key_F11);QApplication::processEvents();
    if (w->isFullScreen()) return false;
    w->resize(340,224);hotkey();QApplication::processEvents();
    if (preview) w->grab().save("overlay-small.png");
    if (!w->rect().contains(menu->geometry())) return false;
    for (auto *b:menu->findChildren<QPushButton *>()) if (b->isVisible() &&
            (!menu->rect().contains(b->geometry()) || b->height()<22)) {
        qCritical()<<"Clipped control"<<b->objectName()<<b->geometry();return false;
    }
    sendKey(w,Qt::Key_Down);sendKey(w,Qt::Key_Right);QApplication::processEvents();
    auto *choices=menu->findChild<QMenu *>("displaysMenu");
    if (!choices || !choices->isVisible() || choices->actions().size()<6) return false;
    if (preview) choices->grab().save("display-options.png");
    choices->close();sendKey(w,Qt::Key_Escape);
    auto dragHandle=[&](QPoint target) {
        auto send=[&](QEvent::Type type,QPoint position) {
            QMouseEvent event(type,handle->mapFromGlobal(position),position,
                type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(handle,&event);
        };
        send(QEvent::MouseButtonPress,handle->mapToGlobal(handle->rect().center()));
        send(QEvent::MouseMove,w->mapToGlobal(target));send(QEvent::MouseButtonRelease,w->mapToGlobal(target));
    };
    dragHandle(w->rect().bottomRight()-QPoint(16,16));
    if (menu->isVisible() || handle->x()<w->width()/2 || !w->rect().contains(handle->geometry())) return false;
    hotkey();
    if (!menu->isVisible() || menu->geometry().intersects(handle->geometry()) || !w->rect().contains(menu->geometry())) return false;
    if (preview) w->grab().save("overlay-right.png");
    bool muted=false;
    QObject::connect(w,&Viewer::muted,&guard,[&](bool value){muted=value;w->setMuted(value);});
    auto *audio=menu->findChild<QPushButton *>("mute");
    audio->click();
    if (!muted || menu->isVisible() || !audio->text().startsWith("Unmute")) return false;
    hotkey();audio->click();
    if (muted || beforeMenu!=clicks) return false;
    dragHandle({16,16});
    w->resize(780,480);
    sendKey(w,Qt::Key_S,Qt::ControlModifier|Qt::AltModifier);
    auto *stats=w->findChild<QWidget *>("performance");
    if (!stats || !stats->isVisible()) return false;
    if (preview) {
        auto *chart=static_cast<Performance *>(stats);
        ViewSample sample;
        sample.route="Direct";sample.control=true;sample.resolution={1280,720};
        sample.rtt=6.4;sample.encode=1.3;sample.decode=0.8;sample.fps=30;sample.format="Weave RGB";
        sample.decoder="Weave";sample.pace=28;sample.mbps=9.2;sample.median=9600;
        for (int n=0;n<60;++n) {
            sample.p95=11200+n*3273%6500+((n==24 || n==25 || n==43)?8900:0);
            chart->record(sample);
        }
        w->grab().save("performance.png");
        w->resize(340,224);QApplication::processEvents();w->grab().save("compact.png");
    }
    int before=clicks;
    w->revokeControl();
    mouse(QEvent::MouseButtonPress,canvas->rect().center());
    if (clicks!=before || !w->windowTitle().contains("View only")) return false;
    sendKey(w,Qt::Key_0,Qt::ControlModifier|Qt::AltModifier);
    QApplication::processEvents();
    for (int i=0;i<4;++i) {
        if (!windows[i]->isVisible() || rates[i]!=(i ? 120 : 30)) return false;
        for (int j=0;j<i;++j) if (windows[i]->geometry().intersects(windows[j]->geometry())) {
            qCritical()<<"Overlapping windows"<<windows[i]->geometry()<<windows[j]->geometry();return false;
        }
    }
    auto *legacy=new Viewer(0,[] {
        Config c;c.screens.append({{}, {}, {}, {640,360}});return c;
    }());
    bool compatible=legacy->findChild<QPushButton *>("rate")==nullptr;
    delete legacy;
    Config audioSession;audioSession.screens.append({{}, {}, {}, {640,360}});
    audioSession.liveControls=audioSession.control=audioSession.hostMic=audioSession.viewerMic=audioSession.audio=true;
    Viewer mic(0,audioSession);
    mic.setAttribute(Qt::WA_ShowWithoutActivating);
    mic.resize(340,224);mic.show();wait(120);
    sendKey(&mic,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
    wait(60);
    auto *options=mic.findChild<QPushButton *>("microphones");
    auto *micBadge=mic.findChild<QPushButton *>("micBadge");
    if (!options || !options->isVisible() || micBadge->isVisible()) {
        qCritical()<<"Missing microphone controls or unexpected active indicator";return false;
    }
    if (preview) mic.grab().save("all-controls.png");
    for (auto *row:options->parentWidget()->findChildren<QPushButton *>())
        if (row->isVisible() && !options->parentWidget()->rect().contains(row->geometry())) return false;
    options->click();wait(250);
    auto *devices=options->findChild<QMenu *>("microphonesMenu");
    if (!devices || !devices->isVisible()) {qCritical()<<"Microphone menu failed to open";return false;}
    if (preview) devices->grab().save("mic-options.png");
    auto *send=devices->findChild<QAction *>("sendMicrophone");
    auto *listen=devices->findChild<QAction *>("micDefault");
    if (!send || send->isChecked() || !listen || listen->isChecked()) {
        qCritical()<<"Missing microphone permissions or unexpected opt-in";return false;
    }
    devices->close();sendKey(&mic,Qt::Key_Escape);
    mic.setMirrored(2);
    mic.setMicrophones({true,false,{}},false);
    bool stopped=false;
    QObject::connect(&mic,&Viewer::microphoneRequested,&guard,[&](MicSelection state){stopped=!state.send;});
    if (!micBadge->isVisible() || micBadge->geometry().intersects(mic.findChild<QPushButton *>("mirrorBadge")->geometry())) return false;
    micBadge->click();
    mic.setMicrophones({},true);
    if (!stopped || micBadge->isVisible() || options->isEnabled()) {
        qCritical()<<"Mic stop or revoke failed";return false;
    }
    mic.setMinimumSize(164,90);mic.resize(200,142);
    mic.setFileAction("Save file…");
    sendKey(&mic,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);wait(40);
    auto *compact=mic.findChild<QMenu *>("compactControls");
    if (!compact || !compact->isVisible() || compact->actions().size()<10 ||
        !compact->actions().at(2)->isEnabled() || compact->actions().at(2)->text()!="Save file…") {
        qCritical()<<"Tile controls missing";return false;
    }
    compact->close();
    qInfo()<<"Hover, shortcuts, input isolation, compact controls, full screen, focus, pan, stats and tiling"<<compatible;
    return compatible;
}
int main(int argc,char **argv) {
    QSurfaceFormat fmt;fmt.setVersion(3,2);fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setSwapInterval(0);QSurfaceFormat::setDefaultFormat(fmt);
    QApplication app(argc,argv); app.setQuitOnLastWindowClosed(false);
    // The four test windows are driven entirely by synthetic key events.
    // Do not turn physical keyboard activity into remote input or test data.
    struct SyntheticKeysOnly final : QObject {
        bool eventFilter(QObject *,QEvent *event) override {
            return event->spontaneous() && (event->type()==QEvent::KeyPress ||
                event->type()==QEvent::KeyRelease || event->type()==QEvent::InputMethod);
        }
    } keysOnly;
    app.installEventFilter(&keysOnly);
    styleApp();
    Config cfg; cfg.control=true;cfg.liveControls=true;cfg.audio=true;
    Bars bars;
    for(int i=0;i<4;++i) cfg.screens.append({"","",{},bars.image.size()});
    QVector<QPointer<Viewer>> views;
    int displayed=0,keys=0,ended=0,step=0;
    QList<Mode> modes{Mode::Weave,Mode::Exact,Mode::Motion,Mode::Studio};
    QTimer timer;
    auto next=[&]{
        if (step) {
            Viewer *w=views[step-1];
            auto shot=w->grab().toImage();
            auto middle=shot.pixelColor(shot.width()*3/8,shot.height()/2);
            if (middle.green()<180 || middle.blue()>90 || middle.red()>90) {
                shot.save("view-error.png");qCritical()<<"Bad render"<<middle; app.exit(2); return;
            }
            QKeyEvent down(QEvent::KeyPress,Qt::Key_H,Qt::NoModifier);
            QApplication::sendEvent(w,&down);
        }
        if (step==4) {
            timer.stop();
            bool controls=checkControls(views,app.arguments().contains("--preview"));
            for (auto &v:views) v->close();
            qInfo()<<"Rendered four windows. Frames"<<displayed<<"keys"<<keys<<"closed"<<ended;
            // One H for each window, and the Escape that stays in full screen.
            app.exit(controls && displayed==4 && keys==5 && ended==4 ? 0 : 3);return;
        }
        cfg.mode=modes[step];
        auto *w=new Viewer(step,cfg);
        w->setAttribute(Qt::WA_ShowWithoutActivating);
        views.append(w);
        QObject::connect(w,&Viewer::displayed,[&](quint32){++displayed;});
        QObject::connect(w,&Viewer::input,[&](Input e){if(e.action==Action::KeyDown) ++keys;});
        QObject::connect(w,&Viewer::ended,[&]{++ended;});
        Encoder enc(bars.image.size(),cfg);Decoder dec(bars.image.size());
        auto packet=enc.encode(bars);packet.sequence=1;
        auto pic=dec.decode(packet);
        w->resize(780,480);w->show();w->setPing(6.4);w->setTiming(9600,13400,28);w->receive(pic);
        qInfo()<<step<<enc.name()<<pic.decoder; ++step;
    };
    QObject::connect(&timer,&QTimer::timeout,&app,next);timer.start(500);
    return app.exec();
}
