// Connecting to a computer by its address, letting others do so here, and the
// person's own computers on Tailscale. See knock.h, reception.h and entrance.h.
#include "halls.h"
#include "home.h"
#include "participants.h"
#include "code.h"
#include "computers.h"
#include "language.h"
#include "log.h"
#include "managed.h"
#include "parts.h"
#include "reception.h"
#include "tailscale.h"
#include "team.h"
#include "viewingsession.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QtConcurrentRun>

namespace flux {
using namespace parts;
namespace {
QString pauseText(int seconds) {
    if (seconds<=90) return tr("Try again in a minute.");
    return tr("Try again in %1 minutes.").arg((seconds+59)/60);
}
}

// ------------------------------------------------------------------- there
void Home::joinAddress(const Places::Typed &place,const QString &name) {
    if (busy()) return;
    if (team->signedIn() || team->managed()) return openWorkspace();
    lastAttempt=[this,place,name]{joinAddress(place,name);};
    online=false;
    if (pages->currentIndex()!=3) previous=0;
    stopListeners();presence->cancel();
    knock=std::make_unique<Knock>();
    knockName=name.isEmpty()?place.text():name;
    enterSession();
    stage(Stage::Connecting);
    status(tr("Looking for %1").arg(knockName),tr("This takes a few seconds."));
    qCInfo(lcApp).noquote()<<"Looks for the computer at"<<place.text()+".";
    connect(knock.get(),&Knock::answered,this,&Home::addressAnswered);
    connect(knock.get(),&Knock::failed,this,&Home::addressFailed);
    connect(knock.get(),&Knock::digits,this,[this](const QString &digits){
        sessionLabel->setText(tr("Almost there"));
        status(tr("Now choose Allow on the other computer"),tr("It shows this number too. If it is different, choose Cancel."));
        sessionCode(QString(digits).remove(' '));
        countdown(Front::patience);
    });
    connect(knock.get(),&Knock::invited,this,[this](const QString &invitation){
        knock.release()->deleteLater();
        leaveSession();sessionCode({});
        joinInvitation(invitation);
    });
    connect(knock.get(),&Knock::admitted,this,[this](Saved::Device device){
        // The list keeps the name that someone gave it here.
        const bool kept=Saved::save(device,false);
        knock.release()->deleteLater();
        if (!kept) {leaveSession();return showNotice(tr("This computer could not be saved. See the log for the reason."));}
        reconnect(device);
    });
    knock->start(place);
}
void Home::addressAnswered() {
    if (knock->is(Saved::publicKey(Saved::seed(Saved::hostRole(true)))) && !qEnvironmentVariableIsSet("FLUXDESK_VISIT_SELF"))
        return leaveAddress(tr("This is the address of this computer."));
    // It can be one of ours under an address that we did not know yet.
    for (auto device:Saved::devices(false)) if (!device.key.isEmpty() && knock->is(device.key)) {
        if (knock->busy()) return addressFailed(Knock::Problem::InUse);
        device.place=knock->place().text();
        const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
        auto stop=std::make_shared<std::atomic<quint8>>(quint8(0));
        auto *work=new QFutureWatcher<Link::Answer>(this);
        connect(knock.get(),&QObject::destroyed,work,[stop]{stop->store(1);});
        connect(work,&QFutureWatcherBase::finished,this,[this,work,device,stop]{
            work->deleteLater();
            if (stop->load() || !knock) return;
            if (work->result()!=Link::Answer::Ready) return askToEnter(); // It no longer knows us.
            knock.reset();
            reconnect(device);
        });
        work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,place=device.place,stop,
                                           relays=device.local?RelayAccess::Disabled:relayAccess()]{
            return Link::askSaved(secret,peer,relays,*stop,place);
        }));
        return;
    }
    askToEnter();
}
void Home::askToEnter() {
    if (knock->busy()) return addressFailed(Knock::Problem::InUse);
    if (knock->knowsAccount()) {
        status(tr("Connecting to %1").arg(knockName),tr("Tailscale vouches for this computer."));
        return knock->enter({},false);
    }
    if (!knock->wantsPassword() && !knock->showsCode()) return knock->asks()?askThere():addressFailed(Knock::Problem::Nothing);
    if (const auto given=std::exchange(givenPassword,{});!given.isEmpty() && knock->wantsPassword())
        return knock->enter(given,true,std::exchange(givenCode,{}));
    askPassword({});
}
void Home::askPassword(const QString &why) {
    const bool password=knock->wantsPassword(),code=knock->showsCode();
    auto *dialog=new QDialog(this);dialog->setObjectName("addressPassword");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Connect"));dialog->setMinimumWidth(ui::dp(400));
    auto *v=column(dialog,22,12);
    auto *title=label(tr("Connect to %1").arg(knockName),"heading");title->setTextFormat(Qt::PlainText);title->setWordWrap(true);v->addWidget(title);
    v->addWidget(label(!password?tr("Type the code that it shows."):code?tr("Type its permanent password, or the code that it shows."):
        tr("Type its permanent password. Someone set it there under Settings, Access."),"note"));
    if (!why.isEmpty()) {auto *problem=label(why,"error");v->addWidget(problem);ui::announce(problem,why);}
    auto *text=new QLineEdit;text->setEchoMode(password?QLineEdit::Password:QLineEdit::Normal);
    text->setAccessibleName(!password?tr("Code"):code?tr("Password or code"):tr("Password"));text->setMinimumHeight(ui::dp(40));
    text->setInputMethodHints(Qt::ImhSensitiveData|Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase);
    v->addWidget(text);
    auto *second=new QLineEdit;second->setObjectName("secondCode");second->setAccessibleName(tr("Code of the authenticator app"));second->setMinimumHeight(ui::dp(40));
    second->setPlaceholderText(tr("Six digits from the authenticator app"));second->setMaxLength(7);second->setInputMethodHints(Qt::ImhDigitsOnly|Qt::ImhSensitiveData);
    second->setVisible(password && knock->wantsSecond());v->addWidget(second);
    auto *show=new QCheckBox(tr("Show what I type"));show->setVisible(password);v->addWidget(show);
    connect(show,&QCheckBox::toggled,text,[text](bool on){text->setEchoMode(on?QLineEdit::Normal:QLineEdit::Password);});
    auto *keep=new QCheckBox(tr("Connect without the password next time"));keep->setObjectName("rememberComputer");
    keep->setChecked(QSettings().value("rememberByPassword",true).toBool());keep->setVisible(password);
    keep->setToolTip(tr("That computer remembers this one, not the password. It can end that in its settings."));
    v->addWidget(keep);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);v->addWidget(buttons);
    if (knock->asks()) {
        // Without the password, for when someone is there.
        auto *ask=buttons->addButton(tr("Ask someone there"),QDialogButtonBox::ActionRole);ask->setObjectName("askThere");ask->setAutoDefault(false);
        connect(ask,&QPushButton::clicked,dialog,[this,dialog]{
            dialog->disconnect(this);passwordDialog=nullptr;dialog->close();
            askThere();
        });
    }
    auto *yes=buttons->button(QDialogButtonBox::Ok);yes->setText(tr("Connect"));yes->setObjectName("primary");yes->setEnabled(false);
    const auto ready=[yes,text,second,code,both=password && knock->wantsSecond()]{yes->setEnabled(Code::complete(text->text(),code,both,second->text()));};
    connect(text,&QLineEdit::textChanged,yes,ready);connect(second,&QLineEdit::textChanged,yes,ready);
    connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    connect(dialog,&QDialog::finished,this,[this,text,second,keep,password,code](int result){
        passwordDialog=nullptr;
        if (!knock) return;
        const auto given=text->text();
        text->clear();
        if (result!=QDialog::Accepted || given.isEmpty()) {knock.reset();return leaveSession();}
        // A code is no password anyone would choose, but only its check digit tells.
        const auto digits=Code::digits(given);
        if (code && (Code::valid(digits) || !password)) {
            const auto at=knock->address();
            knock.reset();leaveSession();
            return joinCode(digits.isEmpty()?given:digits,{at});
        }
        if (password) QSettings().setValue("rememberByPassword",keep->isChecked());
        status(tr("Connecting to %1").arg(knockName),tr("Checking the password…"));
        knock->enter(given,keep->isChecked(),second->text().remove(' '));
    });
    passwordDialog=dialog;
    text->setFocus();
    ui::fitHeight(dialog);
    dialog->open();
}
void Home::leaveAddress(const QString &text) {
    if (knock) knock.release()->deleteLater();
    if (passwordDialog) passwordDialog->close();
    leaveSession();
    qCInfo(lcApp).noquote()<<"The address led nowhere:"<<text;
    showNotice(text);
}
void Home::addressFailed(Knock::Problem problem) {
    using P=Knock::Problem;
    const auto name=knockName;
    switch (problem) {
    case P::Wrong: return askPassword(tr("That is not the password. Capital letters count."));
    case P::Code: return askPassword(tr("The password is right, but the code is not. Each code works once, for about 30 seconds."));
    case P::Declined: return leaveAddress(tr("Someone at %1 said no.").arg(name));
    case P::Wait: return leaveAddress((knock->asked?tr("%1 does not want to be asked again so soon."):tr("Too many wrong passwords for %1.")).arg(name)+" "+pauseText(knock->seconds()));
    case P::Unknown: leaveAddress(tr("No computer called %1 was found. Check the name, or type its address.").arg(name));break;
    case P::Internet: return leaveAddress(tr("%1 is on the internet. An address works on your own network, on Tailscale and through another VPN. "
                                             "For everything else, use a code.").arg(name));
    case P::NoTailscale: leaveAddress(tr("%1 is on Tailscale, which is not connected on this computer.").arg(name));break;
    case P::Silent: leaveAddress(tr("%1 does not answer. The computer has to be on, with FluxDesk open or access before sign-in turned on. "
                                    "There, Settings, Access, Connect by address must be on, and FluxDesk as new as here.").arg(name));break;
    case P::Other: leaveAddress(tr("Something else than FluxDesk answers at %1.").arg(name));break;
    case P::Nothing: return leaveAddress(tr("%1 lets nobody in by its address. There, choose Show code, or set a password under Settings, Access.").arg(name));
    case P::InUse: leaveAddress(tr("%1 cannot take anyone else right now.").arg(name));break;
    case P::Failed: leaveAddress(tr("%1 stopped answering. Try again.").arg(name));break;
    }
    offerRemedy(tr("Try again"),lastAttempt);
}

