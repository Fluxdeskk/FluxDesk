#include "companion.h"
#include "language.h"
#include "codewindow.h"
#include "collaboration.h"
#include "design.h"
#include "docdesk.h"
#include "log.h"
#include "teamhost.h"
#include "unattended.h"
#include "workspace.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QApplication>
#include <QCloseEvent>
#include <QDeadlineTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <vector>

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
    sendFile=button(first,tr("Send file…"),"sendFile");showTools=button(first,tr("Session tools"),"sessionTools");code=button(first,tr("Shared code"),"sharedCode");first->addStretch();
    viewOnly=button(second,tr("Switch to view only"),"viewOnly");remove=button(second,tr("Remove saved access"),"removeAccess");
    second->addStretch();stop=button(second,tr("Stop sharing"),"danger");
    for (auto *b:{sendFile,showTools,code,viewOnly}) b->hide();
    viewOnly->setToolTip(tr("Revoke keyboard and mouse access for the rest of this session."));
    remove->setToolTip(tr("This device needs a new code after this visit."));
    connect(courier,&Courier::received,this,&Companion::receive);
    connect(courier,&Courier::closed,this,&Companion::leave);
    channel->aside=true; // Until it is clear which program has the documents.
    desk=new DocDesk(&SharedDocs::here(),false,this);
    connect(desk,&DocDesk::arrived,this,[this](const QString &title){
        note->setText(tr("%1 shares “%2” with you. Open it with Shared code.").arg(visit.name,title));note->show();
    });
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
void Companion::leave() {
    if (std::exchange(over,true)) return;
    // quit() would ask this window first, and closing it only asks the host.
    auto *window=CodeWindow::now();
    if (!window) return QCoreApplication::exit();
    // Someone may be in the middle of a word. The window with the documents ends this program when they close it.
    qCInfo(lcAccess)<<"The visit is over. The window with the shared documents stays until someone closes it.";
    connect(window,&QObject::destroyed,qApp,[]{QCoreApplication::exit();});
    hide();
    if (since.isValid()) Workspace::log("Ended",visit.name+QString(" · %1 seconds").arg(since.elapsed()/1000));
    since.invalidate();
    tools.reset();desk->left();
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
    // And those it brought, as the service would let them in further on.
    auto gone=Saved::takeOut(device);
    if (gone.isEmpty()) gone={visit.key};
    if (!Unattended::takeOut(gone)) {
        note->setText(tr("Could not remove saved access. Turn off access before sign-in in FluxDesk."));note->show();
    }
}
void Companion::endRecording() {
    if (!TeamHost::visits(visitor())) {
        Saved::endRecording(visit.key);
        Unattended::endRecording(visit.key);
        return;
    }
    // The process that serves the visit does the same with its copy of the list.
    if (auto computer=TeamUnattended::enrollment();computer && std::exchange(computer->consent.recording,false)) computer->consent.save(computer->origin);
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
        // An earlier viewer knows only the end of all tools. Its next visits keep the others.
        if (!body[0] && tools && tools->endedRecordingOnly()) {
            visit.cfg.options.tools=0;describe();
        } else if (!body[0] && savedFiles) {
            // Like in the main window, this also ends it for later visits.
            savedFiles=false;visit.cfg.options.tools=0;
            // Everything but these three stays as it is.
            Saved::Device left;
            left.key=visit.key;left.local=visit.local;left.control=visit.cfg.control;
            left.gamepads=left.privacy=left.displayChanges=left.powerControls=left.everyDisplay=left.byItself=true;
            left.terminal=left.lockAfter=left.everySession=true;
            for (const auto &device:Saved::devices(true)) if (device.key==visit.key) {Saved::revokeTools(device);left=device;}
            left.files=left.clipboard=left.recording=false;
            const bool arrived=Unattended::restrict(left);
            describe();
            // The service would let this device share files again next time.
            if (!arrived) {note->setText(tr("Could not turn it off. Turn off access before sign-in in FluxDesk."));note->show();}
        }
        savedFiles|=bool(quint8(body[0])&(Files|Recording));
        emit channel->toolsChanged(quint8(body[0]));
        return;
    case Courier::ToolReceived: emit channel->toolReceived(body);return;
    case Courier::DocumentsReady: return desk->ready(body.startsWith('1'),body.mid(1));
    case Courier::DocumentReceived: return desk->heard(body);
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
    connect(code,&QPushButton::clicked,desk,&DocDesk::open);
    code->setVisible(tools->canCode());tools->setPeer(visit.name,true);
    connect(sendFile,&QPushButton::clicked,tools.get(),&Collaboration::sendFile);
    connect(tools.get(),&Collaboration::fileActionChanged,this,[this](const QString &action){
        sendFile->setVisible(!action.isEmpty());sendFile->setText(action);
    });
    connect(tools.get(),&Collaboration::notice,this,[this](const QString &message){note->setText(message);note->setVisible(!message.isEmpty());});
    connect(tools.get(),&Collaboration::recordingWithdrawn,this,&Companion::endRecording);
    emit channel->started(visit.cfg,true);
    desk->serve(courier,channel,visit.name);
    Workspace::log("Shared",visit.name+" · "+access->text());
    adjustSize();
    const auto *monitor=QGuiApplication::primaryScreen();
    const auto room=monitor?monitor->availableGeometry():QRect(0,0,1280,800);
    show();
    // One above the other when several visit, as long as there is room.
    const int step=frameGeometry().height()+10,most=qMax(1,(room.height()-16)/step);
    move(room.right()-frameGeometry().width()-16,room.bottom()-frameGeometry().height()-16-(visit.place%most)*step);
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
    QTimer::singleShot(3000,this,&Companion::leave);
}
int runCompanion(QApplication &app,const QString &name,unsigned long host) {
    // Every program sees which pipes there are and can open one more of the same name. It must
    // not get the files and the clipboard of the person here, nor keep this window away. While
    // this holds on to the ends of others, the next one that is free is another one.
    std::vector<std::unique_ptr<QLocalSocket>> others;
    std::unique_ptr<QLocalSocket> socket;
    for (const QDeadlineTimer limit(5000);!socket;) {
        auto end=std::make_unique<QLocalSocket>();
        end->connectToServer("FluxDesk.Visit."+name);
        if (!end->waitForConnected(5000)) {
            qCWarning(lcAccess).noquote()<<"Could not reach the agent that serves the visit:"<<end->errorString();
            return 1;
        }
#ifdef Q_OS_WIN
        ULONG server=0;
        if (host && (!GetNamedPipeServerProcessId(HANDLE(end->socketDescriptor()),&server) || server!=host)) {
            qCWarning(lcAccess).noquote()<<QString("Refused process %1 as the source of the visit, which is process %2.").arg(server).arg(host);
            others.push_back(std::move(end));
            if (limit.hasExpired()) return 1;
            continue;
        }
#else
        Q_UNUSED(host);
#endif
        socket=std::move(end);
    }
    others.clear();
    styleApp();
    Companion window(socket.release());
    return app.exec();
}
}
