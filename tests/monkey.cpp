#include "collaboration.h"
#include "design.h"
#include "home.h"
#include "link.h"
#include "saveddevices.h"
#include "sshwindow.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHash>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QPainter>
#include <QPlainTextEdit>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QStandardPaths>
#include <QTabBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

// Presses, types, drags and closes whatever is on the screen, while sessions
// begin and end at any moment. It passes when nothing crashes or hangs, best
// with a memory checker. It presses every button there is, so it only runs in
// a sandbox, see build-tools/work/crash/monkey.sh, and never on its own:
//   FLUX_MONKEY=1 FluxMonkey SEED SECONDS [session|viewer|host|ssh]
using namespace flux;
namespace {
QRandomGenerator *dice=nullptr;
bool chance(int percent) {return dice->bounded(100)<percent;}
template<class T> T one(const QList<T> &list) {return list[dice->bounded(int(list.size()))];}
std::atomic<qint64> beat{0};
int steps=0,rounds=0;

// A native dialog of macOS reports that it was cancelled when it is destroyed.
// Here every dialog does that which would be a native one there.
class LikeMac final : public QObject {
    QHash<QObject *,QByteArray> shown;
    bool eventFilter(QObject *o,QEvent *e) override {
        if (e->type()==QEvent::Show && (qobject_cast<QFileDialog *>(o) || qobject_cast<QMessageBox *>(o))) shown[o]=o->metaObject()->className();
        else if (e->type()==QEvent::Hide && shown.contains(o)) {
            // In a destructor it is already less than it was.
            if (shown.take(o)!=o->metaObject()->className()) QMetaObject::invokeMethod(o,"finished",Qt::DirectConnection,Q_ARG(int,0));
        }
        return false;
    }
};
// No browser, no mail program, no file manager.
class Nowhere final : public QObject {
    Q_OBJECT
public slots:
    void open(const QUrl &) {}
};
class Picture final : public Capture {
    QImage image;
    int n=0;
public:
    explicit Picture(QSize size):image(size,QImage::Format_RGB32) {image.fill(QColor(60,90,120));}
    bool acquire(int) override {return true;}
    QImage pixels() override {QPainter p(&image);p.fillRect((n*7)%qMax(1,image.width()-20),(n*3)%qMax(1,image.height()-20),18,14,QColor::fromHsv(n%360,200,220));++n;return image;}
    void release() override {}
};
QList<QWidget *> windows() {
    QList<QWidget *> list;
    for (auto *w:QApplication::topLevelWidgets()) if (w->isVisible()) list.append(w);
    return list;
}
void press(QWidget *w,QPointF at,Qt::MouseButton button=Qt::LeftButton) {
    const auto global=w->mapToGlobal(at);
    QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseMove,at,global,Qt::NoButton,Qt::NoButton,Qt::NoModifier));
    QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseButtonPress,at,global,button,button,Qt::NoModifier));
    QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseButtonRelease,at,global,button,Qt::NoButton,Qt::NoModifier));
}
void key(QWidget *w,int code,Qt::KeyboardModifiers with={},const QString &text={}) {
    QCoreApplication::postEvent(w,new QKeyEvent(QEvent::KeyPress,code,with,text));
    QCoreApplication::postEvent(w,new QKeyEvent(QEvent::KeyRelease,code,with,text));
}
QPointF somewhere(const QWidget *w) {return {qreal(dice->bounded(qMax(1,w->width()))),qreal(dice->bounded(qMax(1,w->height())))};}
// One thing that a person could do now.
void act() {
    ++steps;
    QWidget *top=QApplication::activePopupWidget();
    if (!top || chance(15)) if (auto *modal=QApplication::activeModalWidget()) top=modal;
    const auto all=windows();
    if (all.isEmpty()) return;
    if (!top || chance(12)) top=one(all);
    if (auto *menu=qobject_cast<QMenu *>(top)) {
        QList<QAction *> open;
        for (auto *a:menu->actions()) if (a->isEnabled() && a->isVisible() && !a->isSeparator()) open.append(a);
        if (open.isEmpty() || chance(15)) return key(menu,Qt::Key_Escape);
        auto *a=one(open);
        menu->setActiveAction(a);
        return press(menu,menu->actionGeometry(a).center());
    }
    const int what=dice->bounded(100);
    if (what<62) {
        QList<QWidget *> parts;
        for (auto *w:top->findChildren<QWidget *>()) if (w->isVisible() && w->isEnabled() && w->window()==top &&
            (qobject_cast<QAbstractButton *>(w) || qobject_cast<QComboBox *>(w) || qobject_cast<QLineEdit *>(w) || qobject_cast<QTabBar *>(w) ||
             qobject_cast<QAbstractItemView *>(w) || qobject_cast<QSlider *>(w) || qobject_cast<QPlainTextEdit *>(w))) parts.append(w);
        if (parts.isEmpty()) return press(top,somewhere(top));
        auto *w=one(parts);
        if (auto *tabs=qobject_cast<QTabBar *>(w);tabs && tabs->count()) return tabs->setCurrentIndex(dice->bounded(tabs->count()));
        if (qobject_cast<QLineEdit *>(w) || qobject_cast<QPlainTextEdit *>(w)) {
            w->setFocus();
            const auto text=one(QStringList{"127.0.0.1","hello","483920174","../../x",QString(3000,'z'),QString::fromUtf8("\u00e9\u4f60\U0001F600"),"0",""});
            for (const auto c:text.left(40)) key(w,0,{},c);
            if (chance(60)) key(w,Qt::Key_Return);
            return;
        }
        if (auto *box=qobject_cast<QComboBox *>(w);box && box->count() && chance(60)) {
            const int i=dice->bounded(box->count());
            box->setCurrentIndex(i);QMetaObject::invokeMethod(box,"activated",Qt::QueuedConnection,Q_ARG(int,i));
            return;
        }
        return press(w,w->rect().center());
    }
    if (what<74) {
        auto *focus=QApplication::focusWidget();
        const auto mods=one(QList<Qt::KeyboardModifiers>{{},{},{},Qt::ControlModifier,Qt::ShiftModifier,Qt::ControlModifier|Qt::ShiftModifier,Qt::AltModifier});
        return key(focus && chance(70)?focus:top,one(QList<int>{Qt::Key_Escape,Qt::Key_Return,Qt::Key_Tab,Qt::Key_Space,Qt::Key_Delete,Qt::Key_F11,Qt::Key_Down,
            Qt::Key_V,Qt::Key_C,Qt::Key_S,Qt::Key_W,Qt::Key_1,Qt::Key_Left,Qt::Key_F1}),mods,"a");
    }
    if (what<84) {
        const auto kids=top->findChildren<QWidget *>();
        auto *w=kids.isEmpty() || chance(30)?top:one(kids);
        if (!w->isVisible()) return;
        if (chance(30)) {
            const auto at=somewhere(w);
            QCoreApplication::postEvent(w,new QContextMenuEvent(QContextMenuEvent::Mouse,at.toPoint(),w->mapToGlobal(at).toPoint()));
            return;
        }
        // Down here and up somewhere else.
        const auto from=somewhere(w);
        QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseButtonPress,from,w->mapToGlobal(from),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier));
        for (int i=0;i<4;++i) {
            const QPointF to(dice->bounded(-300,900),dice->bounded(-300,700));
            QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseMove,to,w->mapToGlobal(to),Qt::NoButton,Qt::LeftButton,Qt::NoModifier));
            if (i==3) QCoreApplication::postEvent(w,new QMouseEvent(QEvent::MouseButtonRelease,to,w->mapToGlobal(to),Qt::LeftButton,Qt::NoButton,Qt::NoModifier));
        }
        return;
    }
    if (what<90) return top->resize(dice->bounded(200,1300),dice->bounded(150,850));
    if (what<93) return chance(50)?top->showFullScreen():top->showNormal();
    if (what<96) {
        auto *mime=new QMimeData;
        if (chance(50)) mime->setText(QString(dice->bounded(5000),'c'));
        else mime->setUrls({QUrl::fromLocalFile(QDir::home().filePath("sample.txt"))});
        return QApplication::clipboard()->setMimeData(mime);
    }
    QMetaObject::invokeMethod(top,"close",Qt::QueuedConnection);
}
QVector<flux::Display> screens() {
    QVector<flux::Display> list;
    for (int i=0,n=1+dice->bounded(3);i<n;++i) list.append({QString("d%1").arg(i),QString("Display %1").arg(i+1),{i*640,0,640,480},{640,480}});
    return list;
}
Config offer() {
    Config cfg;
    cfg.control=chance(75);cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;
    cfg.options.tools=quint8(chance(60)?255:dice->bounded(256));
    cfg.screens=screens();
    return cfg;
}
ScreenFactory adds() {
    return [](const CancelScreen &){
        static std::atomic<int> count{0};
        const int n=++count;
        if (n%4==0) return VirtualScreen::failed("Not now.",n%8==0);
        VirtualScreen v;v.display={QString("v%1").arg(n),"Virtual screen",{4000+n*700,0,640,480},{640,480}};
        v.lease=std::shared_ptr<void>(new int,[](void *p){delete static_cast<int *>(p);});
        return v;
    };
}
std::unique_ptr<Link> host() {
    std::unique_ptr<Link> l(new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Picture>(d.pixels);},{},[](const flux::Display &,Input){}));
    l->enableVirtualScreen(adds());
    auto *raw=l.get();
    QObject::connect(raw,&Link::virtualScreenRequested,raw,[raw]{raw->answerVirtualScreen(raw->thread() && chance(80));});
    return l;
}
// What the other side or the line does, at any moment.
void meddle(Link *h,Link *v,Collaboration *a,Collaboration *b) {
    switch (dice->bounded(9)) {
    case 0: if (h) h->revokeControl();break;
    case 1: if (h) h->revokeTools();break;
    case 2: if (h) h->revokeMicrophones();break;
    case 3: if (v) v->requestVirtualScreen();break;
    case 4: if (a) a->sendFile();break;
    case 5: if (b) b->sendFile();break;
    case 6: if (a) a->present();break;
    case 7: if (b) b->present();break;
    default: break;
    }
}
const auto spin=[](int ms,const std::function<bool()> &done){
    QElapsedTimer t;t.start();
    while (!done() && t.elapsed()<ms) {beat=micros();QCoreApplication::processEvents(QEventLoop::AllEvents,5);QThread::msleep(1);}
};
QByteArray secret() {QByteArray v(32,Qt::Uninitialized);for (auto &c:v) c=char(dice->generate());return v;}

