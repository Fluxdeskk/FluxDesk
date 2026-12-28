#include "updatewindow.h"
#include "language.h"
#include "brandinfo.h"
#include "design.h"
#include "home.h"
#include "participants.h"
#include "managed.h"
#include "log.h"
#include "sshwindow.h"
#include "team.h"
#include "viewingsession.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>
namespace flux {
namespace {
using State=Update::State;
constexpr char returnKey[]="updateReturn"; // The saved computer to connect to again, and since when.
QString product() {return QCoreApplication::applicationName();}
QString here() {return QCoreApplication::applicationVersion();}
QString megabytes(qint64 bytes) {return QString::number(bytes/1e6,'f',bytes<9950000?1:0);}
QLabel *text(const char *name,bool wraps=true) {
    auto *l=new QLabel;
    l->setObjectName(name);l->setTextFormat(Qt::PlainText);l->setWordWrap(wraps);
    return l;
}
QPushButton *button(const QString &name,const char *style="") {
    auto *b=new QPushButton;
    b->setObjectName(style);b->setAccessibleDescription(name);b->setCursor(Qt::PointingHandCursor);b->setAutoDefault(false);
    return b;
}
}
int UpdateWindow::progress(const Update &u) {
    switch (u.state()) {
    case State::Downloading: return qMax(0,u.percent())*88/100;
    case State::Verifying: return 90;
    case State::Preparing: return 94;
    case State::Ready: case State::Installing: return 98;
    case State::Restarting: return 100;
    default: return 0;
    }
}
QString UpdateWindow::summary(const Update &u) {
    if (u.where().held && !u.working()) return tr("Restore version");
    switch (u.state()) {
    case State::Available: return tr("Update available");
    case State::Downloading: case State::Verifying: case State::Preparing: return QString("Updating · %1%").arg(progress(u));
    case State::Ready: return u.where().way==Update::Way::Flatpak?tr("Update ready"):tr("Restart to update");
    case State::Installing: case State::Restarting: return tr("Restarting…");
    case State::Failed: return Update::newer(u.release().version,here())?tr("Update stopped"):QString();
    default: return {};
    }
}
UpdateWindow::UpdateWindow(Update *owner,QWidget *parent):QDialog(parent),update(owner) {
    setObjectName("updateWindow");setWindowTitle(product()+" · Updates");
    setWindowFlag(Qt::WindowContextHelpButtonHint,false);
    setMinimumWidth(560);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(26,24,26,22);v->setSpacing(0);
    auto *head=new QHBoxLayout;head->setSpacing(16);v->addLayout(head);
    auto *tile=new QLabel;tile->setPixmap(mark().pixmap(QSize(48,48),devicePixelRatio()));
    head->addWidget(tile,0,Qt::AlignTop);
    auto *words=new QVBoxLayout;words->setSpacing(4);head->addLayout(words,1);
    words->addWidget(title=text("title"));words->addWidget(about=text("note"));
    v->setSpacing(16);
    v->addWidget(course=new QWidget);
    auto *c=new QVBoxLayout(course);c->setContentsMargins(0,2,0,0);c->setSpacing(7);
    auto *line=new QHBoxLayout;c->addLayout(line);
    line->addWidget(step=text("field",false),1);line->addWidget(share=text("subtle",false));
    c->addWidget(bar=new QProgressBar);bar->setTextVisible(false);bar->setRange(0,100);bar->setAccessibleName(tr("Progress of the update"));
    c->addWidget(detail=text("note"));
    v->addWidget(problem=text("warning"));
    v->addWidget(notes=new QTextBrowser,1);
    notes->setOpenExternalLinks(true);notes->setMinimumHeight(170);notes->setAccessibleName(tr("What is new"));
    notes->document()->setDocumentMargin(12);
    v->addWidget(calm=text("note"));
    auto *by=text("maker");by->setText(brand::madeBy());v->addWidget(by);
    auto *row=new QHBoxLayout;row->setSpacing(9);v->addLayout(row);
    automatic=new QCheckBox(tr("Check automatically"));automatic->setObjectName("automaticUpdates");
    automatic->setToolTip(tr("Asks GitHub for the newest version a few times a day. Nothing is installed before you choose Update."));
    row->addWidget(automatic);row->addStretch(1);
    row->addWidget(web=button(tr("Download page")));row->addWidget(cancel=button(tr("Cancel")));row->addWidget(go=button(tr("Continue"),"primary"));
    web->setText(tr("Download page"));go->setDefault(true);
    connect(automatic,&QCheckBox::toggled,this,[](bool on){Update::setAutomatic(on);});
    connect(web,&QPushButton::clicked,this,[this]{QDesktopServices::openUrl(QUrl(update->page()));});
    connect(cancel,&QPushButton::clicked,this,[this]{if (update->working()) update->cancel();else close();});
    connect(go,&QPushButton::clicked,this,&UpdateWindow::primary);
    connect(update,&Update::changed,this,&UpdateWindow::refresh);
    refresh();go->setFocus();
}
void UpdateWindow::fit() {
    layout()->activate();
    const int needed=layout()->totalHeightForWidth(width());
    if (needed!=minimumHeight()) setMinimumHeight(needed);
    if (!isMaximized() && !isFullScreen() && (height()<needed || notes->isHidden())) resize(width(),needed);
}
void UpdateWindow::resizeEvent(QResizeEvent *event) {
    QDialog::resizeEvent(event);
    if (event->size().width()!=event->oldSize().width()) fit();
}
void UpdateWindow::primary() {
    if (update->where().held) return update->putBack();
    const bool fresh=Update::newer(update->release().version,here());
    if (update->where().way==Update::Way::ByHand && fresh) {QDesktopServices::openUrl(QUrl(update->page()));return;}
    switch (update->state()) {
    case State::Available: return update->install();
    case State::Failed: return fresh && !update->release().package.isEmpty()?update->install():update->check();
    case State::Ready:
        if (update->where().way!=Update::Way::Flatpak) return update->restartNow();
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(update->packageFile()))) QDesktopServices::openUrl(QUrl(update->page()));
        return;
    default: return update->check();
    }
}
void UpdateWindow::refresh() {
    const auto &u=*update;
    const auto state=u.state();
    const auto &next=u.release();
    const bool fresh=Update::newer(next.version,here()),byHand=u.where().way==Update::Way::ByHand;
    const bool flatpak=u.where().way==Update::Way::Flatpak,working=u.working();
    const auto version=product()+" "+next.version;
    QString heading,below,doing,more,reassure,label=tr("Check again"),stop=tr("Close");
    bool ready=true,wait=false;
    switch (state) {
    case State::Idle: case State::Checking:
        heading=state==State::Idle?tr("Updates"):tr("Looking for updates…");below=tr("You have version %1.").arg(here());
        ready=state==State::Idle;wait=!ready;label=tr("Check for updates");
        break;
    case State::Current:
        heading=u.outcome().updatedFrom.isEmpty()?tr("%1 is up to date").arg(product()):tr("Updated to %1").arg(here());
        below=u.outcome().updatedFrom.isEmpty()?tr("You have version %1, the newest one.").arg(here()):
            tr("You had version %1 before. Your settings, saved devices and permissions are as you left them.").arg(u.outcome().updatedFrom);
        break;
    case State::Available:
        heading=tr("%1 is available").arg(version);
        below=tr("You have version %1.").arg(here())+(next.size && !byHand?" "+tr("The download is %1 MB.").arg(megabytes(next.size)):QString());
        label=byHand?tr("Open download page"):tr("Update now");stop=tr("Later");
        reassure=byHand?tr("%1 Download the new version there and put it in the place of this one. Your settings stay.").arg(u.where().why):
            tr("%1 keeps working while it updates, and restarts once at the end when nobody is connected. Your settings, saved devices and permissions stay as they are.").arg(product());
        if (!u.where().writable && !byHand) reassure+=tr(" This copy is in a protected folder, so your system asks for an administrator once.");
        if (u.where().foreign) reassure+=tr(" This copy is not from a release. The official version is installed next to it and updates itself from then on.");
#ifdef Q_OS_MACOS
        if (!u.where().origin.isEmpty()) reassure+=tr(" The new version goes to the Applications folder, where it can update itself.");
        // The permissions belong to whoever signed the app.
        if (u.where().foreign) reassure+=tr(" macOS then asks for Screen Recording and Accessibility again. Update when you can reach this Mac's screen without %1.").arg(product());
#endif
        break;
    case State::Downloading: case State::Verifying: case State::Preparing:
        heading=tr("Updating to %1").arg(version);below=tr("You have version %1.").arg(here());
        label=tr("Update now");ready=false;stop=tr("Cancel");
        reassure=tr("You can close this window and keep working. The update goes on, and the badge at the top brings this window back.");
        if (state==State::Verifying) {doing=tr("Checking the download");more=tr("Comparing it with the checksum of the release.");}
        else if (state==State::Preparing) {doing=tr("Preparing the new version");more=tr("Unpacking it and trying whether it starts on this computer.");}
        else if (u.waiting()) {doing=tr("Waiting for the connection");more=tr("The download continues by itself where it stopped.");}
        else {
            doing=tr("Downloading");
            if (u.received()) more=next.size?tr("%1 of %2 MB").arg(megabytes(u.received()),megabytes(next.size)):tr("%1 MB").arg(megabytes(u.received()));
            if (u.speed()>1000) {
                more+=tr(" · %1 MB/s").arg(u.speed()/1e6,0,'f',1);
                const auto left=next.size?qint64((next.size-u.received())/u.speed()):0;
                if (left>1) more+=left<90?tr(" · about %1 s left").arg(left):tr(" · about %1 min left").arg((left+30)/60);
            }
            if (more.isEmpty()) more=tr("Connecting to GitHub.");
        }
        break;
    case State::Ready:
        heading=tr("%1 is ready").arg(version);
        if (flatpak) {
            below=tr("Your software center installs it.");label=tr("Open in software center");stop=tr("Close");
            reassure=tr("Choose Install or Update there, then open %1 again. Your settings stay as they are.").arg(product());
        } else {
            below=tr("Everything is prepared. Only a short restart is left.");
            doing=u.where().writable?tr("Waiting until nobody is connected"):tr("Waiting for you");
            more=u.where().writable?tr("%1 restarts by itself as soon as no session, invitation or question is open.").arg(product()):
                tr("Your system asks for an administrator first, so %1 waits until you choose Restart now.").arg(product());
            label=tr("Restart now");stop=tr("Cancel");
            reassure=tr("Restarting now ends open sessions. Computers with saved access connect again by themselves after a few seconds. "
                     "Someone who came with an invitation needs a new one.");
        }
        break;
    case State::Installing: case State::Restarting:
        heading=tr("Updating to %1").arg(version);below=tr("One moment.");ready=false;label=tr("Restart now");
        doing=state==State::Installing?tr("Replacing the earlier version"):tr("Restarting");
        more=tr("%1 is back in a few seconds. If the new version does not start, the earlier one returns by itself.").arg(product());
        break;
    case State::Failed:
        heading=fresh?tr("The update did not finish"):tr("Could not look for updates");
        below=tr("You have version %1, and it keeps working.").arg(here());label=tr("Try again");
        break;
    }
    if (u.where().held && !working) {
        heading=tr("Put version %1 back").arg(here());
        below=tr("The update did not start on this computer, so the earlier version runs from the folder where it was kept.");
        reassure=tr("An administrator has to move it back to its place once. Until then it works as usual, and your settings are unchanged.");
        label=tr("Put it back");stop=tr("Later");ready=true;wait=false;doing.clear();more.clear();
    }
    title->setText(heading);about->setText(below);
    step->setText(doing);share->setText(doing.isEmpty()?QString():QString("%1%").arg(progress(u)));
    detail->setText(more);
    bar->setRange(0,wait?0:100);bar->setValue(progress(u));
    for (auto *w:QList<QWidget *>{step,share,detail}) w->setVisible(!doing.isEmpty());
    course->setVisible(wait || !doing.isEmpty());
    problem->setText(u.problem());problem->setVisible(!u.problem().isEmpty());
    calm->setText(reassure);calm->setVisible(!reassure.isEmpty());
    if (shownNotes!=next.notes) notes->setMarkdown(shownNotes=next.notes);
    notes->setVisible(!next.notes.isEmpty() && (fresh || (state==State::Current && !u.outcome().updatedFrom.isEmpty())));
    go->setText(label);go->setEnabled(ready);
    cancel->setText(stop);cancel->setEnabled(!working || state==State::Downloading || state==State::Ready);
    web->setVisible(state==State::Failed && fresh && !byHand);
    {const QSignalBlocker block(automatic);automatic->setChecked(Update::automatic());}
    fit();
}

