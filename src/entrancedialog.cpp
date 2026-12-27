// Settings → Access → Connect by address: the permanent password of this
// computer, the Tailscale accounts that need none, and what both allow.
#include "home.h"
#include "awake.h"
#include "entrance.h"
#include "language.h"
#include "log.h"
#include "managed.h"
#include "parts.h"
#include "startup.h"
#include "tailscale.h"
#include "unattended.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QtConcurrentRun>

namespace flux {
using namespace parts;
namespace {
// Where others find this computer, the likeliest address first.
QStringList ownAddresses() {
    QStringList near,over;
    for (const auto &a:Places::adapters()) {
        const auto text=a.ip.toString();
        if (Places::tailscale(a.ip)) {if (a.ip.protocol()==QAbstractSocket::IPv4Protocol) over.append(text);}
        else if (a.ip.protocol()==QAbstractSocket::IPv4Protocol && Places::direct(a.ip) && !a.broadcast.isNull()) near.append(text);
    }
    return (near.mid(0,3)+over).mid(0,4);
}
class EntranceDialog final : public QDialog {
public:
    EntranceDialog(QWidget *parent,bool team,std::function<void(bool)> changed):QDialog(parent),changed(std::move(changed)),before(Entrance::settings()) {
        setObjectName("entranceDialog");setWindowTitle(tr("Connect by address"));setMinimumWidth(ui::dp(480));
        auto *all=column(this,0,0);
        auto *inside=new QWidget;auto *v=column(inside,22,14);
        auto *area=new QScrollArea;area->setWidgetResizable(true);area->setFrameShape(QFrame::NoFrame);area->setWidget(inside);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);all->addWidget(area,1);
        v->addWidget(label(tr("Connect by address"),"heading"));
        const auto places=ownAddresses();
        v->addWidget(label(places.isEmpty()?tr("This computer has no address on a private network right now."):
            tr("On another computer, type one of these under Connect to a computer: %1").arg(places.join(" · ")),"note"));
        auto *reach=label(tr("It works on the same network, on Tailscale and through other VPNs. The internet gets no answer."),"subtle");
        reach->setWordWrap(true);v->addWidget(reach);
        v->addWidget(line());

        usePassword=new ui::Switch({});usePassword->setObjectName("usePassword");usePassword->setChecked(before.password.valid());
        v->addWidget(option(tr("Permanent password"),tr("Whoever knows it can connect when nobody is here. After five wrong tries the wait gets longer each time."),usePassword));
        passwordPart=new QWidget;auto *p=column(passwordPart,0,8);
        auto *line1=row(p,8);
        password=new QLineEdit;password->setObjectName("newPassword");password->setAccessibleName(tr("New password"));
        password->setInputMethodHints(Qt::ImhSensitiveData|Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase);password->setMinimumHeight(ui::dp(38));
        password->setPlaceholderText(before.password.valid()?tr("Leave empty to keep the present one"):tr("At least %1 characters").arg(Entrance::shortest));
        line1->addWidget(password,1);
        auto *suggest=button(tr("Suggest one"),"soft");suggest->setObjectName("suggestPassword");line1->addWidget(suggest);
        judged=label("","note");p->addWidget(judged);
        v->addWidget(passwordPart);

        const bool tailscale=!Tailscale::program().isEmpty() || !before.accounts.isEmpty();
        accountPart=new QWidget;auto *t=column(accountPart,0,8);
        t->addWidget(line());
        useAccounts=new ui::Switch({});useAccounts->setObjectName("useAccounts");useAccounts->setChecked(!before.accounts.isEmpty());
        t->addWidget(option(tr("Tailscale accounts without a password"),tr("FluxDesk asks Tailscale on this computer whose computer it is that connects."),useAccounts));
        accounts=new QLineEdit(before.accounts.join(", "));accounts->setObjectName("accounts");accounts->setAccessibleName(tr("Accounts"));
        accounts->setPlaceholderText("name@example.com, other@example.com");accounts->setMinimumHeight(ui::dp(38));
        t->addWidget(accounts);
#ifdef Q_OS_WIN
        t->addWidget(label(tr("Before anyone signs in to Windows, Tailscale is connected only if “Run unattended” is on in its menu."),"note"));
#elif defined(Q_OS_MACOS)
        t->addWidget(label(tr("At the login window only the password works, as the Tailscale app does not run there."),"note"));
#endif
        accountPart->setVisible(tailscale);v->addWidget(accountPart);

