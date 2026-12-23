// Opt-in integration test: two launchers connect like two people would. Never
// injects input. It stays on the loopback adapter and pastes the link, or with
// --code types the code that the other launcher shows, on this network.
#include "home.h"
#include "code.h"
#include <QApplication>
#include <QRegularExpression>
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSettings>
#include <QKeyEvent>
#include <QStackedWidget>
#include <QDebug>

using namespace flux;
// A second, entirely synthetic desktop exercises simultaneous connections.
struct Pattern final : Capture {
    QImage image{480,270,QImage::Format_RGB32};
    int frame=0;
    Pattern() {image.fill(QColor("#124cca"));}
    bool acquire(int) override {image.setPixel(2,2,qRgb(++frame%256,45,56));return true;}
    void release() override {}
    QImage pixels() override {return image;}
};
// An entry for one session, such as "Session 2 · Local network", not "Session tools".
bool isSession(const QAction *a) {
    static const QRegularExpression entry("^Session \\d");
    return entry.match(a->text()).hasMatch();
}
QMenu *sessionList(Viewer *v) {
    auto *panel=v->findChild<QFrame *>("sessionMenu");
    if (!panel->isVisible()) {
        QKeyEvent key(QEvent::KeyPress,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
        QApplication::sendEvent(v,&key);
    }
    panel->findChild<QPushButton *>("sessions")->click();
    return panel->findChild<QMenu *>("sessionsMenu");
}
void choose(QMenu *list,QAction *action) {
    list->setActiveAction(action);
    QKeyEvent key(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
    QApplication::sendEvent(list,&key);
}
QPushButton *findButton(QWidget &page,QString text) {
    for (auto b:page.findChildren<QPushButton *>()) if (b->isVisible() && b->objectName()!="nav" && b->text()==text) return b;
    return nullptr;
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxSessionCheck");
    QSslSocket::setActiveBackend("openssl");
    styleApp();
    // An earlier run may have left its choice.
    QSettings().remove("shareControl");
    Home host,client;
    const bool preview=app.arguments().contains("--preview");
    if (app.arguments().contains("--small")) {host.resize(host.minimumSize());client.resize(client.minimumSize());}
    host.show();host.showPage(2);
    auto *resolution=host.findChild<QComboBox *>("resolution");
    if (!resolution) return 2;
    resolution->setCurrentIndex(resolution->findData(app.arguments().contains("--720") ? 720 : 0));
    auto mode=app.arguments().contains("--motion") ? "Smooth" : app.arguments().contains("--studio") ? "Fine detail" : "Balanced";
    const bool typed=app.arguments().contains("--code");
    bool chosen=false;
    for (auto b:host.findChildren<QPushButton *>("choice")) if(b->accessibleName()==mode && b->isEnabled()) {
        b->click();chosen=b->isChecked();
    }
    if (!chosen) return 7;
    host.showPage(1);
    auto address=host.findChild<QComboBox *>("connection");
    if (typed) address->setCurrentIndex(address->findData("local"));
    else {address->addItem("Loopback","127.0.0.1");address->setCurrentIndex(address->count()-1);}
    if (app.arguments().contains("--watch")) for (auto *b:host.findChildren<QPushButton *>("segment")) if (b->text()=="Only watch" && b->isVisible()) b->click();
    auto start=findButton(host,"Show code");
    if (!start) return 2;
    start->setEnabled(true);start->click();
    QTimer poll;
    int phase=0,frames=0;QElapsedTimer live;bool once=false;
    QPointer<Viewer> window,second;
    Link otherHost([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>();});
    int otherFrames=0,baseline=0;
    QObject::connect(&otherHost,&Link::pending,&otherHost,&Link::approve);
    QObject::connect(&otherHost,&Link::invitation,&client,[&](const QString &invite){
        for (auto *input:client.findChildren<QLineEdit *>("embedded")) if (input->isVisible()) input->setText(invite);
        findButton(client,"Connect")->click();
    });
    QObject::connect(&poll,&QTimer::timeout,&app,[&]{
        if (phase==0) {
            auto *code=host.findChild<QLabel *>("bigCode");
            QLineEdit *link=nullptr;
            for (auto *text:host.findChildren<QLineEdit *>()) if (text->accessibleName()=="Your private invitation") link=text;
            if (!code || !link) {app.exit(8);return;}
            const auto digits=Code::digits(code->text());
            if (!code->isVisible() || !Code::valid(digits)) {app.exit(9);return;}
            // The code is there at once. The link behind it follows, out of sight.
            if (link->text().isEmpty()) return;
            if (link->isVisible() || link->echoMode()!=QLineEdit::Password) {app.exit(10);return;}
            if (preview) {
                // Never persist a real code, even a local one.
                const auto value=code->text();code->setText("4821 0937 5516");
                host.grab().save("waiting.png");code->setText(value);
            }
            client.show();client.showPage(0);
            for (auto *input:client.findChildren<QLineEdit *>("embedded")) if (input->isVisible()) input->setText(typed?Code::grouped(digits):link->text());
            findButton(client,"Connect")->click();
            ++phase;
        } else if (phase==1) {
            if (preview && !once) {once=true;client.grab().save("connecting.png");}
            if (auto allow=findButton(host,"Allow")) {
                if (typed) {
                    // Both people have to see the same number.
                    const auto here=host.findChild<QLabel *>("code")->text(),there=client.findChild<QLabel *>("code")->text();
                    if (there.isEmpty()) return;
                    if (here!=there || here.isEmpty()) {app.exit(18);return;}
                }
                if (preview) {host.grab().save("approval.png");client.grab().save("comparing.png");}
                if (app.arguments().contains("--less")) for (auto *b:host.findChildren<QPushButton *>("segment")) if (b->text()=="Only watch" && b->isVisible()) b->click();
                allow->click();++phase;
            }
        } else if (phase==2) {
            for(auto w:QApplication::topLevelWidgets()) if (auto v=qobject_cast<Viewer *>(w)) {
                window=v;live.start();++phase;
                qInfo()<<"Stream window"<<v->windowTitle();
                if (!v->findChild<QPushButton *>("rate")) {app.exit(5);return;}
                v->findChild<QPushButton *>("stats")->click();
                QObject::connect(v,&Viewer::displayed,&app,[&](quint32){++frames;});
                break;
            }
        } else if (phase==3 && window && live.elapsed()>2200) {
            qInfo()<<"Received updates in"<<live.elapsed()<<"ms:"<<frames;
            auto *stats=window->findChild<QWidget *>("performance");
            if (!stats || !stats->isVisible() || !stats->accessibleDescription().contains("Frame ACK") ||
                stats->accessibleDescription().contains(QString::fromUtf8("— median"))) {app.exit(6);return;}
            qInfo().noquote()<<stats->accessibleDescription();
            // Watching only, whether shared like that or allowed like that.
            const bool watching=app.arguments().contains("--watch") || app.arguments().contains("--less");
            const auto *heading=window->findChild<QLabel *>("sessionHeading");
            if (!heading || heading->text().contains("View only")!=watching) {qInfo()<<"Heading"<<(heading?heading->text():QString());app.exit(19);return;}
            if (preview) host.grab().save("hosting.png");
            auto *list=sessionList(window);
            auto *join=list->findChild<QAction *>("newConnection");
            // One entry for this session, whatever tools, colors and power add.
            const auto entries=list->actions();
            const auto listed=std::count_if(entries.begin(),entries.end(),[](QAction *a){return a->text().startsWith("Session 1 ");});
            if (!join || !list->isVisible() || listed!=1) {app.exit(11);return;}
            choose(list,join);
            if (!client.isVisible()) {app.exit(12);return;}
            client.close();
            if (!window || !window->isVisible()) {app.exit(13);return;}
            list=sessionList(window);
            choose(list,list->findChild<QAction *>("newConnection"));
            Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;cfg.screens.append({{}, {}, {}, {480,270}});
            otherHost.host(cfg,QHostAddress::LocalHost,0);
            ++phase;
        } else if (phase==4) {
            for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<Viewer *>(w);v && v!=window) {
                second=v;
                QObject::connect(v,&Viewer::displayed,&app,[&](quint32){++otherFrames;});
                ++phase;break;
            }
        } else if (phase==5 && otherFrames>3 && second && window) {
            window->showMinimized();
            auto *list=sessionList(second);
            QAction *firstSession=nullptr;
            for (auto *a:list->actions()) if (!firstSession && isSession(a)) firstSession=a;
            if (!list->isVisible() || !list->findChild<QAction *>("tileSessions") ||
                !list->findChild<QAction *>("spreadSessions") || !firstSession || !firstSession->text().startsWith("Session 1")) {
                app.exit(14);return;
            }
            if (preview) list->grab().save("session-options.png");
            choose(list,firstSession);
            if (window->isMinimized() || !window->isVisible()) {app.exit(15);return;}
            baseline=frames;
            second->findChild<QPushButton *>("disconnect")->click();++phase;
        } else if (phase==6 && !second && window && frames>baseline+3) {
            if (client.isVisible()) {app.exit(16);return;}
            auto *list=sessionList(window);
            const auto entries=list->actions();
            if (std::count_if(entries.begin(),entries.end(),[](QAction *a){return isSession(a);})!=1 ||
                list->findChild<QAction *>("tileSessions")) {app.exit(17);return;}
            list->close();window->findChild<QPushButton *>("disconnect")->click();++phase;
            qInfo()<<"Second session switched and disconnected independently";
        } else if (phase==7 && client.isVisible() && findButton(host,"Show code")) {
            qInfo()<<"Both launchers recovered after disconnect";
            app.exit(frames>=3 ? 0 : 3);
        }
    });
    poll.start(25);
    QTimer::singleShot(14000,&app,[&]{ qCritical()<<"Timeout in session phase"<<phase;app.exit(4); });
    return app.exec();
}
