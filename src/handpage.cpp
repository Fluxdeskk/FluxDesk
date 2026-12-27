// Hand control in Settings: the switch, what happens right now, and what fits
// the person. There is no camera picture on purpose.
#include "handpage.h"
#include "handcontrol.h"
#include "handmodel.h"
#include "language.h"
#include "parts.h"
#include "whenshown.h"
#include <QComboBox>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QTimer>

namespace flux {
using namespace parts;
namespace {
QString megabytes(qint64 bytes) {return QLocale().toString(bytes/1e6,'f',1);}
ui::Switch *toggle(const QString &name,const char *id,bool on) {
    auto *s=new ui::Switch(QString());
    s->setChecked(on);s->setObjectName(id);s->setAccessibleName(name);
    s->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(s,44,30);
    return s;
}
// A slider with a word at each end.
QWidget *slider(const QString &name,const char *id,const QString &low,const QString &high,int value,std::function<void(int)> done) {
    auto *all=new QWidget;auto *c=column(all,0,2);
    auto *s=new QSlider(Qt::Horizontal);
    s->setObjectName(id);s->setAccessibleName(name);s->setAccessibleDescription(low+" – "+high);
    s->setRange(0,100);s->setSingleStep(5);s->setPageStep(10);s->setValue(value);
    s->setFocusPolicy(Qt::StrongFocus);ui::fix(s,210,26);
    c->addWidget(s);
    auto *ends=horizontal(nullptr,8);c->addLayout(ends);
    ends->addWidget(label(low,"subtle"));ends->addStretch();ends->addWidget(label(high,"subtle"));
    QObject::connect(s,&QSlider::valueChanged,s,[done=std::move(done)](int v){done(v);});
    all->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);
    return all;
}
}
HandPage::HandPage(HandControl *hands,QVBoxLayout *c) : QObject(hands),hands(hands) {
    power=toggle(tr("Control the pointer with your hand"),"handControl",HandControl::wanted());
    c->addWidget(option(tr("Control the pointer with your hand"),
        tr("Point at the screen with your index finger. Pictures are never shown, saved or sent."),power));
    connect(power,&QCheckBox::clicked,this,[hands](bool on){hands->setWanted(on);});
    // What happens now.
    card=frame("well");auto *v=column(card,14,8);c->addWidget(card);
    auto *top=horizontal(nullptr,12);v->addLayout(top);
    auto *words=column(nullptr,0,2);top->addLayout(words,1);
    title=label({},"rowTitle");title->setObjectName("rowTitle");title->setWordWrap(true);words->addWidget(title);
    detail=label({},"note");words->addWidget(detail);
    action=button({});action->setObjectName("handAction");top->addWidget(action,0,Qt::AlignVCenter);
    connect(action,&QPushButton::clicked,this,[this]{
        if (this->hands->state()==HandControl::State::Downloading) {power->setChecked(false);return this->hands->setWanted(false);}
        this->hands->help();
    });
    bar=new QProgressBar;bar->setObjectName("handProgress");bar->setRange(0,1000);bar->setAccessibleName(tr("Download"));v->addWidget(bar);
    // Written out, since there is nothing to look at while trying them.
    c->addWidget(line());
    c->addWidget(label(tr("Gestures"),"heading"));
    const std::pair<QString,QString> gestures[]={
        {tr("Move"),tr("Hold up your index finger and move it. Only this finger moves the pointer. Slow movements are finer.")},
        {tr("Click"),tr("Touch your thumb with your index finger.")},
        {tr("Double click"),tr("Touch your thumb with your ring finger, with the other fingers up. Or click twice quickly.")},
        {tr("Right click"),tr("Touch your thumb with your middle finger, with the other fingers up.")},
        {tr("Drag"),tr("Keep your thumb and index finger together and move your hand.")},
        {tr("Scroll"),tr("Hold up your index and middle fingers. Raise them to scroll up and lower them to scroll down. The further, the faster.")},
        {tr("Pause"),tr("Make a fist or lower your hand. Your mouse always goes first.")}};
    for (const auto &[name,how]:gestures) {
        auto *r=horizontal(nullptr,12);
        auto *n=label(name,"rowTitle");n->setWordWrap(false);ui::fix(n,110,0);
        r->addWidget(n,0,Qt::AlignTop);r->addWidget(label(how,"note"),1);
        c->addLayout(r);
    }
    c->addWidget(line());
    const auto now=hands->choices();
    const auto change=[hands](auto &&how){auto all=hands->choices();how(all);hands->choose(all);};
    c->addWidget(option(tr("Speed"),tr("How far the pointer goes when your finger moves."),
        slider(tr("Speed"),"handSpeed",tr("Slow"),tr("Fast"),now.speed,[change](int n){change([n](auto &a){a.speed=n;});})));
    c->addWidget(option(tr("Steadiness"),tr("Steady hides a shaking hand. Quick follows without delay."),
        slider(tr("Steadiness"),"handCalm",tr("Quick"),tr("Steady"),now.calm,[change](int n){change([n](auto &a){a.calm=n;});})));
    c->addWidget(option(tr("Click distance"),tr("How close your fingers must come for a click."),
        slider(tr("Click distance"),"handTouch",tr("Touching"),tr("Near"),now.touch,[change](int n){change([n](auto &a){a.touch=n;});})));
    c->addWidget(line());
    auto *side=new Segments(tr("Hand"),{tr("Either"),tr("Left"),tr("Right")});side->setObjectName("handSide");ui::fix(side,230,40);
    side->setCurrent(int(now.side));
    connect(side->group,&QButtonGroup::idClicked,this,[change](int id){change([id](auto &a){a.side=hand::Tracker::Side(id);});});
    c->addWidget(option(tr("Hand"),tr("Which hand moves the pointer."),side));
    cameras=new ui::Combo;cameras->setObjectName("handCamera");cameras->setAccessibleName(tr("Camera"));
    cameras->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(cameras,210,0);
    c->addWidget(option(tr("Camera"),tr("Best above or below the screen, about an arm away."),cameras));
    connect(cameras,&QComboBox::activated,this,[this,change]{const auto id=cameras->currentData().toByteArray();change([id](auto &a){a.camera=id;});});
    // Looking for cameras starts parts of the system that nothing else here needs.
    new WhenShown(cameras,this,[this]{
        connect(&CameraFeed::shared(),&CameraFeed::camerasChanged,this,&HandPage::fillCameras);
        fillCameras();
    });
    const auto add=[&](const QString &name,const QString &hint,const char *id,bool on,bool HandControl::Choices::*what){
        auto *s=toggle(name,id,on);
        c->addWidget(option(name,hint,s));
        connect(s,&QCheckBox::clicked,this,[change,what](bool v){change([=](auto &a){a.*what=v;});});
    };
    add(tr("Double click with the ring finger"),{},"handDoubleClick",now.doubleClick,&HandControl::Choices::doubleClick);
    add(tr("Right click with the middle finger"),{},"handRightClick",now.rightClick,&HandControl::Choices::rightClick);
    add(tr("Scroll with two fingers"),{},"handScroll",now.scroll,&HandControl::Choices::scroll);
    add(tr("Reverse scrolling"),tr("Raise your fingers to scroll down."),"handReversed",now.reversed,&HandControl::Choices::reversed);
    add(tr("Swap left and right"),tr("For a camera that already shows you as in a mirror."),"handMirrored",now.mirrored,&HandControl::Choices::mirrored);
    remove=button({},"link");remove->setObjectName("handRemove");c->addWidget(remove,0,Qt::AlignLeft);
    connect(remove,&QPushButton::clicked,this,[hands]{hands->model()->remove();});
    connect(hands,&HandControl::changed,this,&HandPage::tell);
    connect(hands->model(),&HandModel::changed,this,&HandPage::tell);
    tell();
}
void HandPage::fillCameras() {
    const auto chosen=hands->choices().camera;
    const QSignalBlocker block(cameras);
    cameras->clear();cameras->addItem(tr("Automatic"),QByteArray());
    for (const auto &c:CameraFeed::cameras()) cameras->addItem(c.name,c.id);
    int at=cameras->findData(chosen);
    if (at<0) {cameras->addItem(tr("Chosen camera (not connected)"),chosen);at=cameras->count()-1;}
    cameras->setCurrentIndex(at);
}
void HandPage::tell() {
    using S=HandControl::State;
    const auto *model=hands->model();
    const auto state=hands->state();
    {const QSignalBlocker block(power);power->setChecked(HandControl::wanted());}
    QString head,text,doing;
    switch (state) {
    case S::Off:
        if (!model->ready()) {
            head=tr("Off");
            text=tr("The first time, this downloads %1 MB from Google. After that it works without internet.").arg(megabytes(model->size()));
        }
        break;
    case S::NeedsModel: head=tr("The download is not finished");text=tr("%1 of %2 MB are here.").arg(megabytes(model->received()),megabytes(model->size()));doing=tr("Download");break;
    case S::Downloading: head=tr("Downloading what recognizes your hand");text=tr("%1 of %2 MB. It turns on by itself when this is done.").arg(megabytes(model->received()),megabytes(model->size()));doing=tr("Cancel");break;
    case S::Checking: head=tr("Checking the download");text=tr("This takes a moment.");break;
    case S::DownloadFailed: head=tr("Could not download it");text=model->problem();doing=tr("Try again");break;
    case S::NotHere: head=tr("Not possible in this session");text=tr("Wayland does not let apps move the pointer. Sign in with X11 to use hand control.");break;
    case S::NeedsAccess: head=tr("Allow this app to move the pointer");text=tr("Turn it on under Accessibility in System Settings. This continues by itself.");doing=tr("Open settings");break;
    case S::Starting: head=tr("Starting the camera");text=hands->camera();break;
    case S::NoCamera: head=tr("No camera found");text=tr("Connect one. It starts by itself.");break;
    case S::CameraDenied: head=tr("The camera is not allowed");text=tr("Allow this app to use the camera in your system's privacy settings.");if (CameraFeed::canOpenSettings()) doing=tr("Open settings");break;
    case S::CameraBusy: head=tr("The camera gives no picture");
        text=tr("Another app may be using it, or its cover is closed. This keeps trying.");
        if (CameraFeed::canOpenSettings()) text+=" "+tr("Also check that your system allows apps to use the camera.");
        break;
    case S::Broken: head=tr("Something is wrong with the download");text=tr("Get it again to use hand control.");doing=tr("Download");break;
    case S::Looking: head=tr("Ready");text=tr("Hold up your index finger to take the pointer.");break;
    case S::Following: head=hands->rightHand()?tr("Following your right hand"):tr("Following your left hand");text=tr("Touch your thumb with your index finger to click.");break;
    case S::Holding: head=tr("Fingers together");text=tr("Move to drag, or open them to let go.");break;
    case S::Scrolling: head=tr("Scrolling");text=tr("Raise or lower your two fingers.");break;
    case S::Resting: head=tr("Paused by your fist");text=tr("Hold up your index finger to go on.");break;
    case S::MouseInUse: head=tr("Your mouse has the pointer");text=tr("Your hand takes over again when it rests.");break;
    }
    const bool loading=state==S::Downloading || state==S::Checking || (state==S::DownloadFailed && model->received()>0);
    card->setVisible(!head.isEmpty());
    if (title->text()!=head) {title->setText(head);if (title->isVisible() && state<S::Looking) ui::announce(card,head);}
    detail->setText(text);detail->setVisible(!text.isEmpty());
    action->setText(doing);action->setVisible(!doing.isEmpty());
    bar->setVisible(loading);
    // What has really arrived, never more.
    bar->setRange(0,state==S::Checking?0:1000);
    if (state!=S::Checking) {
        bar->setValue(int(1000*model->received()/model->size()));
        bar->setFormat(QString("%1 %").arg(int(100*model->received()/model->size())));
    }
    remove->setVisible(state==S::Off && (model->ready() || model->received()>0));
    remove->setText(tr("Remove the download (%1 MB)").arg(megabytes(model->ready()?model->size():model->received())));
}
}