// -------------------------------------------------------------------- here
// Says at the door of this computer what is true right now.
Reception *Home::openDoor(Reception *door) {
    door->admit=[this](const Saved::Device &device){return admitVisitor(device);};
    connect(door,&Reception::entered,this,[this](const QString &name,const QString &account){
        Workspace::log(account.isEmpty()?"Came in with the password":"Came in with Tailscale",name);
        QTimer::singleShot(0,this,&Home::refreshDevices);
    });
    connect(door,&Reception::refused,this,[](const QString &from){Workspace::log("Wrong password",from);});
    return door;
}
void Home::receive() {
    if (!reception) reception=openDoor(new Reception(this,doors));
    Reception::House house;
    const bool personal=!team->signedIn() && !team->managed() && !going && !aside;
    // Only one process can answer for this computer.
    if (personal && !Managed::denied("savedAccess") && !served) {
        house.rules=Entrance::settings();
        house.code=desk && moment==Stage::Inviting;
        house.known=!Saved::devices(true).isEmpty();
        if (house.rules.open() || house.code || house.known) {
            house.local=Saved::publicKey(Saved::seed(Saved::hostRole(true),true));
            house.internet=Saved::publicKey(Saved::seed(Saved::hostRole(false)));
        }
        // While a code is shown, only the code leads here.
        house.busy=(link && !house.code && !sharing) || comeback || search || knock || visitors()>Participants::most();
        if (house.code) house.rules.password={};
        if (house.code) house.rules.accounts.clear();
    }
    reception->update(house);
    beFound();
}
bool Home::admitVisitor(const Saved::Device &device) {
    dismissVisitor();
    if ((link && !sharing) || comeback || search || knock || visitors()>Participants::most() ||
        QApplication::activeModalWidget() || QApplication::activePopupWidget()) return false;
    return Saved::welcome(device) && tellDoor(true);
}
// Before the answer goes out to someone who was just allowed, as they dial right after it.
bool Home::tellDoor(bool local) {
    const int way=local?0:1;
    if (!halls->open(way)) listenForSaved();
    else {
        QByteArray keys;
        for (const auto &d:Saved::devices(true)) if (d.local==local) keys+=d.key;
        halls->allow(way,keys);
    }
    return halls->open(way);
}