// ----------------------------------------------------------------- in the app
void Home::openUpdates() {
    if (!updateWindow) {
        // Its own window, so that it also shows while this one waits in the tray.
        updateWindow=new UpdateWindow(updates);
        updateWindow->setAttribute(Qt::WA_DeleteOnClose);
        connect(this,&QObject::destroyed,updateWindow,[w=updateWindow.data()]{delete w;});
    }
    updateWindow->showNormal();updateWindow->raise();updateWindow->activateWindow();
    const auto state=updates->state();
    if (updates->where().held) return;
    if (state==State::Idle || (state==State::Current && updates->outcome().updatedFrom.isEmpty())) updates->check();
}
void Home::showUpdates() {
    auto words=UpdateWindow::summary(*updates);
    auto tone=updates->state()==State::Failed?ui::Tone::Danger:ui::Tone::Accent;
    QString hint=tr("Open the progress of the update");
    if (updates->state()==State::Available) hint=tr("%1 %2 is available. Click to see what is new.").arg(qApp->applicationName(),updates->release().version);
    if (words.isEmpty() && accessBehind) {
        words=tr("Finish update");
        hint=tr("Access before sign-in still uses the earlier version. Click to update it too.");
    } else if (words.isEmpty() && justUpdated) {
        words=tr("Updated to %1").arg(here());tone=ui::Tone::Positive;hint=tr("Click to see what is new");
    }
    updateBadge->setProperty("words",words);updateBadge->setToolTip(words+". "+hint);updateBadge->setVisible(!words.isEmpty());
    updateBadge->setIcon(ui::glyph(tone==ui::Tone::Positive?ui::Icon::Check:tone==ui::Tone::Danger?ui::Icon::Alert:ui::Icon::Refresh,tone));
    fitUpdateBadge();
    if (trayUpdates) trayUpdates->setText(words.isEmpty() || justUpdated?tr("Check for updates…"):words+"…");
    if (tray) tray->setToolTip(words.isEmpty() || justUpdated || accessBehind?tr("%1 - Available to allowed devices").arg(qApp->applicationName()):qApp->applicationName()+" - "+words);
}
// Only its icon where the toolbar has no room for the words.
void Home::fitUpdateBadge() {
    if (updateBadge->isHidden()) return;
    updateBadge->setText(updateBadge->property("words").toString());
    if (bar->layout()->totalMinimumSize().width()>bar->width()) updateBadge->setText({});
}
void Home::startUpdates() {
    connect(updates,&Update::found,this,[this]{
#ifndef Q_OS_MACOS // It would ask for the permission to notify.
        if (tray && tray->isVisible() && QSystemTrayIcon::supportsMessages())
            tray->showMessage(tr("%1 %2 is available").arg(qApp->applicationName(),updates->release().version),tr("Click to see what is new and to update."),mark());
#endif
    });
    connect(updates,&Update::restarting,this,&Home::leaveForUpdate);
    const auto last=updates->outcome();
    if (!last.failed.isEmpty()) showNotice(tr("%1 %2 did not start on this computer, so version %3 is back. Your settings are unchanged.").arg(qApp->applicationName(),last.failed,here()));
    if (!last.updatedFrom.isEmpty()) {
        justUpdated=true;
        QTimer::singleShot(10*60*1000,this,[this]{justUpdated=false;showUpdates();});
        returnAfterUpdate();
    }
    // Only an administrator can update the part that answers before sign-in.
    QTimer::singleShot(5000,this,&Home::checkAccessVersion);
    // The event loop runs and the window stands, so the version before this one can go.
    QTimer::singleShot(1500,this,[]{Handover::settled();});
    updates->start([this]{return internetAccess->isChecked();},
                   [this]{return !busy() && sessions.isEmpty() && SshWindow::windows().isEmpty() && field->text().isEmpty() && !QApplication::activeModalWidget() && !QApplication::activePopupWidget();});
    showUpdates();
}
void Home::checkAccessVersion() {
#if defined(Q_OS_WIN) || defined(FLUX_LOGIN_AGENT)
    auto *work=new QFutureWatcher<bool>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work]{
        work->deleteLater();
        accessBehind=work->result();
        showUpdates();
        // Until someone has done it in Startup and sign-in.
        if (accessBehind) QTimer::singleShot(30000,this,&Home::checkAccessVersion);
    });
    work->setFuture(QtConcurrent::run([]{
#ifdef Q_OS_WIN
        const auto access=Unattended::status();
        return (access.serving() || access.answersTeam()) && !access.silent && !access.current;
#else
        const auto access=LoginWindow::status();
        return access.serving() && !access.current;
#endif
    }));
