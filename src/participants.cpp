#include "participants.h"
#include "language.h"
#include "design.h"
#include "desktopasks.h"
#include "deviceid.h"
#include "halls.h"
#include "collaboration.h"
#include "virtualscreen.h"
#include "workspace.h"
#include "log.h"
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QThread>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QVBoxLayout>
#include <algorithm>

namespace flux {
namespace {
QLabel *note(QString text) {
    auto *l=new QLabel(text);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);l->setObjectName("note");return l;
}
}
namespace {
// As high as what is in it, up to a point. From there on it scrolls.
class Rows final : public QScrollArea {
public:
    explicit Rows(QWidget *content) {
        setFrameShape(QFrame::NoFrame);setWidgetResizable(true);setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);setWidget(content);content->setAutoFillBackground(false);
    }
    QSize sizeHint() const override {
        const auto need=widget()->sizeHint();
        const int most=std::max(200,(screen()?screen()->availableGeometry().height():900)*2/5);
        return {need.width(),std::min(need.height(),most)};
    }
    QSize minimumSizeHint() const override {return {widget()->minimumSizeHint().width(),sizeHint().height()};}
protected:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (object==widget() && event->type()==QEvent::LayoutRequest) updateGeometry();
        return QScrollArea::eventFilter(object,event);
    }
};
}
class Participants::Guest final : public QWidget {
public:
    // `adopted` is a viewer who came with the first viewer's invitation and
    // needs no approval of their own. See Participants::adopt.
    // `given` is the connection of a saved device, on a thread of its own.
    Guest(Participants *room,Config cfg,int id,QString who,quint64 adopted=0,QString invitation={},Link *given=nullptr,const Saved::Device &device={})
        : QWidget(room),recipient(id),automatic(adopted!=0 || given),device(device) {
        auto *col=new QVBoxLayout(this);
        col->setContentsMargins(0,8,0,8);
        auto *heading=note(who+"   ·   "+Team::describe(Team::permissions(cfg)));heading->setObjectName("field");
        col->addWidget(heading);
        message=note(tr("Preparing an invitation…"));col->addWidget(message);
        auto *row=new QHBoxLayout;col->addLayout(row);
        auto *copy=new QPushButton(tr("Copy invitation")),*approve=new QPushButton(cfg.control?tr("Allow control"):tr("Allow viewer")),
             *remove=new QPushButton(tr("Remove")),*showTools=new QPushButton(tr("Session tools"));
        auto *revoke=new QPushButton(tr("Revoke control"));
        auto *handoff=new QPushButton(tr("Hand off"));
        handoff->setToolTip(tr("Disconnect the first viewer and keep this viewer’s existing permissions and session limits. "
                            "People who joined with the invitation link are disconnected too."));
        for (auto *button:{copy,approve,showTools,revoke,handoff,remove}) {
            button->setAutoDefault(false);row->addWidget(button);button->hide();
        }
        remove->setObjectName("danger");remove->show();approve->setObjectName("primary");
        auto *link=given;
        if (!link) {
            std::function<QString(const Display &)> others;
            link=new Link(room->source,{},room->input->participant(who,&others));
            link->displayUsers=std::move(others);
            link->moveToThread(&io);
            connect(link,&QObject::destroyed,&io,&QThread::quit,Qt::DirectConnection);
            io.start(QThread::HighestPriority);
        }
        transport=link;
        if (id) lease=new TeamShare(room->team,link,id,cfg,room->team);
        tools=std::make_unique<Collaboration>(link,true);
        tools->attachDropTarget(this);
        tools->setWindowTitle("FluxDesk · "+who);
        tools->setPeer(who,false);
        connect(tools.get(),&Collaboration::available,showTools,&QWidget::setVisible);
        connect(showTools,&QPushButton::clicked,tools.get(),&Collaboration::present);
        connect(tools.get(),&Collaboration::notice,message,&QLabel::setText);
        connect(tools.get(),&Collaboration::recordingWithdrawn,this,[this,room]{
            if (!this->device.key.isEmpty()) emit room->recordingEnded(this->device.key);
        });
        connect(copy,&QPushButton::clicked,this,[this]{if (!secret.isEmpty()) QApplication::clipboard()->setText(secret);});
        connect(link,&Link::invitation,this,[this,copy](QString token){
            localOnly=Invite::parse(token).localOnly();
            if (lease) return lease->publish(token);
            secret=DeviceId::signIfEnabled(token);
            if (secret.isEmpty()) {
                QMetaObject::invokeMethod(transport,[l=transport]{l->stop(tr("Could not sign the viewer invitation."));});
                return;
            }
            copy->show();message->setText(localOnly ?
                tr("Same network only. Send the link privately. Other viewers can see this screen.") :
                tr("Send the one-use link privately. Other viewers can see this screen."));
        });
        if (lease) connect(lease,&TeamShare::published,this,[this,approve]{
            if (approve->isHidden()) message->setText(localOnly ? tr("Invitation delivered. Both computers must be on the same network.") :
                                                     tr("Invitation delivered. Waiting for the viewer…"));
            else approve->setEnabled(true);
        });
        connect(link,&Link::pending,this,[this,room,approve,copy,link](QString code){
            copy->hide();clearSecret();
            if (automatic) {
                if (room->holding) {
                    waiting=true;
                    return message->setText(tr("Came with the invitation link. Joins when the first viewer is let in."));
                }
                message->setText(tr("Joining with the invitation link…"));
                return void(QMetaObject::invokeMethod(link,&Link::approve));
            }
            message->setText(room->address.isNull() ? tr("Compare the viewer’s code before approving   ·   %1").arg(code)
                                                    : tr("Confirm the viewer at %1 before approving.").arg(code));
            approve->setEnabled(!lease || lease->ready());approve->show();
            room->showNormal();room->raise();QApplication::alert(room);
        });
        connect(approve,&QPushButton::clicked,this,[this,link,approve]{
            approve->setEnabled(false);
            if (lease) lease->approve();else QMetaObject::invokeMethod(link,&Link::approve);
        });
        connect(remove,&QPushButton::clicked,this,[this,link]{
            setEnabled(false);QMetaObject::invokeMethod(link,[link]{link->stop();});
        });
        connect(revoke,&QPushButton::clicked,this,[this,room,link,revoke,who]{
            // It could come back with control at once otherwise.
            const auto gone=this->device.key.isEmpty()?QList<QByteArray>():Saved::takeOut(this->device);
            if (!gone.isEmpty()) {
                goesOn=true;
                Workspace::log("Removed device",who);
                emit room->forgotten(gone);
            }
            revoke->setEnabled(false);QMetaObject::invokeMethod(link,&Link::revokeControl);
        });
        connect(link,&Link::controlRevoked,this,[this,revoke,heading,who,cfg]{
            controls=false;
            revoke->hide();heading->setText(who+"   ·   "+Team::describe(Team::permissions(cfg)&~32));
            message->setText(goesOn?tr("It has to ask again next time. This visit goes on until you stop it."):tr("Control revoked. Viewing only."));
            Workspace::log("Control revoked",who);
        });
        connect(handoff,&QPushButton::clicked,this,[this,room,who,handoff]{
            if (!active || room->lead) return;
            room->lead=this;
            handoff->setText(tr("Lead viewer"));
            room->status->setText(tr("Handed off to %1. Removing the lead stops all sharing.").arg(who));
            Workspace::log("Handed off",who);
            qCInfo(lcSession)<<"Sharing is handed off to an additional viewer. The first viewer's session ends here.";
            room->updateList();emit room->handoff(who);
        });
        connect(room,&Participants::changed,this,[room,handoff](int){handoff->setEnabled(!room->lead);});
        connect(link,&Link::started,this,[this,room,who,approve,revoke,handoff](Config granted,bool){
            // Who came with the link is connected through the first viewer's
            // session, so they cannot take over the lead from it.
            active=true;approve->hide();revoke->setVisible(granted.control || granted.gamepads);handoff->setVisible(!automatic);
            if (!this->device.key.isEmpty()) Saved::visitBegins(this->device,true);
            // Control was taken back from the link while they were joining.
            if (viewOnly && granted.control && transport) QMetaObject::invokeMethod(transport,&Link::revokeControl);
            if (automatic) emit room->guestJoined(who);
            message->setText(QString(granted.control?tr("Connected · keyboard and mouse"):tr("Connected · viewing only"))+
                             (granted.gamepads?" · "+tr("gamepads"):QString()));
            if (granted.gamepads) offerGamepads();
            Workspace::log("Viewer joined",who);room->updateList();
        });
        connect(link,&Link::finished,this,[this,room](QString reason){
            const bool wasLead=room->lead==this;
            if (wasLead) room->lead=nullptr;
            room->status->setText(reason.isEmpty()?tr("Viewer disconnected."):reason);
            if (active && !this->device.key.isEmpty()) Saved::visitEnds(this->device,true);
            room->guests.removeOne(this);room->updateList();hide();
            shutdown();deleteLater();
            if (wasLead) {
                qCInfo(lcSession)<<"The lead viewer's session ended, so sharing stops for every viewer.";
                room->input->pause(true);room->setEnabled(false);emit room->leadEnded();
            }
        });
        if (given) {
            message->setText(tr("Joining with saved access…"));
            // What this device may do without a question, as when it comes first. Changing
            // the size of displays and darkening them stays with one viewer at a time.
            controls=cfg.control;
            connect(link,&Link::virtualScreenRequested,this,[this,link]{
                QMetaObject::invokeMethod(link,[link,yes=controls]{link->answerVirtualScreen(yes);});
            });
            QMetaObject::invokeMethod(link,[link,cfg,power=device.powerControls]{
                if (cfg.control) {link->enableVirtualScreen(&createVirtualScreen);link->enableArranging(arranger());}
                if (power) link->enablePower(powerControl(),true);
                link->acceptSaved(cfg);
            });
        } else if (automatic) {
            message->setText(tr("Joining with the invitation link…"));
            QMetaObject::invokeMethod(link,[link,cfg,adopted,invitation]{link->adopt(cfg,invitation,adopted);});
        } else QMetaObject::invokeMethod(link,[link,cfg,ip=room->address]{
            if (ip.isNull()) link->hostInternet(cfg);else link->host(cfg,ip,0);
        });
    }
    ~Guest() override {shutdown();}
    // A viewer who came with the link and waited for the first one to be let in.
    void letIn() {
        if (std::exchange(waiting,false) && transport) QMetaObject::invokeMethod(transport,viewOnly?&Link::approveWatching:&Link::approve);
    }
    // Who came with the link loses control together with the first viewer.
    void revokeControl() {
        if (!automatic || !device.key.isEmpty() || !transport) return;
        viewOnly=true;
        QMetaObject::invokeMethod(transport,&Link::revokeControl);
    }
    Link *link() const {return transport;}
    void withdrawRecording() {if (tools) tools->withdrawRecording();}
    // Pictures a second, of those that all further viewers get together.
    void limitRate(int most) {
        if (transport && std::exchange(share,most)!=most) QMetaObject::invokeMethod(transport,[l=transport,most]{l->limitRate(most);});
    }
    void leave() {if (transport && !device.key.isEmpty()) QMetaObject::invokeMethod(transport,&Link::leave);}
    void dismiss() {if (transport) QMetaObject::invokeMethod(transport,[l=transport]{l->stop();});}
    int recipient;
    bool automatic;
    const Saved::Device device; // Who came with saved access.
    bool active=false;
    bool waiting=false,viewOnly=false,controls=false;
    bool goesOn=false; // Without saved access, as the person here chose.
    int share=0;
private:
    void clearSecret() {
        if (!secret.isEmpty() && QApplication::clipboard()->text()==secret) QApplication::clipboard()->clear();
        secret.clear();
    }
    void shutdown() {
        if (!transport) return;
        clearSecret();tools.reset();
        if (lease) lease->finish();
        auto *link=std::exchange(transport,nullptr);
        link->disconnect(this);
        QMetaObject::invokeMethod(link,[link]{link->stop();link->deleteLater();},Qt::QueuedConnection);
        io.wait();
    }
    void offerGamepads() {
        auto cancel=std::make_shared<std::atomic_bool>(false);
        auto *work=new QFutureWatcher<PadBus>(this);
        connect(work,&QObject::destroyed,[cancel]{cancel->store(true);});
        connect(work,&QFutureWatcherBase::finished,this,[this,work]{
            const auto bus=work->result();
            work->deleteLater();
            if (!transport) return;
            if (!bus.ready) return message->setText(bus.error);
            QMetaObject::invokeMethod(transport,[l=transport,lease=bus.lease]{
                l->enableGamepads([lease](VirtualPads::Rumble rumble){return createVirtualPads(std::move(rumble));});
            });
        });
        work->setFuture(QtConcurrent::run([cancel]{return openPadBus(true,cancel);}));
    }
    QString secret;
    bool localOnly=false;
    QThread io;
    Link *transport=nullptr;
    TeamShare *lease=nullptr;
    std::unique_ptr<Collaboration> tools;
    QLabel *message;
};