// --------------------------------------------------------------- Tailscale
bool Home::showsTailscale() {return QSettings().value("tailscaleComputers",true).toBool();}
void Home::lookOnTailscale() {
    const bool wanted=showsTailscale() && !team->signedIn() && !team->managed() && !Tailscale::program().isEmpty();
    if (!wanted) return tailscaleFound({});
    if (askingTailscale) return;
    askingTailscale=true;
    Tailscale::look(this,[this](const Tailscale::Network &network){
        askingTailscale=false;
        askedTailscale.start();
        QList<Saved::Device> found;
        const auto saved=Saved::devices(false);
        for (const auto &c:network.computers) {
            // A computer that is saved has its card already.
            const auto there=std::find_if(saved.begin(),saved.end(),[&](const Saved::Device &d){
                if (!d.name.compare(c.name,Qt::CaseInsensitive)) return true;
                const auto place=Places::typed(d.place);
                return place && (c.addresses.contains(place->ip()) || !place->host.section('.',0,0).compare(c.name,Qt::CaseInsensitive));
            });
            if (there!=saved.end()) {
                // One that was saved at home is reached this way elsewhere. Only its own
                // key opens a session, so a namesake is no danger.
                if (!there->key.isEmpty() && there->place.isEmpty()) {
                    auto known=*there;known.place=c.place;
                    Saved::foundAt(known);
                }
                continue;
            }
            Saved::Device d;
            d.name=c.name;d.place=c.place;
            found.append(d);
        }
        // Those behind these addresses can also be asked for a code.
        tailscaleAddresses.clear();
        for (const auto &c:network.computers) if (c.online && !c.addresses.isEmpty() && tailscaleAddresses.size()<32) tailscaleAddresses.append(c.addresses.first());
        tailscaleFound(network.running && showsTailscale() && !team->signedIn() && !team->managed()?found:QList<Saved::Device>());
    });
}
void Home::tailscaleFound(const QList<Saved::Device> &found) {
    const auto names=[](const QList<Saved::Device> &list){QStringList l;for (const auto &d:list) l.append(d.name+d.place);return l;};
    const bool news=names(found)!=names(onTailscale);
    onTailscale=found;
    if (!tailnet) return;
    tailnet->setComputers(found);
    if (news) {updateHome();showPresence();checkPresence();}
}
}
