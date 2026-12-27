#include "home.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include "hostcontrol.h"
#include "participants.h"
#include "sharedinput.h"
#include "team.h"
#include "workspace.h"
#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

// What the host shows of administrator access: the question for the person
// there, and a notice in front of everything while it is on. The viewer's side
// is in elevationmenu.cpp. See elevation.h.
namespace flux {
namespace {
namespace W=ElevationWire;
// Nobody should overlook it. Closing it ends administrator access.
class ElevationNotice final : public QWidget {
public:
    const Link *const session;
    ElevationNotice(const Link *link,const QString &who,std::function<void()> end) : session(link),stop(std::move(end)) {
        setObjectName("elevationNotice");setWindowTitle(tr("Administrator access"));
        setWindowFlag(Qt::WindowStaysOnTopHint);setAttribute(Qt::WA_ShowWithoutActivating);setAttribute(Qt::WA_DeleteOnClose);
        auto *rows=new QVBoxLayout(this);rows->setContentsMargins(20,18,20,18);rows->setSpacing(8);
        auto *title=new QLabel(tr("Administrator access is on"));title->setObjectName("heading");rows->addWidget(title);
        auto *text=new QLabel(tr("%1 can also use programs that run as administrator on this computer. Windows prompts stay out of reach. It ends with the session.").arg(who));
        text->setObjectName("body");text->setWordWrap(true);text->setTextFormat(Qt::PlainText);rows->addWidget(text);
        auto *row=new QHBoxLayout;rows->addLayout(row);row->addStretch();
        auto *button=new QPushButton(tr("End administrator access"));button->setObjectName("danger");
        button->setAutoDefault(false);button->setCursor(Qt::PointingHandCursor);row->addWidget(button);
        connect(button,&QPushButton::clicked,this,&QWidget::close);
        setFixedWidth(440);adjustSize();
        if (auto *screen=QGuiApplication::primaryScreen()) {
            const auto area=screen->availableGeometry();
            move(area.center().x()-width()/2,area.top()+24);
        }
    }
    // It ended some other way.
    void dismiss() {stop={};close();}
private:
    void closeEvent(QCloseEvent *event) override {
        if (auto end=std::exchange(stop,{})) end();
        QWidget::closeEvent(event);
    }
    std::function<void()> stop;
};
// Only the notice of that session. False if it had none, so it was not on.
bool dismiss(QPointer<QWidget> &notice,const Link *link) {
    auto *open=static_cast<ElevationNotice *>(notice.data());
    if (!open || open->session!=link) return false;
    open->dismiss();
    notice.clear();
    Workspace::log("Administrator access","Ended");
    return true;
}
}

// The name the person here knows the viewer by. Viewers choose their own.
QString Home::viewerName(bool start) const {
    auto name=!visitor.isEmpty()?visitor:pendingDevice.name;
    if (name.isEmpty() && teamShare) name=team->member(recipient)["name"].toString();
    name=name.simplified().left(60);
    return !name.isEmpty()?name:start?tr("The viewer"):tr("the viewer");
}
// With keyboard and mouse control, from a FluxDesk without administrator
// rights. Everyone's input would go through the helper, so it ends when
// another viewer joins, or a browser guest gains control (see ElevationBar).
void Home::offerElevation(const Config &cfg) {
    if (!link || !cfg.control || !elevationSupported()) return;
#ifdef Q_OS_WIN
    QMetaObject::invokeMethod(link,[l=link,owner=quintptr(winId())]{
        l->enableElevation([owner](std::function<void(Elevation::Event)> tell,AdminAccountPtr account){return elevateInput(owner,std::move(tell),std::move(account));},true);
    });
#endif
    if (participants) connect(participants.get(),&Participants::changed,this,[this,l=link](int others){
        if (others && l==link) QMetaObject::invokeMethod(l,&Link::endElevation);
    });
}
void Home::watchElevation() {
    connect(link,&Link::elevationRequested,this,[this,l=link](const QString &account){
        if (disconnecting || l!=link) return;
        if (participants && participants->count()) {
            alert->setText(tr("A viewer asked for administrator access. It is not allowed while other viewers are connected."));
            qCInfo(lcAccess)<<"Refused a request for administrator access, because other viewers are connected.";
            QMetaObject::invokeMethod(l,[l]{l->answerElevation(false);});
            return;
        }
        // Remote input waits while the question is open, so that the viewer cannot answer it.
        auto input=sharedInput;
        if (input) input->pause(true,SharedInput::Pause::Request);
        const auto who=viewerName(false);
        auto *box=new QMessageBox(QMessageBox::Question,QString::fromUtf8(brand::name),
            tr("Allow %1 to use programs that run as administrator?").arg(who),QMessageBox::Yes|QMessageBox::No,this);
        box->setObjectName("elevationRequest");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setDefaultButton(QMessageBox::No);
        box->button(QMessageBox::Yes)->setText(tr("Allow"));
        box->button(QMessageBox::No)->setText(tr("Don’t allow"));
        // The name of an account comes from the viewer. The whole one, unless it is longer than any that people have.
        const auto shown=account.size()>120?account.left(60)+QChar(0x2026)+account.right(59):account;
        const auto next=account.isEmpty()?tr("Windows asks for an administrator next."):
            tr("%1 typed the password of this administrator account: %2\nWindows may ask you once more. Choose Yes there. It needs no password from you.").arg(who,shown);
        box->setInformativeText(next+"\n\n"+tr("Until you end it, %1 can also use programs here "
            "that run as administrator, such as installers and system settings. Windows prompts stay out of reach. It ends with "
            "the session.\n\nWithout an answer within 30 seconds, it is not allowed.").arg(who));
        // The name comes from the viewer.
        for (auto *label:box->findChildren<QLabel *>()) label->setTextFormat(Qt::PlainText);
        connect(l,&Link::finished,box,&QDialog::reject);
        connect(l,&Link::elevationSettled,box,&QDialog::reject);
        connect(box,&QDialog::finished,this,[input]{if (input) input->pause(false,SharedInput::Pause::Request);});
        // Input from elsewhere, such as a browser guest's, waits too. Lowered once, however the question goes.
        hostQuestion(true);
        auto lower=[open=std::make_shared<bool>(true)]{if (std::exchange(*open,false)) hostQuestion(false);};
        connect(box,&QDialog::finished,box,lower);
        connect(box,&QObject::destroyed,lower);
        connect(box,&QDialog::finished,l,[l](int result){l->answerElevation(result==QMessageBox::Yes);});
        if (isHidden() || isMinimized()) showNormal();
        box->open();box->raise();box->activateWindow();qApp->alert(box);
    });
    connect(link,&Link::elevationChanged,this,[this,l=link](int answer){
        if (l!=link || answer==W::Asking || answer==W::Busy || answer==W::Unavailable) return;
        if (answer==W::Checking) {
            alert->setText(tr("Windows checks the account that %1 typed. If it asks you, choose Yes.").arg(viewerName(false)));
            return;
        }
        if (answer==W::Starting) {
            alert->setText(tr("Approve the Windows prompt as an administrator to give %1 administrator access.").arg(viewerName(false)));
            return;
        }
        if (answer==W::On) {
            alert->setText(tr("%1 has administrator access. End it in the notice at the top of the screen.").arg(viewerName(true)));
            if (auto *open=static_cast<ElevationNotice *>(elevationNotice.data())) {
                if (open->session==l) return;
                open->dismiss();
            }
            auto *notice=new ElevationNotice(l,viewerName(true),[this,l]{if (l==link) QMetaObject::invokeMethod(l,&Link::endElevation);});
            elevationNotice=notice;
            notice->show();
            Workspace::log("Administrator access","On for "+viewerName(false));
            return;
        }
        dismiss(elevationNotice,l);
        alert->setText(answer==W::Declined?tr("Administrator access was not allowed."):
            answer==W::Cancelled?tr("The Windows prompt was cancelled. Administrator access is off."):
            answer==W::Failed?tr("Administrator access could not start. Keep FluxScreen.exe beside FluxDesk."):
            answer==W::Released?tr("%1 ended administrator access.").arg(viewerName(true)):
            answer==W::Lost?tr("Administrator access ended because its helper stopped."):
            answer==W::Wrong?tr("The account that %1 typed was wrong. Administrator access is off.").arg(viewerName(false)):
            answer==W::NoAdministrator?tr("The account that %1 typed is not an administrator here. Administrator access is off.").arg(viewerName(false)):
            answer==W::Refused?tr("Windows does not let the account that %1 typed sign in here. Administrator access is off.").arg(viewerName(false)):
            answer==W::ServiceOff?tr("The Windows service Secondary Logon is off, so other accounts can't be used here. Administrator access is off."):
            answer==W::Later?tr("There were too many wrong accounts. Administrator access is off."):
            tr("Administrator access has ended."));
    });
    connect(link,&Link::finished,this,[this,l=link]{dismiss(elevationNotice,l);});
}
}
