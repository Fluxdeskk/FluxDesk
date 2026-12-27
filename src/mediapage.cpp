#include "mediapage.h"
#include "language.h"
#include "parts.h"
#include "virtualmic.h"
#include "webcam.h"
#include "whenshown.h"
#include <QApplication>
#include <QDesktopServices>
#include <QFutureWatcher>
#include <QTimer>
#include <QUrl>
#include <QtConcurrentRun>

namespace flux {
using namespace parts;
namespace {
struct Found {VirtualCamera::Setup camera;bool everywhere;QString why,input;};
}
MediaPage::MediaPage(QVBoxLayout *c):QObject(c->parentWidget()) {
    auto *lend=new ui::Switch(QString());
    lend->setChecked(lending::wanted());lend->setObjectName("lendMedia");lend->setAccessibleName(tr("Let them use their camera and microphone here"));
    lend->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(lend,44,30);
    c->addWidget(option(tr("Let them use their camera and microphone here"),
        tr("For people who may use the mouse and keyboard. Their camera and microphone then work in programs on this computer, such as video calls."),lend));
    connect(lend,&QCheckBox::clicked,this,[this](bool on){lending::setWanted(on);emit lendingChanged();});
    first=lend;
    c->addWidget(line());
    const auto row=[&](Row &r,const QString &name,const char *id){
        r.change=button(tr("Set up"));r.change->setObjectName(id);r.change->setAccessibleName(name);r.change->hide();
        c->addWidget(option(name,{},r.change));
        r.state=label(tr("Looking…"),"note");r.state->setWordWrap(true);r.state->setProperty("part",QString(id)+"State");
        c->addWidget(r.state);
    };
    row(camera,VirtualCamera::label(),"cameraSetup");
    c->addWidget(line());
    row(microphone,tr("Microphone for programs here"),"microphoneSetup");
    c->addWidget(line());
    auto *there=label(tr("When you connect to another computer"),"heading");
    there->setWordWrap(true);c->addWidget(there);
    c->addWidget(label(tr("Turn your camera or microphone on in the menu of the session. That is remembered for each computer. "
                          "Your camera is only on while a program there uses it, and a badge shows it."),"note"));
    connect(camera.change,&QPushButton::clicked,this,[this]{
        if (camera.ready) work(camera,[](QString *why){return VirtualCamera::tearDown(why);},tr("The camera was not removed: %1."));
        else work(camera,[](QString *why){return VirtualCamera::setUp(why);},tr("The camera was not set up: %1."));
    });
    connect(microphone.change,&QPushButton::clicked,this,[this]{
#ifdef Q_OS_MACOS
        const bool on=!microphone.ready;
        work(microphone,[on](QString *why){return VirtualMicrophone::installDriver(on,why);},
             on?tr("The microphone was not set up: %1."):tr("The microphone was not removed: %1."));
#else
        QDesktopServices::openUrl(QUrl("https://vb-audio.com/Cable/"));
#endif
    });
    // Whatever was installed meanwhile shows when someone comes back to this page.
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState now){
        if (now==Qt::ApplicationActive && first->isVisible()) look();
    });
    new WhenShown(first,this,[this]{look();});
}
void MediaPage::look() {
    if (camera.busy || microphone.busy) return;
    auto *search=new QFutureWatcher<Found>(this);
    connect(search,&QFutureWatcherBase::finished,this,[this,search]{
        search->deleteLater();
        if (camera.busy || microphone.busy) return;
        const auto found=search->result();
        camera.ready=found.everywhere;
        camera.state->setText(found.everywhere?tr("Ready. Programs here can choose it."):
            found.camera==VirtualCamera::Setup::Impossible?tr("Not possible here: %1.").arg(found.why):
            found.camera==VirtualCamera::Setup::Done?tr("Ready for programs that find cameras through PipeWire. Set it up to have it in every program."):
#ifdef Q_OS_MACOS
            tr("Set it up once. macOS then asks you to allow it in System Settings."));
#else
            tr("Set it up once. It asks for an administrator."));
#endif
        camera.change->setText(camera.ready?tr("Remove"):tr("Set up"));
        camera.change->setVisible(found.camera!=VirtualCamera::Setup::Impossible);camera.change->setEnabled(true);
        microphone.ready=!found.input.isEmpty();
        microphone.state->setText(microphone.ready?tr("Ready. Choose “%1” as the microphone in a program here.").arg(found.input):
#ifdef Q_OS_MACOS
            tr("Set it up once. It asks for an administrator, and sound stops for a moment."));
        const bool ours=found.input==VirtualMicrophone::driverInput();
        microphone.change->setText(ours?tr("Remove"):tr("Set up"));
        microphone.change->setVisible(VirtualMicrophone::carriesDriver() && (ours || !microphone.ready));
#elif defined(Q_OS_WIN)
            tr("Windows needs a virtual audio cable for this. VB-CABLE is one, and its maker asks for a donation. It is found by itself once installed."));
        microphone.change->setText(tr("Get VB-CABLE"));
        microphone.change->setVisible(!microphone.ready);
#else
            tr("Install pactl from PulseAudio or PipeWire for this."));
        microphone.change->hide();
#endif
        microphone.change->setEnabled(true);
    });
    search->setFuture(QtConcurrent::run([]{
        Found f{};
        f.camera=VirtualCamera::setup(&f.why);f.everywhere=VirtualCamera::complete();
        f.input=VirtualMicrophone::input();
        return f;
    }));
}
void MediaPage::work(Row &row,std::function<bool(QString *)> what,const QString &failed) {
    row.busy=true;row.change->setEnabled(false);
    row.state->setText(tr("Waiting for your approval…"));
    struct Outcome {bool ok;QString why;};
    auto *run=new QFutureWatcher<Outcome>(this);
    connect(run,&QFutureWatcherBase::finished,this,[this,run,&row,failed]{
        run->deleteLater();
        const auto outcome=run->result();
        row.busy=false;row.change->setEnabled(true);
        if (outcome.ok) look();
        else row.state->setText(failed.arg(outcome.why));
    });
    run->setFuture(QtConcurrent::run([what=std::move(what)]{Outcome o{};o.ok=what(&o.why);return o;}));
}
}