// Both ends of a session, taken apart in the order that the app does it.
void session() {
    auto h=host(),v=std::make_unique<Link>();
    auto there=std::make_unique<Collaboration>(h.get(),true);
    there->setSaveFolder(QDir::home().filePath("there"));
    auto client=std::make_unique<ViewingSession>(v.get(),"Local",nullptr);
    bool live=false;
    QObject::connect(client.get(),&ViewingSession::input,client.get(),[c=client.get()](int id,Input e){c->deliver(id,e);});
    QObject::connect(h.get(),&Link::pending,h.get(),&Link::approve);
    QObject::connect(h.get(),&Link::invitation,v.get(),&Link::join);
    QObject::connect(v.get(),&Link::started,client.get(),[&](Config c){client->start(c,1);live=true;});
    Collaboration *here=nullptr;
    h->host(offer(),QHostAddress::LocalHost,0);
    spin(4000,[&]{return live;});
    if (!client->windows().isEmpty()) here=Collaboration::of(client->windows().first());
    const QPointer<Collaboration> a=here,b=there.get();
    const int length=chance(30)?dice->bounded(400):dice->bounded(9000);
    QElapsedTimer t;t.start();
    while (t.elapsed()<length) {
        act();
        if (chance(3)) meddle(h.get(),v.get(),a,b);
        spin(1+dice->bounded(25),[]{return false;});
    }
    // Any of them may be first to notice.
    switch (dice->bounded(5)) {
    case 0: v->stop();break;
    case 1: h->stop();break;
    case 2: h->leave();break;
    case 3: v->stop();spin(dice->bounded(200),[]{return false;});h->stop();break;
    default: break;
    }
    if (chance(50)) spin(dice->bounded(300),[]{return false;});
    if (chance(50)) {client.reset();v.reset();there.reset();h.reset();}
    else {there.reset();h.reset();client.reset();v.reset();}
}
// The launcher, with computers that come and go.
void viewer() {
    const auto hostKey=secret(),hostId=Saved::publicKey(hostKey);
    const auto mine=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),hostId);
    auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    contact.name="OFFICE";contact.local=true;contact.key=hostId;
    Saved::save(contact,false);
    auto cfg=offer();cfg.control=true;
    const auto grant=Saved::fromViewer(Saved::viewerInfo(mine,"monkey"),"monkey",true,cfg);
    if (chance(70)) QSettings().setValue("openSessions",QString(R"([{"key":"%1","privacy":%2,"windows":[{"x":30,"y":30,"w":500,"h":400,"shown":true,"full":false,"max":false,"extra":false,"pw":640,"ph":480},{"x":90,"y":90,"w":500,"h":400,"shown":true,"full":%2,"max":false,"extra":true,"pw":640,"ph":480}]}])")
        .arg(QString::fromLatin1(hostId.toBase64()),chance(50)?"true":"false"));
    auto home=std::make_unique<Home>();
    home->show();home->reopenSessions();
    std::unique_ptr<Link> h;
    std::unique_ptr<Collaboration> there;
    QElapsedTimer t,age;t.start();age.start();
    const int length=4000+dice->bounded(16000);
    while (t.elapsed()<length) {
        if (!h && chance(4)) {
            h=host();there=std::make_unique<Collaboration>(h.get(),true);there->setSaveFolder(QDir::home().filePath("there"));
            auto *l=h.get();
            QObject::connect(l,&Link::returning,l,[l,cfg]{if (chance(85)) l->acceptSaved(cfg);else l->stop();});
            l->openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Disabled);
            age.restart();
        }
        if (h && age.elapsed()>1500 && chance(1)) {if (chance(60)) h->stop();there.reset();h.reset();}
        act();
        if (h && chance(2)) meddle(h.get(),nullptr,nullptr,there.get());
        if (chance(1)) {
            const auto known=Saved::devices(false);
            if (!known.isEmpty()) {Launch request;request.saved=QString::fromLatin1(known.first().key.toHex().left(20));home->open(request);}
        }
        spin(1+dice->bounded(20),[]{return false;});
    }
    if (chance(50)) {there.reset();h.reset();}
    if (chance(30)) {QEvent quit(QEvent::Quit);QCoreApplication::sendEvent(qApp,&quit);}
    home.reset();
}
// The launcher as the one that is visited, on a real X server.
void hosting() {
    const auto hostId=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto seed=secret(),mine=Saved::viewerSecret(seed,hostId);
    const auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    Config shared;shared.control=chance(70);shared.options.tools=255;
    shared.screens=displays();
    if (shared.screens.isEmpty()) shared.screens=screens();
    Saved::save(Saved::fromViewer(Saved::viewerInfo(mine,"laptop"),"laptop",true,shared),true);
    auto home=std::make_unique<Home>();
    home->show();
    std::unique_ptr<Link> v;
    std::unique_ptr<ViewingSession> client;
    QElapsedTimer t,age;t.start();age.start();
    const int length=4000+dice->bounded(16000);
    while (t.elapsed()<length) {
        if (!v && chance(5)) {
            v=std::make_unique<Link>();client=std::make_unique<ViewingSession>(v.get(),"Local",nullptr);
            auto *c=client.get();
            QObject::connect(v.get(),&Link::started,c,[c](Config cfg){c->start(cfg,1);});
            v->openSaved(0,mine,hostId+contact.routes,RelayAccess::Disabled);
            age.restart();
        }
        if (v && age.elapsed()>2500 && chance(1)) {if (chance(50)) v->stop();client.reset();v.reset();}
        act();
        if (v && chance(2)) meddle(nullptr,v.get(),nullptr,nullptr);
        spin(1+dice->bounded(20),[]{return false;});
    }
    if (chance(50)) {client.reset();v.reset();}
    home.reset();
}
// A server that answers with anything at all, or not.
void ssh() {
    QTcpServer server;
    server.listen(QHostAddress::LocalHost);
    QObject::connect(&server,&QTcpServer::newConnection,&server,[&]{
        while (auto *s=server.nextPendingConnection()) {
            if (chance(70)) s->write("SSH-2.0-OpenSSH_9.9\r\n");
            QByteArray noise(dice->bounded(600),Qt::Uninitialized);for (auto &c:noise) c=char(dice->generate());
            if (chance(60)) s->write(noise);
            QTimer::singleShot(dice->bounded(3000),s,[s]{s->close();s->deleteLater();});
        }
    });
    SshHost to;to.name="Server";to.host="127.0.0.1";to.user="monkey";to.port=server.serverPort();
    SshWindow::open(to,nullptr,chance(50)?SshWindow::First::Files:SshWindow::First::Terminal);
    QElapsedTimer t;t.start();
    const int length=2000+dice->bounded(8000);
    while (t.elapsed()<length) {
        act();
        if (chance(1)) SshWindow::open(to,nullptr,chance(50)?SshWindow::First::Files:SshWindow::First::Terminal);
        spin(1+dice->bounded(20),[]{return false;});
    }
    for (auto *w:SshWindow::windows()) {if (chance(50)) w->close();else delete w;}
}
}
int main(int argc,char **argv) {
    if (qgetenv("FLUX_MONKEY")!="1") {fprintf(stderr,"This presses every button there is. See the top of tests/monkey.cpp.\n");return 77;}
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxMonkey");app.setApplicationVersion(FLUX_VERSION);
    const auto seed=app.arguments().value(1,"1").toUInt();
    const qint64 seconds=app.arguments().value(2,"60").toInt();
    const auto only=app.arguments().value(3);
    QRandomGenerator random(seed);dice=&random;
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir scratch;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,scratch.path());
    QDir().mkpath(QDir::home().filePath("there"));
    {QFile f(QDir::home().filePath("sample.txt"));if (f.open(QIODevice::WriteOnly)) f.write(QByteArray(200000,'x'));}
    Nowhere nowhere;
    for (const auto *scheme:{"http","https","file","mailto","ms-settings","x-apple.systempreferences"}) QDesktopServices::setUrlHandler(scheme,&nowhere,"open");
    LikeMac likeMac;app.installEventFilter(&likeMac);
    styleApp();
    // The window has stopped if nothing moves for this long.
    beat=micros();
    std::thread([]{
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (micros()-beat>45000000) {fprintf(stderr,"HANG after %d steps in round %d\n",steps,rounds);fflush(stderr);std::abort();}
        }
    }).detach();
    QTimer pulse;QObject::connect(&pulse,&QTimer::timeout,&pulse,[]{beat=micros();});pulse.start(200);
    // Menus and dialogs with a loop of their own go on being used.
    QTimer inside;QObject::connect(&inside,&QTimer::timeout,&inside,[]{if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) act();});
    inside.start(120);
    // Inside of the loop that the app has, so that questions are one level above it.
    QTimer::singleShot(0,&app,[&]{
        QElapsedTimer t;t.start();
        while (t.elapsed()<seconds*1000) {
            ++rounds;
            const int which=only.isEmpty()?dice->bounded(10):only=="session"?0:only=="viewer"?5:only=="host"?7:9;
            printf("round %d %s at step %d\n",rounds,which<5?"session":which<7?"viewer":which<9?"host":"ssh",steps);fflush(stdout);
            if (which<5) session();else if (which<7) viewer();else if (which<9) hosting();else ssh();
            for (auto *w:QApplication::topLevelWidgets()) if (!w->parent()) w->close();
            spin(100,[]{return false;});
            Saved::remove(Saved::devices(true).value(0),true);Saved::remove(Saved::devices(false).value(0),false);
            QSettings().clear();
        }
        printf("The monkey pressed %d times in %d rounds with seed %u, and nothing broke.\n",steps,rounds,seed);fflush(stdout);
        std::_Exit(0);
    });
    for (;;) app.exec(); // Whatever quits the app only ends a round.
}
#include "monkey.moc"
