// Sharing this computer: what someone may see and do, the code they type, the
// question before they get in, and what is going on while they are here.
#include "home.h"
#include "codewindow.h"
#include "webcam.h"
#include "language.h"
#include "brandinfo.h"
#include "code.h"
#include "collaboration.h"
#include "log.h"
#include "managed.h"
#include "microphones.h"
#include "micmenu.h"
#include "participants.h"
#include "parts.h"
#include "team.h"
#include "usbshare.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QHostAddress>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QProgressBar>
#include <QScrollArea>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>

namespace flux {
using namespace parts;
namespace {
const QString product=QString::fromUtf8(brand::name);
constexpr int fullControl=0,watchOnly=1;
}
bool Home::preferControl() {return QSettings().value("shareControl",true).toBool();}
bool Home::grantsControl() const {return grantLevel->isVisibleTo(this) && grantLevel->current()==watchOnly?false:shareRequest.control;}
// Everything someone needs to work here, or just the picture.
void Home::setLevel(bool full) {
    control->setChecked(full && control->isEnabled());
    sound->setChecked(full && sound->isEnabled());
    fileSharing->setChecked(full && fileSharing->isEnabled());
    if (!full) { // Only the picture, whatever was chosen before.
        for (auto *more:{allowGamepads,allowPrivacy,allowUsb}) more->setChecked(false);
        updateMicrophones({});
    }
    if (allowLend) allowLend->setChecked(full && lending::wanted());
    shareLevel->setCurrent(control->isChecked()?fullControl:watchOnly);
}
void Home::chooseLevel(bool full) {
    QSettings().setValue("shareControl",full);
    quickLevel->setCurrent(full?fullControl:watchOnly);
    if (!busy()) setLevel(full);
}
QWidget *Home::sharePage() {
    auto *page=frame();auto *outer=column(page);
    auto *content=new QWidget;auto *v=column(content);sections.append(v);
    outer->addWidget(scrolling(content));
    auto *rescan=action(tr("Refresh"),Icon::Refresh,"quiet",Tone::Muted);
    rescan->setToolTip(tr("Look for screens and networks again"));
    connect(rescan,&QPushButton::clicked,this,&Home::refresh);
    auto *head=row(v);shareHeading=label(tr("Share this computer"),"title");
    shareHeading->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    head->addWidget(shareHeading,1);head->addWidget(rescan);
    v->addSpacing(4);v->addWidget(label(tr("Choose what the other person gets. You still decide who comes in."),"body"));v->addSpacing(18);
    auto *split=horizontal(nullptr,28);v->addLayout(split,1);shareColumns=split;
    auto *left=column(),*right=column();split->addLayout(left,1);shareDivider=line(true);split->addWidget(shareDivider);split->addLayout(right,1);
    // What they may do.
    left->addWidget(label(tr("The other person can"),"heading"));left->addSpacing(10);
    shareLevel=new Segments(tr("The other person can"),{tr("Use this computer"),tr("Only watch")});
    left->addWidget(shareLevel);left->addSpacing(12);
    connect(shareLevel->group,&QButtonGroup::idClicked,this,[this](int id){chooseLevel(id==fullControl);});
    auto option=[&](const QString &text,Icon id) {
        auto *r=row(left,11);r->addWidget(icon(id,19));
        auto *sw=new ui::Switch(text);r->addWidget(sw,1);left->addSpacing(7);return sw;
    };
    control=option(tr("Mouse and keyboard"),Icon::Mouse);control->setObjectName("allowControl");
    sound=option(tr("Sound from this computer"),Icon::Audio);
    if (!soundSupported()) {sound->setEnabled(false);sound->setToolTip(tr("This system cannot share its sound."));}
    sound->setObjectName("allowSound");
    connect(sound,&QCheckBox::toggled,this,&Home::summarizeShare);
    fileSharing=option(tr("Copy files both ways"),Icon::Folder);
    fileSharing->setObjectName("fileSharing");
    fileSharing->setToolTip(tr("Send files and folders both ways. Drop them where you want them on the remote desktop."));
    fileSharing->setAccessibleDescription(fileSharing->toolTip());
    connect(fileSharing,&QCheckBox::toggled,this,[this](bool on){
        if (on) options.tools|=Files;
        else options.tools&=~Files;
        updateShareOptions();
    });
    microphoneOptions=action(tr("Microphones off"),Icon::Microphone);
    microphoneOptions->setAccessibleName(tr("Microphone permissions"));
    auto *micMenu=new QMenu(microphoneOptions);microphoneOptions->setMenu(micMenu);
    connect(micMenu,&QMenu::aboutToShow,this,[this,micMenu]{
        fillMicMenu(micMenu,microphones,true,true,true,[this](MicSelection next){
            if (!link && pages->currentIndex()==1) updateMicrophones(next);
        });
    });
    morePermissions=action(tr("More"),Icon::Gamepad);
    morePermissions->setAccessibleName(tr("More permissions"));
    auto *moreMenu=new QMenu(morePermissions);morePermissions->setMenu(moreMenu);
    moreMenu->setToolTipsVisible(true);
    allowGamepads=moreMenu->addAction(tr("Gamepads"));
    allowGamepads->setObjectName("allowGamepads");
    allowGamepads->setToolTip(tr("Games here see the viewer’s gamepads. Works without keyboard and mouse permission."));
    allowPrivacy=moreMenu->addAction(tr("Privacy mode"));
    allowPrivacy->setObjectName("allowPrivacy");
    allowPrivacy->setToolTip(tr("The viewer can darken the displays here and block this keyboard and mouse. Needs keyboard and mouse permission."));
#ifdef Q_OS_LINUX
    // What works depends on the desktop. It is asked about the displays only when someone looks.
    const auto explain=[this]{
        allowPrivacy->setToolTip(!coverSupported()?tr("This desktop has no way to darken the displays, or to block the keyboard and mouse."):
                                 !coverDarkens()?tr("The viewer can block this keyboard and mouse. This desktop has no safe way to darken the displays."):
                                 tr("The viewer can darken the displays here and block this keyboard and mouse. Needs keyboard and mouse permission."));
    };
    connect(moreMenu,&QMenu::aboutToShow,this,explain);
    watchCover(this,[this,moreMenu,explain]{if (moreMenu->isVisible()) explain();updateMorePermissions();});
#endif
    connect(allowPrivacy,&QAction::triggered,this,[this](bool on){if (on) preparePrivacy();});
    for (auto *item:{allowGamepads,allowPrivacy}) {
        item->setCheckable(true);
        connect(item,&QAction::toggled,this,&Home::updateMorePermissions);
    }
    allowUsb=moreMenu->addAction(UsbShare::canAttach()?tr("USB devices"):tr("USB devices · not available here"));
    allowUsb->setObjectName("allowUsb");allowUsb->setCheckable(true);
    allowUsb->setToolTip(UsbShare::canAttach()?tr("The viewer may lend security keys, smart card readers, scanners and other USB devices. You approve each one."):
                                               tr("Needs a Linux or Windows computer with a USB/IP client."));
    connect(allowUsb,&QAction::toggled,this,&Home::updateMorePermissions);
    allowLend=moreMenu->addAction(tr("Camera and microphone"));
    allowLend->setObjectName("allowLend");allowLend->setCheckable(true);
    allowLend->setToolTip(tr("The viewer’s own camera and microphone work in programs here, such as video calls. Nothing here is turned on. "
                             "Needs keyboard and mouse permission."));
    connect(allowLend,&QAction::toggled,this,&Home::updateMorePermissions);
    connect(moreMenu,&QMenu::aboutToShow,this,&Home::updateMorePermissions);
    auto *more=row(left,2);more->addWidget(microphoneOptions);more->addWidget(morePermissions);more->addStretch();
    left->addSpacing(4);accessHint=label("","note");left->addWidget(accessHint);
    left->addStretch(1);left->addSpacing(14);
    optionsButton=action(tr("Session options"),Icon::Shield,"sessionOptions");optionsButton->setAccessibleName(tr("Session options"));
    optionsButton->setToolTip(tr("Chat, clipboard, files, whiteboard, recording, limits and watermark"));
    left->addWidget(optionsButton);left->addSpacing(5);
    left->addWidget(label(tr("Chat, recording, time limits and more"),"note"));
    connect(optionsButton,&QPushButton::clicked,this,[this]{
        // This one stays chosen, as it protects this computer.
        bool lock=QSettings().value("lockAfterShare",false).toBool();
        const bool personal=!team->signedIn() && !team->managed();
        configureShare(this,options,team->signedIn()?team->permissions(recipient):511,personal?&lock:nullptr);
        if (personal) QSettings().setValue("lockAfterShare",lock);
        updateShareOptions();
    });
    connect(control,&QCheckBox::toggled,this,[this](bool on){
        shareLevel->setCurrent(on?fullControl:watchOnly);
        accessHint->setText(on?tr("They can use every screen, even one you don't share."):tr("They see only the screens you select."));
        updateMorePermissions();
    });
    accessHint->setText(tr("They see only the screens you select."));
    // What they see, and how they get here.
    auto *heading=row(right);heading->addWidget(label(tr("Screens"),"heading"),1);
    selected=label("","subtle");heading->addWidget(selected);
    right->addSpacing(10);
    auto *list=new QWidget;monitorList=column(list,0,8);right->addWidget(list);
    right->addSpacing(16);
    auto *presets=row(right);auto *stream=column(nullptr,0,3);presets->addLayout(stream,1);
    stream->addWidget(label(tr("Picture"),"field"));summary=label("","subtle");stream->addWidget(summary);
    auto *edit=action(tr("Edit"),Icon::Settings);edit->setAccessibleName(tr("Edit picture settings"));presets->addWidget(edit);
    connect(edit,&QPushButton::clicked,this,[this]{showSetting(resolutions);});
    right->addSpacing(16);
    auto *network=row(right,3);network->addWidget(label(tr("How they connect"),"field"),1);
    auto *networkSettings=button(tr("Internet settings"),"link");network->addWidget(networkSettings);
    connect(networkSettings,&QPushButton::clicked,this,[this]{showSetting(internetAccess);});
    right->addSpacing(4);
    addresses=new ui::Combo;addresses->setObjectName("connection");addresses->setAccessibleName(tr("How they connect"));right->addWidget(addresses);
    networkHint=label("","note");right->addSpacing(6);right->addWidget(networkHint);
    connect(addresses,&QComboBox::currentIndexChanged,this,&Home::updateConnection);
    advance=new QCheckBox(tr("Preapprove one view-only visit"));advance->hide();right->addSpacing(8);right->addWidget(advance);
    advance->setToolTip(tr("Viewer must use an authenticator. No remote input or tools. Up to 15 minutes."));
    right->addStretch(1);
    auto *footer=new QWidget;auto *f=horizontal(footer,18);
    footers.append(f);outer->addWidget(line());outer->addWidget(footer);
    shareSummary=label("","note");f->addWidget(shareSummary,1);
    share=primary(tr("Show code"));share->setMinimumWidth(ui::dp(200));f->addWidget(share);
    connect(share,&QPushButton::clicked,this,&Home::host);
    return page;
}
QWidget *Home::sessionPage() {
    auto *page=frame();auto *split=horizontal(page,0);
    auto *form=new QWidget;sessionForm=scrolling(form);split->addWidget(sessionForm,60);
    auto *picture=new ui::Landscape;picture->setObjectName("landscape");split->addWidget(picture,40);sessionPicture=picture;
    sessionLayout=column(form);auto *v=sessionLayout;v->addStretch();
    auto *headerRow=row(v,8);sessionGraphic=icon(Icon::Shield,20,Tone::Accent);headerRow->addWidget(sessionGraphic);
    sessionLabel=label(tr("Private session"),"live");headerRow->addWidget(sessionLabel,1);
    countLabel=label("","subtle");headerRow->addWidget(countLabel);v->addSpacing(14);
    state=label("","title");state->setWordWrap(true);state->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    v->addWidget(state);v->addSpacing(8);
    detail=label("","body");v->addWidget(detail);
    auto *wait=new QProgressBar;wait->setObjectName("busy");wait->setRange(0,0);wait->setTextVisible(false);
    wait->setAccessibleName(tr("Connecting"));busyLine=wait;
    v->addSpacing(16);v->addWidget(busyLine);
    // The code, large enough to read from across a room.
    codePanel=frame("well");auto *cp=horizontal(codePanel,12);cp->setContentsMargins(20,14,14,14);
    bigCode=label("","bigCode");bigCode->setTextInteractionFlags(Qt::TextSelectableByMouse);bigCode->setFont(ui::figures(bigCode->font()));cp->addWidget(bigCode,1);
    copyCode=action(tr("Copy"),Icon::Copy,"soft");copyCode->setAccessibleName(tr("Copy code"));cp->addWidget(copyCode);
    connect(copyCode,&QPushButton::clicked,this,[this]{
        if (!desk) return;
        qApp->clipboard()->setText(Code::grouped(desk->code()));
        if (!copyCode->text().isEmpty()) copyCode->setText(tr("Copied"));copyCode->setIcon(ui::glyph(Icon::Check,Tone::OnTint));
        ui::announce(copyCode,tr("Code copied"));
        QTimer::singleShot(1800,copyCode,[this]{if (!copyCode->text().isEmpty()) copyCode->setText(tr("Copy"));copyCode->setIcon(ui::glyph(Icon::Copy,Tone::OnTint));});
    });
    v->addWidget(codePanel);
    codeText=label("","code");codeText->setAlignment(Qt::AlignCenter);codeText->setFont(ui::figures(codeText->font()));codeText->setAccessibleName(tr("Verification code"));
    codeText->hide();v->addWidget(codeText);
    inviteSteps=new QWidget;auto *steps=column(inviteSteps,0,9);
    const QStringList texts{tr("Open %1 on the other computer.").arg(product),tr("Type this code under Connect to a computer."),tr("Come back here and choose Allow.")};
    for (int i=0;i<texts.size();++i) {
        auto *r=row(steps,11);auto *number=label("","step");fillStep(number,i+1,false);
        r->addWidget(number,0,Qt::AlignTop);r->addWidget(label(texts[i],"body"),1);
    }
    v->addSpacing(16);v->addWidget(inviteSteps);
    // For an invitation in a message, or without a code.
    sessionEntry=frame("input");ui::fix(sessionEntry,0,50);auto *r=horizontal(sessionEntry,9);r->setContentsMargins(13,0,6,0);
    r->addWidget(icon(Icon::Link,18));invite=new QLineEdit;invite->setObjectName("embedded");
    invite->setReadOnly(true);invite->setAccessibleName(tr("Your private invitation"));r->addWidget(invite,1);
    invite->setEchoMode(QLineEdit::Password);
    reveal=action("",Icon::Eye,"quiet",Tone::Muted);reveal->setCheckable(true);
    reveal->setAccessibleName(tr("Reveal invitation"));reveal->setToolTip(tr("Reveal invitation"));
    connect(reveal,&QPushButton::toggled,this,[this](bool visible){
        invite->setEchoMode(visible?QLineEdit::Normal:QLineEdit::Password);invite->setCursorPosition(0);
        reveal->setIcon(ui::glyph(visible?Icon::Hide:Icon::Eye,Tone::Muted));
        reveal->setAccessibleName(visible?tr("Hide invitation"):tr("Reveal invitation"));
        reveal->setToolTip(reveal->accessibleName());
    });
    r->addWidget(reveal);v->addWidget(sessionEntry);sessionEntry->hide();
    linkRow=new QWidget;auto *lr=new Wrap(6);linkRow->setLayout(lr);
    linkHint=label(tr("Not in the same place? Send a link instead."),"subtle");lr->addWidget(linkHint);
    copyButton=action(tr("Copy link"),Icon::Link);connect(copyButton,&QPushButton::clicked,this,&Home::copy);
    lr->addWidget(copyButton);
    v->addSpacing(6);v->addWidget(linkRow);
    // The question before someone gets in.
    grantRow=new QWidget;auto *gr=column(grantRow,0,7);
    gr->addWidget(label(tr("They can"),"field"));
    grantLevel=new Segments(tr("They can"),{tr("Use this computer"),tr("Only watch")},
        {tr("They use the mouse and keyboard, and whatever else you share."),tr("They see the screen and cannot change anything.")});
    gr->addWidget(grantLevel);v->addSpacing(8);v->addWidget(grantRow);
    connect(grantLevel->group,&QButtonGroup::idClicked,this,[this](int id){
        access->setText(describeShare(id==watchOnly?shareRequest.watching():shareRequest));
    });
    v->addSpacing(10);access=label("","note");v->addWidget(access);
    alwaysAllow=new QCheckBox(tr("Always let this computer in"));
    alwaysAllow->setObjectName("alwaysAllow");alwaysAllow->hide();v->addSpacing(8);v->addWidget(alwaysAllow);
    alert=label("","note");v->addSpacing(3);v->addWidget(alert);
    forgetAccess=button(tr("Ask before it connects again"));forgetAccess->setObjectName("link");
    forgetAccess->setToolTip(tr("Remove its saved access. Next time you decide again."));
    forgetAccess->hide();v->addWidget(forgetAccess,0,Qt::AlignLeft);
    connect(forgetAccess,&QPushButton::clicked,this,&Home::forgetViewer);
    // What the person here can do while someone is in.
    sharingArea=new QWidget;auto *area=column(sharingArea,0,8);area->setContentsMargins(0,18,0,0);v->addWidget(sharingArea);
    auto *grants=new Wrap;area->addLayout(grants);
    revoke=button(tr("Switch to only watching"));revoke->hide();grants->addWidget(revoke);
    screenButton=button(tr("Add virtual screen"));screenButton->setObjectName("hostVirtualScreen");
    screenButton->hide();grants->addWidget(screenButton);
    restoreDisplays=button(tr("Restore display"));restoreDisplays->setObjectName("restoreDisplays");
    restoreDisplays->setToolTip(tr("Put back the resolution your displays had before the viewer changed it."));
    restoreDisplays->hide();grants->addWidget(restoreDisplays);
    askSwitch=button(tr("Switch sides…"));askSwitch->setObjectName("askSwitch");askSwitch->setToolTip(tr("Ask to see the screen of the other person instead."));
    askSwitch->hide();grants->addWidget(askSwitch);
    connect(askSwitch,&QPushButton::clicked,this,&Home::wantSides);
    connect(restoreDisplays,&QPushButton::clicked,this,[this]{
        if (link && !disconnecting) QMetaObject::invokeMethod(link,&Link::restoreDisplayModes);
    });
    connect(screenButton,&QPushButton::clicked,this,[this]{
        if (!link || disconnecting || screenButton->menu()) return;
        if (screenButton->text()==tr("Remove virtual screen")) QMetaObject::invokeMethod(link,[l=link]{l->removeVirtualScreen();});
        else QMetaObject::invokeMethod(link,[l=link]{l->requestVirtualScreen();});
    });
    auto *sharingTools=new Wrap;area->addLayout(sharingTools);
    sendFileButton=action(tr("Send file…"),Icon::Folder,"sendFile");
    sendFileButton->hide();sharingTools->addWidget(sendFileButton);
    connect(sendFileButton,&QPushButton::clicked,this,[this]{if (tools) tools->sendFile();});
    toolsButton=button(tr("Chat and tools"));toolsButton->hide();sharingTools->addWidget(toolsButton);
    connect(toolsButton,&QPushButton::clicked,this,[this]{if (tools) tools->present();});
    codeButton=button(tr("Shared code"));codeButton->hide();sharingTools->addWidget(codeButton);
    connect(codeButton,&QPushButton::clicked,this,[]{CodeWindow::open(nullptr);});
    revoke->setToolTip(tr("They keep seeing the screen, without mouse and keyboard, until they leave."));
    connect(revoke,&QPushButton::clicked,this,[this]{
        if (!forgetAccess->isHidden()) forgetViewer();
        if (link) {revoke->setEnabled(false);QMetaObject::invokeMethod(link,&Link::revokeControl);}
        // Everyone who came with the same link loses control with the first viewer.
        if (participants) participants->revokeLinkControl();
    });
    revokeMics=button(tr("Revoke microphone access"));revokeMics->hide();area->addWidget(revokeMics);
    connect(revokeMics,&QPushButton::clicked,this,[this]{
        if (link) {revokeMics->setEnabled(false);QMetaObject::invokeMethod(link,&Link::revokeMicrophones);}
    });
    revokeCam=button({});revokeCam->setObjectName("revokeCam");revokeCam->hide();area->addWidget(revokeCam);
    connect(revokeCam,&QPushButton::clicked,this,[this]{
        if (link) {revokeCam->setEnabled(false);QMetaObject::invokeMethod(link,&Link::revokeWebcam);}
    });
    v->addSpacing(18);auto *actions=row(v);
    viewersButton=button(tr("Viewers (1)"));ui::fix(viewersButton,0,46);viewersButton->hide();actions->addWidget(viewersButton);
    connect(viewersButton,&QPushButton::clicked,this,[this]{
        if (!participants || disconnecting) return;
        participants->showNormal();participants->raise();participants->activateWindow();
    });
    cancel=button(tr("Cancel"),"danger");ui::fix(cancel,0,46);actions->addWidget(cancel,1);
    allow=button(tr("Allow"),"primary");ui::fix(allow,0,46);actions->addWidget(allow,2);
    connect(cancel,&QPushButton::clicked,this,&Home::end);
    connect(allow,&QPushButton::clicked,this,[this]{
        if (!link || disconnecting) return;
        allow->setEnabled(false);alwaysAllow->setEnabled(false);grantRow->setEnabled(false);
        if (teamShare) return teamShare->approve();
        if (!grantsControl() && shareRequest.control) {
            // Less than this share offered, also for later visits and for those
            // who come with the same code.
            shareRequest=shareRequest.watching();
            if (groupBase.guests>0) groupBase=groupBase.watching();
            if (participants) participants->revokeLinkControl();
            pendingDevice.control=pendingDevice.files=pendingDevice.gamepads=pendingDevice.privacy=false;
            QMetaObject::invokeMethod(link,&Link::approveWatching);
        } else QMetaObject::invokeMethod(link,&Link::approve);
    });
    v->addStretch();v->addSpacing(16);v->addWidget(maker(true));
    countTimer=new QTimer(this);countTimer->setInterval(500);
    connect(countTimer,&QTimer::timeout,this,&Home::updateCountdown);
    return page;
}
// What people need here comes first. The picture takes the room that is left,
// and the code gets smaller before anything would be cut off.
void Home::fitSession() {
    const int room=pageRoom,least=ui::dp(190);
    const auto needs=[this](int size){
        if (bigCode->property("size").toInt()!=size) {bigCode->setProperty("size",size);repolish(bigCode);}
        copyCode->setText(size==2?QString():tr("Copy")); // Its icon says enough where the code needs the room.
        sessionLayout->invalidate();
        return sessionLayout->minimumSize().width()+12; // With a scroll bar beside it.
    };
    int need=0;bool picture=false;
    for (int size=0;size<2 && !picture;++size) {need=needs(size);picture=need+least<=room;}
    if (!picture) for (int size=0;size<3;++size) if ((need=needs(size))<=room) break;
    sessionPicture->setVisible(picture);
    sessionForm->setMinimumWidth(picture?need:0);
}
void Home::showCode() {
    bigCode->setText(desk?Code::grouped(desk->code()):QString());
    // Digit by digit for a screen reader, not one huge number.
    QStringList spoken;
    if (desk) for (const auto c:desk->code()) spoken.append(c);
    bigCode->setAccessibleName(tr("Your code"));bigCode->setAccessibleDescription(spoken.join(' '));
}
// Which parts of the page belong to this moment.
void Home::stage(Stage next) {
    const bool news=moment!=next;
    moment=next;
    QTimer::singleShot(0,this,&Home::receive);
    const bool inviting=next==Stage::Inviting || next==Stage::Preparing,asking=next==Stage::Asking;
    const bool personal=!team->signedIn() && !team->managed();
    codePanel->setVisible(inviting && desk);
    inviteSteps->setVisible(inviting && desk && height()>=660);
    linkRow->setVisible(next==Stage::Inviting && !invite->text().isEmpty());
    linkHint->setVisible(desk!=nullptr);
    // Without a code, the link is all there is.
    sessionEntry->setVisible(next==Stage::Inviting && !desk && !invite->text().isEmpty());
    busyLine->setVisible(next==Stage::Connecting || (next==Stage::Preparing && !desk));
    grantRow->setVisible(asking && personal && shareRequest.control);
    sharingArea->setVisible(next==Stage::Sharing);
    static_cast<Symbol *>(sessionGraphic)->setGlyph(asking?Icon::User:next==Stage::Sharing?Icon::MonitorPair:next==Stage::Connecting?Icon::Connect:Icon::Shield);
    fitSession();
    if (news && isVisible()) ui::announce(state,state->text()+". "+detail->text());
}
}