Participants::Participants(Team *workspace,Config base,QHostAddress ip,int primary,QWidget *parent,
                           CaptureFactory captureSource,std::shared_ptr<SharedInput> controls)
    : QDialog(parent),team(workspace),config(std::move(base)),address(ip),source(captureSource),
      input(controls?std::move(controls):std::make_shared<SharedInput>()),first(primary) {
    setWindowTitle("FluxDesk · Viewers");setMinimumWidth(530);
    auto *col=new QVBoxLayout(this);col->setContentsMargins(24,20,24,20);col->setSpacing(12);
    auto *title=note(tr("Invite more viewers"));title->setObjectName("heading");col->addWidget(title);
    col->addWidget(note(tr("Each viewer invited here needs separate approval. Everyone who opens your invitation link after the first viewer joins "
                        "without approval and is listed here too. Remote input pauses while this panel is open or an invitation is pending. "
                        "Close the panel to resume. It closes after 30 seconds without activity here. Hand off disconnects the first viewer and keeps the selected viewer’s permissions.")));
    // Viewers who come with the first viewer's link may use the displays as
    // that viewer may. Each of them takes over a display by using it.
    linkControl=config.control;
    config.control=config.audio=config.hostMic=config.viewerMic=config.viewerCam=config.gamepads=config.privacy=false;
    // Invitations from this panel are for one viewer each.
    config.guests=0;
    config.viewerMicOutput.clear();
    config.options.tools&=Chat|Clipboard|Board|Files|Recording;
    config.fps=qMin(config.fps,30);
    auto *row=new QHBoxLayout;col->addLayout(row);people=new ui::Combo;
    if (team->signedIn()) row->addWidget(people,1);
    else {people->setParent(this);people->hide();}
    add=new QPushButton(tr("Invite viewer"));add->setAutoDefault(false);add->setObjectName("primary");
    row->addWidget(add);connect(add,&QPushButton::clicked,this,&Participants::invite);
    control=new QCheckBox(tr("Allow this viewer to control the entire desktop"));
    control->setObjectName("additionalControl");col->addWidget(control);
    files=new QCheckBox(tr("Allow file sharing with this viewer"));
    files->setObjectName("additionalFiles");files->setVisible(config.options.tools&Files);
    col->addWidget(files);
    // Friends can play together while only one of them has the keyboard.
    gamepads=new QCheckBox(tr("Allow gamepads from this viewer"));
    gamepads->setObjectName("additionalGamepads");gamepads->setVisible(padsSupported() && !team->signedIn() && !team->managed());
    col->addWidget(gamepads);
    auto permission=[this]{
        gamepads->setChecked(false);gamepads->setEnabled(add->isEnabled());
        files->setChecked(false);
        files->setEnabled(add->isEnabled() && (config.options.tools&Files) &&
            (!team->signedIn() || (team->permissions(people->currentData().toInt())&Files)));
        control->setChecked(false);
        control->setEnabled(add->isEnabled() && (!config.screens.value(0).portal || DesktopAsks::control()) &&
            (!team->signedIn() || (team->permissions(people->currentData().toInt())&32)));
    };
    connect(people,&QComboBox::currentIndexChanged,this,permission);
    connect(this,&Participants::changed,this,permission);
    auto *everyone=new QWidget;list=new QVBoxLayout(everyone);list->setContentsMargins(0,0,0,0);
    col->addWidget(new Rows(everyone));
    status=note("");col->addWidget(status);updateList();
    // A controlling viewer can open this panel but not close it, because it
    // pauses remote input. Do not leave an unattended computer locked out.
    unattended.setParent(this);unattended.setObjectName("unattended");
    unattended.setSingleShot(true);unattended.setInterval(30000);
    connect(&unattended,&QTimer::timeout,this,&QWidget::hide);
}
Participants::~Participants() {
    // Finish shares while the workspace and its network manager still exist.
    input->pause(true);
    qDeleteAll(guests);guests.clear();
}
void Participants::showEvent(QShowEvent *event) {
    input->pause(true);QDialog::showEvent(event);
    unattended.start();qApp->installEventFilter(this);
}
void Participants::hideEvent(QHideEvent *event) {
    QDialog::hideEvent(event);
    unattended.stop();qApp->removeEventFilter(this);
    updateInput();
}
bool Participants::eventFilter(QObject *object,QEvent *event) {
    // Injected input is paused here, so any of these came from a local person.
    const auto type=event->type();
    if (unattended.isActive() && (type==QEvent::MouseMove || type==QEvent::MouseButtonPress ||
        type==QEvent::KeyPress || type==QEvent::Wheel)) unattended.start();
    return QDialog::eventFilter(object,event);
}
void Participants::updateInput() {
    // Someone who came with the link needs no approval, so there is nothing to protect.
    const bool pending=std::any_of(guests.begin(),guests.end(),[](Guest *g){return !g->active && !g->automatic;});
    input->pause(isVisible() || pending || !isEnabled());
}
void Participants::updateList() {
    people->clear();
    bool pending=false;
    for (auto *g:guests) pending|=!g->active && !g->automatic;
    for (auto entry:team->directory()["members"].toArray()) {
        auto m=entry.toObject();int id=m["id"].toInt();
        if (id==first || id==team->directory()["me"].toInt()
            || std::any_of(guests.begin(),guests.end(),[id](auto *g){return g->recipient==id;})) continue;
        people->addItem(m["name"].toString(),id);
    }
    people->setPlaceholderText(guests.size()>=most()?tr("All viewer slots filled"):tr("No other eligible members"));
    people->setEnabled(people->count()>0 && !pending);
    if (people->count()>0 && people->currentIndex()<0) people->setCurrentIndex(0);
    add->setEnabled(guests.size()<most() && !pending && (!team->signedIn() || people->count()>0));
    // Three of them get every picture. With more, each one gets a share of that,
    // so that this computer and the first viewer stay quick.
    const int share=Halls::share(int(guests.size()));
    for (auto *g:std::as_const(guests)) g->limitRate(share);
    updateInput();emit changed(guests.size());
}
void Participants::invite() {
    if (!add->isEnabled()) return;
    if (config.options.managed && !team->signedIn()) return status->setText(tr("Workspace authorization expired."));
    auto offer=config;
    if (!files->isEnabled() || !files->isChecked()) offer.options.tools&=~Files;
    offer.control=control->isEnabled() && control->isChecked();
    // Whoever only watches has no use for what is copied here.
    if (!offer.control) offer.options.tools&=~Clipboard;
    offer.gamepads=!gamepads->isHidden() && gamepads->isEnabled() && gamepads->isChecked();
    int id=team->signedIn()?people->currentData().toInt():0;
    if (team->signedIn()) {
        // The workspace gives extra viewers no clipboard and no recording.
        offer.options.tools&=team->permissions(id)&~(Clipboard|Recording);
        auto error=team->apply(offer,id,address.isNull());
        if (!error.isEmpty()) {
            qCWarning(lcSession).noquote()<<"The team policy refused another viewer:"<<error;
            return status->setText(error);
        }
    }
    QString why;
    if (offer.control && source==&capture && !requestPermissions(true,why)) {
        qCWarning(lcSession).noquote()<<"Could not invite another viewer with control:"<<why;
        return status->setText(why);
    }
    status->clear();
    // Each one is a host session of its own in the lines that follow. Names stay
    // out, since a team member's name can be an email address.
    qCInfo(lcSession).noquote()<<"Inviting an additional viewer"<<(id?QString("(team member %1)").arg(id):QString("(personal viewer %1)").arg(nextViewer))
                               <<"with"<<Team::describe(Team::permissions(offer))+".";
    auto *guest=new Guest(this,offer,id,id?people->currentText():tr("Personal viewer %1").arg(nextViewer++));
    guests.append(guest);list->addWidget(guest);updateList();
}
int Participants::most() {
    qint64 pixels=0;
    for (const auto *s:QGuiApplication::screens()) {
        const auto size=s->size()*s->devicePixelRatio();
        pixels+=qint64(size.width())*size.height();
    }
    return std::min(Halls::most(pixels),maxGuests);
}
void Participants::adopt(quint64 guest,QString invitation) {
    if (lead || team->signedIn() || !isEnabled() || guests.size()>=most()) {
        qCInfo(lcSession)<<"Turned away a viewer who came with the invitation link: no place left.";
        return Link::turnAway(guest,true);
    }
    // They may use the displays as the first viewer may, without files.
    auto offer=config;
    offer.control=linkControl;
    offer.options.tools&=~(Files|(linkControl?0:int(Clipboard)));
    qCInfo(lcSession).noquote()<<"Admitting viewer"<<nextViewer<<"who came with the invitation link, with"
                               <<Team::describe(Team::permissions(offer))+".";
    auto *visitor=new Guest(this,offer,0,tr("Viewer %1").arg(nextViewer++),guest,invitation);
    guests.append(visitor);list->addWidget(visitor);updateList();
}
void Participants::welcome(Link *link,Config cfg,const Saved::Device &device) {
    // Two of them must not take the camera, the sound or the displays from each other.
    cfg.audio=cfg.hostMic=cfg.viewerMic=cfg.viewerCam=cfg.privacy=false;
    cfg.viewerMicOutput.clear();cfg.fps=qMin(cfg.fps,60);
    qCInfo(lcSession).noquote()<<"Admitting a saved device beside the first viewer, with"<<Team::describe(Team::permissions(cfg))+".";
    auto *visitor=new Guest(this,cfg,0,Saved::nameOf(device),0,{},link,device);
    guests.append(visitor);list->addWidget(visitor);updateList();
}
void Participants::eachSaved(const std::function<void(Link *,const Saved::Device &)> &what) const {
    for (auto *g:std::as_const(guests)) if (!g->device.key.isEmpty() && g->link()) what(g->link(),g->device);
}
void Participants::withdrawLinkRecording() {
    config.options.tools&=~Recording;
    for (auto *g:std::as_const(guests)) if (g->automatic && g->device.key.isEmpty()) g->withdrawRecording();
}
void Participants::withdrawRecording(const Saved::Device &device) {
    for (auto *g:std::as_const(guests)) if (g->device.key==device.key && g->device.local==device.local) g->withdrawRecording();
}
int Participants::saved() const {
    return int(std::count_if(guests.begin(),guests.end(),[](Guest *g){return !g->device.key.isEmpty();}));
}
void Participants::keepOnly(const QList<Saved::Device> &allowed) {
    for (auto *g:std::as_const(guests)) if (!g->device.key.isEmpty() && !g->goesOn &&
        std::none_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return d.key==g->device.key && d.local==g->device.local;})) g->dismiss();
}
void Participants::leave() {for (auto *g:std::as_const(guests)) g->leave();}
void Participants::holdGuests(bool hold) {
    holding=hold;
    if (!hold) for (auto *g:std::as_const(guests)) g->letIn();
}
void Participants::revokeLinkControl() {
    linkControl=false;
    for (auto *g:std::as_const(guests)) g->revokeControl();
}
}