#endif
}
void Home::leaveForUpdate() {
    beforeQuit(); // With the windows as they are now.
    QSettings prefs;
    prefs.remove(returnKey);
    for (auto *client:sessions) if (!client->computer.isEmpty() && !client->ending())
        prefs.setValue(returnKey,QStringList{QString::fromLatin1(client->computer.toHex()),QString::number(QDateTime::currentSecsSinceEpoch())});
    // Its viewer waits for this computer instead of taking the end for final.
    const bool visited=(link && hosting) || (participants && participants->saved());
    if (link && hosting) QMetaObject::invokeMethod(link,[l=link]{l->leave();});
    if (participants) participants->leave();
    Handover::giveSecrets();
    // A held copy only goes back to its place. There is nothing new to watch.
    Handover::arm(updates->where(),updates->release().version,!isVisible(),!updates->where().held);
    // Not quit(), which asks the windows and would only send this one to the tray.
    QTimer::singleShot(visited?400:50,qApp,[]{QCoreApplication::exit(0);});
}
// The saved computer that was open when someone chose Restart now.
void Home::returnAfterUpdate() {
    QSettings prefs;
    const auto kept=prefs.value(returnKey).toStringList();
    prefs.remove(returnKey);
    const auto key=QByteArray::fromHex(kept.value(0).toLatin1());
    const auto age=QDateTime::currentSecsSinceEpoch()-kept.value(1).toLongLong();
    if (key.isEmpty() || age<0 || age>600 || busy() || team->signedIn() || team->managed()) return;
    for (const auto &device:Saved::devices(false)) if (device.key==key) {
        Comeback next;
        next.device=device;next.until=micros()+5*60*1000000ll;
        comeback=std::move(next);
        return showReturn();
    }
}
}