        v->addWidget(line());
        rights=new QWidget;auto *r=column(rights,0,8);
        r->addWidget(label(tr("Who comes in this way can"),"field"));
        const auto right=[&](const QString &text,const char *name,bool on,const QString &hint={}) {
            auto *box=new QCheckBox(text);box->setObjectName(name);box->setChecked(on);box->setToolTip(hint);r->addWidget(box);
            return box;
        };
        control=right(tr("Use the mouse and keyboard"),"enterControl",before.control);
        clipboard=right(tr("Share the clipboard"),"enterClipboard",before.clipboard);
        files=right(tr("Copy files both ways"),"enterFiles",before.files);
        modes=right(tr("Change the resolution"),"enterModes",before.displayChanges);
        power=right(tr("Restart and shut down this computer"),"enterPower",before.powerControls);
        gamepads=right(tr("Use gamepads"),"enterGamepads",before.gamepads);
        privacy=right(tr("Darken the screens here while connected"),"enterPrivacy",before.privacy);
        v->addWidget(rights);
        v->addWidget(label(tr("Access before sign-in uses this too, once you set it up or update it under Startup and sign-in."),"note"));
        if (team) v->addWidget(label(tr("While you are signed in to a workspace, only its people can connect. This applies again once you use Personal."),"note"));
        v->addStretch();

