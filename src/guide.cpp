#include "guide.h"
#include "language.h"
#include "brandinfo.h"
#include "link.h"
#include "log.h"
#include "parts.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDrag>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QProgressBar>
#include <QSettings>
#include <QTimer>
#include <QtConcurrentRun>

extern "C" int fx_check(int options,const std::atomic<quint8> *cancel,quint32 *trip);

namespace flux {
using namespace parts;
namespace {
const QString product=QString::fromUtf8(brand::name);
constexpr int opened=900; // Reopening takes a moment, not an hour.
// The app as a file. The lists in Privacy & Security take it when it is dropped on them.
class AppFile final : public QLabel {
public:
    AppFile() {
        setObjectName("appFile");setCursor(Qt::OpenHandCursor);ui::fix(this,38,38);
        const auto file=bundle();
        setPixmap((file.isEmpty()?flux::mark():QFileIconProvider().icon(QFileInfo(file))).pixmap(QSize(38,38),devicePixelRatioF()));
        setAccessibleName(tr("Icon of %1, to drag").arg(product));
    }
protected:
    void mousePressEvent(QMouseEvent *event) override {from=event->position().toPoint();}
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!(event->buttons()&Qt::LeftButton) || (event->position().toPoint()-from).manhattanLength()<QApplication::startDragDistance()) return;
        const auto file=bundle();
        if (file.isEmpty()) return;
        auto *data=new QMimeData;data->setUrls({QUrl::fromLocalFile(file)});
        auto *drag=new QDrag(this);drag->setMimeData(data);drag->setPixmap(pixmap());drag->setHotSpot(rect().center());
        drag->exec(Qt::CopyAction);
    }
private:
    // Empty for a build without one, which can't be on the list.
    static QString bundle() {
        QDir at(QCoreApplication::applicationDirPath());
        return at.cdUp() && at.cdUp() && at.dirName().endsWith(".app")?at.path():QString();
    }
    QPoint from;
};
}
#ifndef Q_OS_MACOS
bool SystemAccess::allowed(Part) {return true;}
void SystemAccess::request(Part,QObject *,std::function<void(Step)> done) {done(Step::Page);}
void SystemAccess::counts(QObject *,std::function<void(bool)> done) {done(true);}
int SystemAccess::answer(int,char **) {return -1;}
void SystemAccess::letQuit(QWidget *) {}
#endif
void SystemAccess::remember(bool control) {
    QSettings().setValue("guide/resume",QDateTime::currentSecsSinceEpoch()*2+int(control));
}
bool SystemAccess::reopening() {
    const auto at=QSettings().value("guide/resume").toLongLong()/2;
    return at && qAbs(QDateTime::currentSecsSinceEpoch()-at)<opened;
}
bool SystemAccess::resumes() {
    const bool recent=reopening();
    QSettings().remove("guide/resume");
    return recent && allowed(Screen);
}
bool AccessGuide::needed(bool control) {
    return !skip && (!SystemAccess::allowed(SystemAccess::Screen) || (control && !SystemAccess::allowed(SystemAccess::Control)));
}
AccessGuide::AccessGuide(bool control,QWidget *parent):QDialog(parent),control(control) {
    setWindowTitle(tr("Allow %1 on this Mac").arg(product));setObjectName("accessGuide");
    ui::fix(this,480,0);
    auto *v=column(this,24,0);
    auto *title=label(tr("One step before you share"),"title");title->setWordWrap(true);v->addWidget(title);v->addSpacing(6);
    v->addWidget(label(tr("macOS asks you to allow this once. Turn %1 on in each window that opens. This page notices by itself.").arg(product),"body"));
    v->addSpacing(18);
    auto add=[&](SystemAccess::Part part,Icon glyph,const QString &name,const QString &why) {
        auto *card=frame("well");auto *r=horizontal(card,13);r->setContentsMargins(14,13,12,13);
        r->addWidget(tile(glyph,38,20),0,Qt::AlignTop);
        auto *words=column(nullptr,0,3);r->addLayout(words,1);
        words->addWidget(label(name,"rowTitle"));
        auto *hint=label(why,"note");words->addWidget(hint);
        auto *state=label("","good");words->addWidget(state);
        auto *step=label("","step");
        auto *open=button(tr("Open settings"),"soft");open->setAccessibleName(tr("Open settings for %1").arg(name));
        r->addWidget(open);r->addWidget(step);
        connect(open,&QPushButton::clicked,this,[this,at=int(rows.size())]{ask(at);});
        v->addWidget(card);v->addSpacing(10);
        rows.append({part,step,state,hint,open,why});
    };
    add(SystemAccess::Screen,Icon::Monitor,tr("Show this screen"),tr("In System Settings it is called Screen Recording."));
    if (control) add(SystemAccess::Control,Icon::Mouse,tr("Use the mouse and keyboard"),tr("In System Settings it is called Accessibility."));
    missing=frame("well");auto *m=horizontal(missing,13);m->setContentsMargins(14,11,12,11);
    m->addWidget(new AppFile);
    auto *drop=column(nullptr,0,3);m->addLayout(drop,1);
    drop->addWidget(label(tr("Not on the list?"),"rowTitle"));
    drop->addWidget(label(tr("Drag this icon into the list."),"note"));
    v->addWidget(missing);v->addSpacing(12);
    v->addWidget(label(tr("If macOS offers to quit and reopen %1, choose that. You can continue right after.").arg(product),"note"));
    v->addSpacing(18);
    auto *actions=row(v,8);
    if (control) {
        lesser=button(tr("Only let them watch"));actions->addWidget(lesser);
        connect(lesser,&QPushButton::clicked,this,[this]{less=true;accept();});
    }
    actions->addStretch();
    auto *no=button(tr("Cancel"));actions->addWidget(no);connect(no,&QPushButton::clicked,this,&QDialog::reject);
    done=button(tr("Continue"),"primary");done->setDefault(true);actions->addWidget(done);
    connect(done,&QPushButton::clicked,this,&QDialog::accept);
    // Quitting closes this too, and then the next start goes on from here.
    connect(this,&QDialog::finished,this,[this]{if (!quits) QSettings().remove("guide/resume");});
    qApp->installEventFilter(this);
    watch=new QTimer(this);watch->start(700);
    connect(watch,&QTimer::timeout,this,&AccessGuide::refresh);
    refresh();
}
void AccessGuide::showEvent(QShowEvent *event) {
    QDialog::showEvent(event);
    SystemAccess::letQuit(this);
}
bool AccessGuide::eventFilter(QObject *object,QEvent *event) {
    if (object==qApp && event->type()==QEvent::Quit) {
        quits=true;
        // Something may still object to it.
        QTimer::singleShot(10000,this,[this]{quits=false;});
    }
    return QDialog::eventFilter(object,event);
}
void AccessGuide::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event->type()!=QEvent::ActivationChange || !isActiveWindow() || !asked || reopens || SystemAccess::allowed(SystemAccess::Screen)) return;
    // Back from the settings. Whoever chose Later there finds the way on here.
    SystemAccess::counts(this,[this](bool yes){
        if (yes && !SystemAccess::allowed(SystemAccess::Screen)) tell(0,SystemAccess::Step::Reopen);
    });
}
void AccessGuide::ask(int row) {
    SystemAccess::remember(control);
    const auto part=rows[row].part;
    if (part==SystemAccess::Screen && reopens) {
        quits=true;
        return QCoreApplication::exit(Language::changed);
    }
    asked=asked || part==SystemAccess::Screen;
    rows[row].open->setEnabled(false);
    SystemAccess::request(part,this,[this,row](SystemAccess::Step step){
        rows[row].open->setEnabled(true);
        tell(row,step);refresh();
    });
}
void AccessGuide::tell(int row,SystemAccess::Step step) {
    auto &r=rows[row];
    const bool again=step==SystemAccess::Step::Reopen;
    if (again) {
        reopens=true;
        r.open->setText(tr("Reopen %1").arg(product));r.open->setAccessibleName(r.open->text());
    }
    r.hint->setText(again?tr("Allowed. Reopen %1 to use it.").arg(product):
                    step==SystemAccess::Step::Question?tr("macOS asks in a small window. Choose Open System Settings there, then turn %1 on.").arg(product):
                    tr("Turn %1 on in the list.").arg(product));
    ui::announce(this,r.hint->text());
    // Longer texts take more lines, and the window does not grow by itself.
    QTimer::singleShot(0,this,[this]{layout()->activate();adjustSize();});
}
void AccessGuide::refresh() {
    bool all=true,news=false;
    for (int i=0;i<rows.size();++i) {
        auto &r=rows[i];
        const bool on=SystemAccess::allowed(r.part);
        all=all && on;
        news=news || (on && !r.open->isHidden());
        r.open->setVisible(!on);r.step->setVisible(on);
        r.step->setAlignment(Qt::AlignCenter);ui::fix(r.step,28,28);setFlag(r.step,"done",true);mark(r.step,Icon::Check);
        r.state->setText(on?tr("Allowed"):"");r.state->setVisible(on);
        if (on && !r.why.isEmpty()) r.hint->setText(r.why);
    }
    if (lesser) lesser->setVisible(!all && SystemAccess::allowed(SystemAccess::Screen));
    done->setEnabled(all);missing->setVisible(!all);
    if (news) {
        ui::announce(this,all?tr("Everything is allowed. Choose Continue."):tr("Allowed. One more to go."));
        raise();activateWindow();
    }
    if (all) {watch->stop();done->setFocus();}
}
ConnectionCheck::ConnectionCheck(RelayAccess relays,bool sharing,QWidget *parent):QDialog(parent),relays(relays),sharing(sharing) {
    setWindowTitle(tr("Connection check"));setObjectName("connectionCheck");
    ui::fix(this,480,0);
    auto *v=column(this,24,0);
    headline=label("","title");headline->setWordWrap(true);v->addWidget(headline);v->addSpacing(6);
    advice=label("","body");v->addWidget(advice);v->addSpacing(16);
    auto *bar=new QProgressBar;bar->setObjectName("busy");bar->setRange(0,0);bar->setTextVisible(false);bar->setAccessibleName(tr("Checking"));
    busy=bar;v->addWidget(busy);
    auto *card=frame("well");auto *list=column(card,16,14);
    for (int i=0;i<3;++i) {
        auto *r=row(list,12);
        auto *mark=label("","step");ui::fix(mark,28,28);mark->setAlignment(Qt::AlignCenter);r->addWidget(mark,0,Qt::AlignTop);
        auto *words=column(nullptr,0,2);r->addLayout(words,1);
        auto *text=label("","rowTitle"),*note=label("","note");words->addWidget(text);words->addWidget(note);
        lines.append({mark,text,note});
    }
    v->addSpacing(4);v->addWidget(card);v->addSpacing(18);
    auto *actions=row(v,8);actions->addStretch();
    again=button(tr("Check again"));actions->addWidget(again);connect(again,&QPushButton::clicked,this,&ConnectionCheck::run);
    auto *close=button(tr("Done"),"primary");close->setDefault(true);actions->addWidget(close);connect(close,&QPushButton::clicked,this,&QDialog::accept);
    run();
}
ConnectionCheck::~ConnectionCheck() {if (stop) stop->store(1);}
void ConnectionCheck::run() {
    if (stop) stop->store(1);
    stop=std::make_shared<std::atomic<quint8>>(quint8(0));
    headline->setText(tr("Checking your connection…"));advice->setText(tr("This takes a few seconds."));
    busy->show();again->setEnabled(false);
    const QStringList names{tr("This computer is on a network"),tr("The internet works"),tr("Direct connections work")};
    for (int i=0;i<lines.size();++i) {
        lines[i].mark->setText("…");setFlag(lines[i].mark,"done",false);lines[i].text->setText(names[i]);lines[i].note->setText({});lines[i].note->hide();
    }
    auto *watcher=new QFutureWatcher<Result>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,mine=stop]{
        watcher->deleteLater();
        if (!mine->load()) conclude(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([relays=relays,mine=stop]{
        Result r;
        for (const auto &net:QNetworkInterface::allInterfaces()) {
            if (!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
            for (const auto &entry:net.addressEntries()) r.network=r.network || !entry.ip().isLinkLocal();
        }
        quint32 trip=0;
        Link::hear();
        const int found=r.network?fx_check(Link::savedOptions(Link::directOnly()?RelayAccess::Disabled:relays),mine.get(),&trip):0;
        r.asked=found>=0;
        r.reachable=found>0 && found&1;r.direct=found>0 && found&2;r.captive=found>0 && found&4;r.trip=int(trip);
        return r;
    }));
}
QString ConnectionCheck::summary(const Result &r) {
    if (!r.network) return tr("This computer is offline");
    if (!r.asked) return tr("Ready on this network");
    if (r.captive) return tr("This network wants you to sign in");
    if (!r.reachable) return tr("Ready on this network only");
    return r.direct?tr("Everything is ready"):tr("Ready, over a relay");
}
void ConnectionCheck::conclude(const Result &r) {
    busy->hide();again->setEnabled(true);
    headline->setText(summary(r));
    advice->setText(!r.network?tr("Connect to Wi-Fi or plug in a network cable, then check again."):
        !r.asked?tr("Internet connections are off, so only computers on the same network can connect. You can turn them on in Settings, Connection."):
        r.captive?tr("Open a web page in your browser and sign in to this network, as in a hotel or café. Then check again."):
        !r.reachable?tr("The internet did not answer. Computers on the same network can still connect. Check your internet connection or a firewall, then check again."):
        r.direct?tr("Other computers can reach this one from any network."):
                 tr("Other computers can reach this one from any network. This network blocks direct connections, so the picture takes a detour and may be a little slower."));
    auto set=[&](int i,int good,const QString &text,const QString &note) {
        setFlag(lines[i].mark,"done",good>0);mark(lines[i].mark,good>0?Icon::Check:good<0?Icon::Close:Icon::Minus);
        lines[i].text->setText(text);lines[i].note->setText(note);lines[i].note->setVisible(!note.isEmpty());
    };
    set(0,r.network?1:-1,r.network?tr("This computer is on a network"):tr("No network"),"");
    set(1,!r.asked?0:r.reachable?1:-1,!r.asked?tr("Internet connections are off"):r.reachable?tr("The internet works"):tr("The internet does not answer"),
        r.reachable && r.trip?tr("The nearest connection service answers in %1 ms.").arg(r.trip):QString());
    set(2,!r.reachable?0:r.direct?1:0,r.direct?tr("Direct connections work"):r.reachable?tr("Direct connections are blocked here"):tr("Direct connections were not checked"),
        r.reachable && !r.direct?tr("This works too. A relay carries the encrypted picture instead."):QString());
    qCInfo(lcApp).noquote()<<"Connection check:"<<summary(r)+"."<<"Network"<<r.network<<"service"<<r.reachable<<"direct"<<r.direct
                           <<"sign-in page"<<r.captive<<"nearest"<<r.trip<<"ms.";
    ui::announce(this,headline->text()+". "+advice->text());
    ui::fitHeight(this);
    emit finishedChecking();
}
}
