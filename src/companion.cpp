#include "companion.h"
#include "language.h"
#include "collaboration.h"
#include "design.h"
#include "log.h"
#include "teamhost.h"
#include "unattended.h"
#include "workspace.h"
#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

namespace flux {
Companion::Companion(QLocalSocket *socket):courier(new Courier(socket,this)),channel(new PipeTools(courier,this)) {
    setObjectName("companion");
    setWindowIcon(mark());
    // In front until someone puts it away. Nobody should overlook a visit.
    setWindowFlag(Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_ShowWithoutActivating);
    auto *rows=new QVBoxLayout(this);
    rows->setContentsMargins(20,18,20,18);rows->setSpacing(6);
    auto text=[&](const char *style) {
        auto *l=new QLabel;l->setObjectName(style);l->setTextFormat(Qt::PlainText);l->setWordWrap(true);
        rows->addWidget(l);return l;
    };
    title=text("heading");access=text("body");note=text("warning");note->hide();
    rows->addSpacing(8);
    auto button=[&](QHBoxLayout *row,const QString &caption,const char *name) {
        auto *b=new QPushButton(caption);b->setObjectName(name);b->setAutoDefault(false);
        row->addWidget(b);return b;
    };
    auto *first=new QHBoxLayout,*second=new QHBoxLayout;
    for (auto *row:{first,second}) {row->setSpacing(8);rows->addLayout(row);}
    sendFile=button(first,tr("Send file…"),"sendFile");showTools=button(first,tr("Session tools"),"sessionTools");first->addStretch();
    viewOnly=button(second,tr("Switch to view only"),"viewOnly");remove=button(second,tr("Remove saved access"),"removeAccess");
    second->addStretch();stop=button(second,tr("Stop sharing"),"danger");
    for (auto *b:{sendFile,showTools,viewOnly}) b->hide();
    viewOnly->setToolTip(tr("Revoke keyboard and mouse access for the rest of this session."));
    remove->setToolTip(tr("This device needs a new code after this visit."));
    connect(courier,&Courier::received,this,&Companion::receive);
    // quit() would ask this window first, and closing it only asks the host.
    connect(courier,&Courier::closed,qApp,[]{QCoreApplication::exit();});
    connect(stop,&QPushButton::clicked,this,&QWidget::close);
    connect(remove,&QPushButton::clicked,this,[this]{
        if (TeamHost::visits(visitor())) return leaveWorkspace();
        forget();
        note->setText(tr("This device needs approval next time. Stop sharing to end this visit."));note->show();
        Workspace::log("Removed device",visit.name);
    });
    connect(viewOnly,&QPushButton::clicked,this,[this]{
        viewOnly->setEnabled(false);
        // It could come back with control at once otherwise. People of a workspace have no access of their own here.
        if (!TeamHost::visits(visitor())) forget();
        courier->send(Courier::ViewOnly);
    });
    connect(qApp,&QGuiApplication::commitDataRequest,this,[this]{courier->send(Courier::SigningOut);});
    setFixedWidth(470);
}
Companion::~Companion() {
    if (since.isValid()) Workspace::log("Ended",visit.name+QString(" · %1 seconds").arg(since.elapsed()/1000));
}
Saved::Device Companion::visitor() const {
    Saved::Device device;
    device.key=visit.key;
    return device;
}
// Whoever is here may end what the workspace can do, whoever turned it on.
void Companion::leaveWorkspace() {
    remove->setEnabled(false);
    if (!Unattended::leaveTeam()) {
        remove->setEnabled(true);
        note->setText(tr("Could not turn it off. Turn off access before sign-in in FluxDesk."));note->show();
        return;
    }
    // The list of this person goes too, and the workspace hears of it from this computer itself.
    if (const auto computer=TeamUnattended::enrollment()) {
        auto *team=new Team(this);
        auto *answers=new TeamUnattended(team);
        answers->answerAs(*computer);
        answers->turnOff([this](const QString &){courier->send(Courier::Stop);});
        // It ends here at once if the workspace is out of reach.
        QTimer::singleShot(3000,this,[this]{courier->send(Courier::Stop);});
    } else courier->send(Courier::Stop);
    Workspace::log("Turned off unattended support",visit.name);
}
void Companion::forget() {
    remove->hide();
    Saved::Device device;
    device.key=visit.key;
    Saved::remove(device,true);
    if (!Unattended::revoke(visit.key)) {
        note->setText(tr("Could not remove saved access. Turn off access before sign-in in FluxDesk."));note->show();
    }
}
void Companion::receive(int kind,const QByteArray &body) {
    int id=-1;
    switch (kind) {
    case Courier::Started: return begin(body);
    case Courier::ScreenAdded: {
        const auto screen=unpackScreen(body,id);
        if (id>=0 && id<maxDisplays) emit channel->displayAdded(id,screen);
        return;
    }
    case Courier::ScreenRemoved: if (body.size()==1) emit channel->displayRemoved(quint8(body[0]));return;
    case Courier::ControlRevoked:
        visit.cfg.control=visit.cfg.gamepads=false;pads=0;viewOnly->hide();
        emit channel->controlRevoked();
        return describe();
    case Courier::ExtendedTools: emit channel->extendedTools();return;
    case Courier::ToolsChanged:
        if (body.size()!=1) return;
        if (!body[0] && savedFiles) {
            // Like in the main window, this also ends it for later visits.
            savedFiles=false;visit.cfg.options.tools=0;
            // Everything but these two stays as it is.
            Saved::Device left;
            left.key=visit.key;left.local=visit.local;left.control=visit.cfg.control;
            left.gamepads=left.privacy=left.displayChanges=left.powerControls=left.everyDisplay=left.byItself=true;
            for (const auto &device:Saved::devices(true)) if (device.key==visit.key) {Saved::revokeTools(device);left=device;}
            left.files=left.clipboard=false;
            Unattended::restrict(left);
            describe();
        }
        savedFiles|=bool(quint8(body[0])&Files);
        emit channel->toolsChanged(quint8(body[0]));
        return;
    case Courier::ToolReceived: emit channel->toolReceived(body);return;
    case Courier::PadCount: if (body.size()==1) pads=quint8(body[0]);return describe();
    case Courier::Route: visit.route=QString::fromUtf8(body);return describe();
    }
}
void Companion::begin(const QByteArray &body) {
    visit=VisitInfo::unpack(body);
    since.start();
    qCInfo(lcAccess).noquote()<<"Showing the visit from"<<visit.name<<"("+Log::fingerprint(visit.key)+")"
                              <<(visit.cfg.control?"with control.":"view only.");
    setWindowTitle(tr("%1 is connected - FluxDesk").arg(visit.name));
    title->setText(tr("%1 is connected").arg(visit.name));
    viewOnly->setVisible(visit.cfg.control || visit.cfg.gamepads);
    if (TeamHost::visits(visitor())) {
        remove->setText(tr("Turn off unattended support"));
        remove->setToolTip(tr("Ends this visit and refuses new ones until you allow them again under Teams, Unattended."));
        adjustSize();
    }
    describe();
    tools=std::make_unique<Collaboration>(channel,true);
    tools->setWindowTitle(visit.name);
    tools->attachDropTarget(this);
    connect(tools.get(),&Collaboration::available,showTools,&QWidget::setVisible);
    connect(showTools,&QPushButton::clicked,tools.get(),&Collaboration::present);
    connect(sendFile,&QPushButton::clicked,tools.get(),&Collaboration::sendFile);
    connect(tools.get(),&Collaboration::fileActionChanged,this,[this](const QString &action){
        sendFile->setVisible(!action.isEmpty());sendFile->setText(action);
    });
    connect(tools.get(),&Collaboration::notice,this,[this](const QString &message){note->setText(message);note->setVisible(!message.isEmpty());});
    emit channel->started(visit.cfg,true);
    Workspace::log("Shared",visit.name+" · "+access->text());
    adjustSize();
    const auto *monitor=QGuiApplication::primaryScreen();
    const auto room=monitor?monitor->availableGeometry():QRect(0,0,1280,800);
    show();
    move(room.right()-frameGeometry().width()-16,room.bottom()-frameGeometry().height()-16);
    raise();QApplication::alert(this);
}
void Companion::describe() {
    QStringList words{visit.cfg.control?tr("Keyboard and mouse"):tr("View only")};
    if (visit.cfg.options.tools&Files) words.append(tr("File sharing"));
    if (visit.cfg.gamepads) words.append(pads>1?tr("%1 gamepads").arg(pads):pads?tr("1 gamepad"):tr("Gamepads"));
    if (visit.cfg.privacy) words.append(tr("Privacy mode"));
    if (!visit.route.isEmpty()) words.append(visit.route);
    access->setText(words.join("   ·   "));
}
void Companion::closeEvent(QCloseEvent *event) {
    // Stay until the files are closed. The host ends this process.
    event->ignore();
    if (std::exchange(ending,true)) return;
    setEnabled(false);title->setText(tr("Ending the visit…"));
    courier->send(Courier::Stop);
    QTimer::singleShot(3000,qApp,[]{QCoreApplication::exit();});
}
int runCompanion(QApplication &app,const QString &name) {
    QLocalSocket *socket=new QLocalSocket;
    socket->connectToServer("FluxDesk.Visit."+name);
    if (!socket->waitForConnected(5000)) {
        qCWarning(lcAccess).noquote()<<"Could not reach the agent that serves the visit:"<<socket->errorString();
        delete socket;return 1;
    }
    styleApp();
    Companion window(socket);
    return app.exec();
}
}