        auto *foot=new QWidget;auto *f=column(foot,0,0);f->addWidget(line());
        problem=label("","error");problem->hide();problem->setContentsMargins(22,10,22,0);f->addWidget(problem);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);buttons->setContentsMargins(22,12,22,16);f->addWidget(buttons);
        save=buttons->button(QDialogButtonBox::Save);save->setText(tr("Save"));save->setObjectName("primary");
        all->addWidget(foot);
        connect(buttons,&QDialogButtonBox::accepted,this,&EntranceDialog::keep);
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        connect(usePassword,&QCheckBox::toggled,this,[this](bool on){refresh();if (on) password->setFocus();});
        connect(useAccounts,&QCheckBox::toggled,this,[this](bool on){
            if (on && accounts->text().trimmed().isEmpty()) {
                // Most people mean their own computers.
                Tailscale::look(this,[this](const Tailscale::Network &network){
                    if (accounts->text().trimmed().isEmpty() && Entrance::account(network.account)) accounts->setText(network.account);
                });
                accounts->setFocus();
            }
            refresh();
        });
        connect(control,&QCheckBox::toggled,this,[this]{refresh();});
        connect(password,&QLineEdit::textChanged,this,[this]{judge();});
        connect(suggest,&QPushButton::clicked,this,[this,suggest]{
            password->setText(Entrance::suggestion());
            QApplication::clipboard()->setText(password->text());
            suggest->setText(tr("Copied"));
            QTimer::singleShot(1800,suggest,[suggest]{suggest->setText(tr("Suggest one"));});
        });
        refresh();judge();
        ui::fitHeight(this);
        resize(width(),qMin(ui::dp(720),inside->sizeHint().height()+foot->sizeHint().height()+4));
    }
private:
    void judge() {
        const auto text=password->text();
        const auto weak=text.isEmpty()?QString():Entrance::weakness(text);
        judged->setObjectName(weak.isEmpty()?"note":"warning");repolish(judged);
        judged->setText(!weak.isEmpty()?weak:!text.isEmpty()?tr("Good. Write it down, as it is not shown again."):
            before.password.valid()?tr("A new one signs out every computer that came in with the present one."):
            tr("Only what is needed to check it stays on this computer, never the password."));
        problem->hide();
    }
    void refresh() {
        passwordPart->setVisible(usePassword->isChecked());
        accounts->setVisible(useAccounts->isChecked());
        const bool any=usePassword->isChecked() || useAccounts->isChecked();
        rights->setEnabled(any);
        for (auto *box:{clipboard,files,modes,power,gamepads,privacy}) box->setEnabled(any && control->isChecked());
        problem->hide();
    }
    void complain(const QString &text,QWidget *where) {
        problem->setText(text);problem->show();ui::announce(problem,text);
        where->setFocus();
    }
    void keep() {
        auto next=before;
        next.control=control->isChecked();next.clipboard=clipboard->isChecked();next.files=files->isChecked();next.displayChanges=modes->isChecked();
        next.powerControls=power->isChecked();next.gamepads=gamepads->isChecked();next.privacy=privacy->isChecked();
        next.accounts.clear();
        if (useAccounts->isChecked()) {
            for (auto name:accounts->text().split(',',Qt::SkipEmptyParts)) {
                name=name.trimmed().toLower();
                if (name.isEmpty() || next.accounts.contains(name)) continue;
                if (!Entrance::account(name)) return complain(tr("%1 is not the account of a person on Tailscale. They look like name@example.com.").arg(name),accounts);
                if (next.accounts.size()==Entrance::mostAccounts) return complain(tr("Choose at most %1 accounts.").arg(Entrance::mostAccounts),accounts);
                next.accounts.append(name);
            }
            if (next.accounts.isEmpty()) return complain(tr("Type the account, or turn this off."),accounts);
        }
        const auto text=password->text();
        if (!usePassword->isChecked()) {next.password={};return finish(next);}
        if (text.isEmpty()) {
            if (!before.password.valid()) return complain(tr("Type a password, or turn it off."),password);
            return finish(next);
        }
        if (const auto weak=Entrance::weakness(text);!weak.isEmpty()) return complain(weak,password);
        // This takes a moment on purpose.
        save->setEnabled(false);save->setText(tr("Saving…"));
        auto *work=new QFutureWatcher<Pake::Record>(this);
        connect(work,&QFutureWatcherBase::finished,this,[this,work,next]() mutable {
            work->deleteLater();
            save->setEnabled(true);save->setText(tr("Save"));
            next.password=work->result();
            if (!next.password.valid()) return complain(tr("The password could not be saved. This needs 64 MB of free memory."),password);
            finish(next);
        });
        work->setFuture(QtConcurrent::run([text]{return Pake::record(text);}));
    }
    void finish(const Entrance::Settings &next) {
        if (!Entrance::save(next)) return complain(tr("The settings could not be saved. See the log for the reason."),save);
        qCInfo(lcAccess)<<"Connecting by address is"<<(next.open()?"on":"off")<<"with"<<(next.password.valid()?"a password":"no password")<<"and"
                        <<next.accounts.size()<<"Tailscale account(s).";
        const bool different=before.pack()!=next.pack();
        password->clear();
        accept();
        changed(different);
    }
    std::function<void(bool)> changed;
    const Entrance::Settings before;
    ui::Switch *usePassword,*useAccounts;
    QWidget *passwordPart,*accountPart,*rights;
    QLineEdit *password,*accounts;
    QLabel *judged,*problem;
    QPushButton *save;
    QCheckBox *control,*clipboard,*files,*modes,*power,*gamepads,*privacy;
};
}
void Home::openEntrance() {
    if (entranceDialog) {entranceDialog->raise();entranceDialog->activateWindow();return;}
    auto *dialog=new EntranceDialog(this,team->signedIn(),[this](bool different){
        if (!different) return;
        Workspace::log("Changed connecting by address",Entrance::settings().open()?"On":"Off");
        // Whoever came in with what no longer holds leaves as well, as others may know the old password.
        if (link && moment==Stage::Sharing && pendingDevice.byItself) {
            const auto now=Saved::devices(true);
            if (std::none_of(now.begin(),now.end(),[this](const Saved::Device &d){return d.key==pendingDevice.key;})) end();
        }
        // Without an administrator, access before sign-in can only end. The old password does so now.
        stopListeners();refreshDevices();listenForSaved();
        remindOfAccess();
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    entranceDialog=dialog;
    dialog->open();
}
// Whoever may connect here changed, and only an administrator can let them in before anyone signs in.
void Home::remindOfAccess() {
    if (!Startup::accessDiffers()) return;
    // While the other process answers in place of this one, it goes by what it was given.
    const bool closed=served && Entrance::settings().open() && Unattended::status().entrance!=Unattended::mark(Entrance::settings());
    showNotice(closed?tr("Nobody can connect by address until an administrator approves the change for access before sign-in."):
                      tr("Who may connect without asking changed. For access before sign-in, an administrator has to approve it."),true);
    offerRemedy(tr("Open settings"),[this]{showSetting(startup);});
}
}
