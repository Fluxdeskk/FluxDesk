// Connecting to a computer by its address or name: on the same network, on
// Tailscale or through another VPN. The desktop does the same in
// src/byaddress.cpp. See src/knock.h for what both sides say.
#include "code.h"
#include "computers.h"
#include "connect.h"
#include "connectpages.h"
#include "knock.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "phonewidgets.h"
#include "sheet.h"
#include "teams.h"
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace flux {
namespace {
// A long name can go on in the next line behind its dots, as a phone is narrow.
QString narrow(QString name) {
    static const QRegularExpression marks("([.:-])(?!\\x{200b})");
    return name.replace(marks,QStringLiteral("\\1")+QChar(0x200b));
}
}
void Connect::joinAddress(const Places::Typed &place,const QString &name) {
    if (link || comeback || search || knock) return;
    presence->cancel();presenceTimer.stop();
    knockName=narrow(name.isEmpty()?place.text():name);
    busy(true);visiting=knockName;progress->aim({});
    status(tr("Looking for %1").arg(knockName),tr("This takes a few seconds."));
    qCInfo(lcApp).noquote()<<"Looks for the computer at"<<place.text()+".";
    knock=new Knock(this);
    connect(knock,&Knock::answered,this,&Connect::addressAnswered);
    connect(knock,&Knock::failed,this,&Connect::addressFailed);
    connect(knock,&Knock::admitted,this,[this](Saved::Device device){
        const bool kept=Saved::save(device,false);
        dropKnock();
        if (!kept) return fail(tr("Could not connect to %1").arg(knockName),tr("This computer could not be saved. Check the free space of this device."),{},{});
        LastSeen::tidy(Saved::devices(false));
        connectTo(device);
    });
    // The person there is asked, see around.cpp.
    connect(knock,&Knock::digits,this,[this](const QString &digits){
        status(tr("Now choose Allow on the other computer"),tr("It shows this number too. If it is different, choose Cancel."),digits);
    });
    connect(knock,&Knock::invited,this,[this](const QString &invitation){
        const auto name=knockName;
        dropKnock();
        begin(invitation,true);
        if (!link) return;
        agreed=true;visiting=name;
        status(tr("Connecting to %1").arg(name),tr("This takes a few seconds."));
    });
    knock->start(place);
}
// Called from its own signals too, so it goes later.
void Connect::dropKnock() {
    if (!knock) return;
    auto *old=std::exchange(knock,nullptr);
    old->disconnect(this);old->cancel();old->deleteLater();
    busy(false);presenceTimer.start();settleScreen();
}
void Connect::addressAnswered() {
    // It can be a computer we know, under an address that we did not know yet.
    for (auto device:Saved::devices(false)) if (!device.key.isEmpty() && knock->is(device.key)) {
        if (knock->busy()) return addressFailed(Knock::Problem::InUse);
        device.place=knock->place().text();
        const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
        auto stop=std::make_shared<std::atomic<quint8>>(quint8(0));
        auto *work=new QFutureWatcher<Link::Answer>(this);
        connect(knock,&QObject::destroyed,work,[stop]{stop->store(1);});
        connect(work,&QFutureWatcherBase::finished,this,[this,work,device,stop,asked=knock]{
            work->deleteLater();
            if (stop->load() || !knock || knock!=asked) return;
            if (work->result()!=Link::Answer::Ready) return askToEnter(); // It no longer knows us.
            dropKnock();connectTo(device);
        });
        work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,place=device.place,stop,
                                           access=device.local?RelayAccess::Disabled:relays()]{
            return Link::askSaved(secret,peer,access,*stop,place);
        }));
        return;
    }
    askToEnter();
}
void Connect::askToEnter() {
    if (knock->busy()) return addressFailed(Knock::Problem::InUse);
    if (knock->knowsAccount()) {
        status(tr("Connecting to %1").arg(knockName),tr("Tailscale vouches for this device."));
        return knock->enter({},false);
    }
    if (!knock->wantsPassword() && !knock->showsCode()) return knock->asks()?askThere():addressFailed(Knock::Problem::Nothing);
    askPassword({});
}
void Connect::askPassword(const QString &why) {
    const bool password=knock->wantsPassword(),code=knock->showsCode();
    status(tr("Connecting to %1").arg(knockName),!password?tr("Type the code that it shows."):tr("Type its password."));
    auto *sheet=new Sheet(this,tr("Connect to %1").arg(knockName),!password?tr("Type the code that it shows."):code?
        tr("Type its permanent password, or the code that it shows."):tr("Type its permanent password. Someone set it there under Settings, Access."));
    auto *part=new QWidget;
    auto *v=new QVBoxLayout(part);v->setContentsMargins(16,8,16,0);v->setSpacing(12);
    if (!why.isEmpty()) v->addWidget(phoneText("problem",why));
    auto *text=new QLineEdit;text->setObjectName("addressPassword");text->setMinimumHeight(50);
    text->setEchoMode(password?QLineEdit::Password:QLineEdit::Normal);
    text->setAccessibleName(!password?tr("Code"):code?tr("Password or code"):tr("Password"));
    // Keyboards should not learn it.
    text->setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhSensitiveData|(password?Qt::ImhHiddenText:Qt::ImhPreferNumbers));
    v->addWidget(text);
    auto *second=new QLineEdit;second->setObjectName("secondCode");second->setMinimumHeight(50);second->setMaxLength(7);
    second->setAccessibleName(tr("Code of the authenticator app"));second->setPlaceholderText(tr("Six digits from the authenticator app"));
    second->setInputMethodHints(Qt::ImhDigitsOnly|Qt::ImhSensitiveData);second->setVisible(password && knock->wantsSecond());v->addWidget(second);
    auto *keep=new Toggle(tr("Connect without the password next time"),tr("That computer remembers this device, not the password. It can end that in its settings."));
    keep->setObjectName("rememberComputer");keep->setChecked(QSettings().value("rememberByPassword",true).toBool());
    auto *last=new QWidget;
    auto *below=new QVBoxLayout(last);below->setContentsMargins(16,12,16,0);
    auto *go=phoneButton(tr("Connect"),Weight::Primary,"enterAddress");go->setEnabled(false);below->addWidget(go);
    const auto ready=[go,text,second,code,both=password && knock->wantsSecond()]{go->setEnabled(Code::complete(text->text(),code,both,second->text()));};
    connect(text,&QLineEdit::textChanged,go,ready);connect(second,&QLineEdit::textChanged,go,ready);
    for (auto *field:{text,second}) connect(field,&QLineEdit::returnPressed,go,&QPushButton::click);
    auto given=std::make_shared<bool>(false);
    if (knock->asks()) {
        // Without the password, for when someone is there.
        auto *ask=phoneButton(tr("Ask someone there"),Weight::Soft,"askThere");below->addSpacing(10);below->addWidget(ask);
        connect(ask,&QPushButton::clicked,this,[this,sheet,given]{
            if (*given || !knock) return;
            *given=true;
            sheet->close();askThere();
        });
    }
    connect(go,&QPushButton::clicked,this,[this,sheet,text,second,keep,password,code,given]{
        if (*given || !knock) return;
        *given=true;
        const auto typed=text->text();
        text->clear();sheet->close();
        // A code is no password anyone would choose, but only its check digit tells.
        const auto digits=Code::digits(typed);
        if (code && (Code::valid(digits) || !password)) {
            const auto at=knock->address();
            dropKnock();
            return joinCode(digits.isEmpty()?typed:digits,{at});
        }
        if (password) QSettings().setValue("rememberByPassword",keep->isChecked());
        status(tr("Connecting to %1").arg(knockName),tr("Checking the password…"));
        knock->enter(typed,keep->isChecked(),second->text().remove(' '));
    });
    // Closing it any other way gives up.
    connect(sheet,&Sheet::closed,this,[this,given]{if (!*given && knock) stop();});
    for (auto *w:{part,static_cast<QWidget *>(keep),last}) sheet->add(w);
    keep->setVisible(password);
    sheet->open();
    writeIn(text);
}
void Connect::addressFailed(Knock::Problem problem) {
    using P=Knock::Problem;
    if (problem==P::Wrong) return askPassword(tr("That is not the password. Capital letters count."));
    if (problem==P::Code) return askPassword(tr("The password is right, but the code is not. Each code works once, for about 30 seconds."));
    const auto name=knockName;
    const auto place=knock->place();
    const int pause=knock->seconds();
    const bool asked=knock->asked;
    dropKnock();
    QString why;
    switch (problem) {
    case P::Wrong: case P::Code: break;
    case P::Declined: why=tr("Someone at %1 said no.").arg(name);break;
    case P::Wait: why=(asked?tr("%1 does not want to be asked again so soon."):tr("Too many wrong passwords for %1.")).arg(name)+" "+
                      (pause<=90?tr("Try again in a minute."):tr("Try again in %1 minutes.").arg((pause+59)/60));break;
    case P::Unknown: why=tr("No computer called %1 was found. Check the name, or type its address.").arg(name);break;
    case P::Internet: why=tr("%1 is on the internet. An address works on your own network, on Tailscale and through another VPN. "
                             "For everything else, use a code.").arg(name);break;
    case P::NoTailscale: why=tr("%1 is on Tailscale, which is not connected on this device.").arg(name);break;
    case P::Silent: why=tr("%1 does not answer. The computer has to be on, with FluxDesk open or access before sign-in turned on. "
                           "There, Settings, Access, Connect by address must be on, and FluxDesk as new as here.").arg(name);break;
    case P::Other: why=tr("Something else than FluxDesk answers at %1.").arg(name);break;
    case P::Nothing: why=tr("%1 lets nobody in by its address. There, choose Show code, or set a password under Settings, Access.").arg(name);break;
    case P::InUse: why=tr("%1 cannot take anyone else right now.").arg(name);break;
    case P::Failed: why=tr("%1 stopped answering. Try again.").arg(name);break;
    }
    qCInfo(lcApp).noquote()<<"The address led nowhere:"<<QString(why).remove(QChar(0x200b));
    if (problem==P::Declined) return fail(tr("Could not connect to %1").arg(name),why);
    fail(tr("Could not connect to %1").arg(name),why,tr("Try again"),[this,place,name]{joinAddress(place,name);});
}
}
