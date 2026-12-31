#include "viewingsession.h"
#include "language.h"
#include "log.h"
#ifdef FLUX_MOBILE
#include "sheet.h"
#include <QVBoxLayout>
#else
#include "dialogsheet.h"
#include <QCheckBox>
#endif
#include <QApplication>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>

// The viewer's side of administrator access on a Windows host: the session
// menu asks for it or ends it, and the viewer hears what the host said. Where
// nobody there has the password of an administrator, an account can be typed
// here. The mobile app builds this too. See elevation.h.
namespace flux {
namespace W=ElevationWire;
namespace {
using Ask=std::function<void(AdminAccountPtr)>;
// What is wrong with this account, or nothing.
QString wrongWith(const AdminAccount &account) {
    QString user,domain;
    if (!AdminAccount::split(account.name,user,domain)) return tr("Type the name like this: name, DOMAIN\\name or name@domain.");
    if (account.password.isEmpty()) return tr("Type the password. Windows there takes no account without one.");
    return account.valid()?QString():tr("That password is longer than any in Windows, or has a line break.");
}
#ifdef FLUX_MOBILE
void askThere(QWidget *over,const QString &last,const Ask &ask) {
    auto *sheet=new Sheet(over,tr("Administrator access"),tr("Your keyboard and mouse then also reach programs there that run as administrator. The person there decides first."));
    QObject::connect(sheet->add(ui::Icon::User,tr("Someone there has the password"),"administratorThere"),&QPushButton::clicked,over,[ask]{ask({});});
    auto *part=new QWidget;
    auto *v=new QVBoxLayout(part);v->setContentsMargins(16,8,16,0);v->setSpacing(12);
    v->addWidget(phoneText("rowNote",tr("Or type an administrator's account of that computer. The person there sees its name and not the password. Windows there checks it, and neither side keeps it.")));
    auto *name=new QLineEdit(last),*password=new QLineEdit;
    name->setObjectName("administratorName");password->setObjectName("administratorPassword");
    name->setAccessibleName(tr("Name of the account"));name->setPlaceholderText(tr("name, DOMAIN\\name or name@domain"));
    password->setAccessibleName(tr("Password"));password->setPlaceholderText(tr("Password"));password->setEchoMode(QLineEdit::Password);
    for (auto *f:{name,password}) {
        f->setMinimumHeight(50);f->setMaxLength(AdminAccount::longest);
        // Keyboards should not learn it.
        f->setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhSensitiveData|(f==password?Qt::ImhHiddenText:Qt::ImhNone));
        v->addWidget(f);
    }
    auto *problem=phoneText("problem",{});problem->hide();v->addWidget(problem);
    auto *go=phoneButton(tr("Ask with this account"),Weight::Primary,"administratorAsk");v->addWidget(go);
    sheet->add(part);
    QObject::connect(password,&QLineEdit::returnPressed,go,&QPushButton::click);
    QObject::connect(go,&QPushButton::clicked,over,[sheet,name,password,problem,ask]{
        auto account=std::make_shared<const AdminAccount>(name->text().trimmed(),password->text());
        if (const auto why=wrongWith(*account);!why.isEmpty()) {problem->setText(why);problem->show();return;}
        password->clear();sheet->close();
        ask(std::move(account));
    });
    sheet->open();
}
#else
using namespace parts;
class AdministratorSheet final : public Sheet {
public:
    AdministratorSheet(QWidget *parent,const QString &last,Ask ask):Sheet(parent,"administratorDialog",tr("Administrator access"),460) {
        page->addWidget(label(tr("Your keyboard and mouse then also reach programs there that run as administrator. The person there decides first."),"note"));
        way=new Segments(tr("Who has the password of an administrator?"),{tr("Someone there"),tr("I have it")});way->setObjectName("administratorWay");
        setting(page,tr("Who has the password of an administrator?"),way);
        there=label(tr("Windows asks there for the password of an administrator, or only for a yes if that person is one."),"note");page->addWidget(there);
        own=new QWidget;auto *v=column(own,0,12);page->addWidget(own);
        v->addWidget(label(tr("Type an administrator's account of that computer. The person there sees its name and not the password. Windows there checks it, and neither side keeps it."),"note"));
        name=typing(tr("Name of the account"),tr("name, DOMAIN\\name or name@domain"),AdminAccount::longest);name->setObjectName("administratorName");name->setText(last);
        setting(v,tr("Name of the account"),name);
        password=typing(tr("Password"),{},AdminAccount::longest);password->setObjectName("administratorPassword");password->setEchoMode(QLineEdit::Password);
        setting(v,tr("Password"),password);
        auto *shows=new QCheckBox(tr("Show what I type"));v->addWidget(shows);
        connect(shows,&QCheckBox::toggled,password,[p=password](bool on){p->setEchoMode(on?QLineEdit::Normal:QLineEdit::Password);});
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(true);
        save->setText(tr("Ask"));save->setDefault(true);
        connect(way->group,&QButtonGroup::idClicked,this,[this]{choose();});
        for (auto *f:{name,password}) connect(f,&QLineEdit::textEdited,problem,&QWidget::hide);
        connect(buttons,&QDialogButtonBox::accepted,this,[this,ask=std::move(ask)]{
            if (!way->current()) {accept();return ask({});}
            auto account=std::make_shared<const AdminAccount>(name->text().trimmed(),password->text());
            if (const auto why=wrongWith(*account);!why.isEmpty()) return complain(why);
            forget();accept();ask(std::move(account));
        });
        connect(this,&QDialog::finished,this,&AdministratorSheet::forget);
        way->setCurrent(last.isEmpty()?0:1);
        choose();finish();
    }
private:
    void choose() {
        const bool mine=way->current()==1;
        own->setVisible(mine);there->setVisible(!mine);problem->hide();
        if (isVisible()) grow();
        if (mine) (name->text().isEmpty()?name:password)->setFocus();
    }
    // Qt overwrites the text of a field that hides it.
    void forget() {password->setEchoMode(QLineEdit::Password);password->clear();}
    Segments *way;
    QLabel *there;
    QWidget *own;
    QLineEdit *name,*password;
};
void askThere(QWidget *over,const QString &last,const Ask &ask) {
    auto *sheet=new AdministratorSheet(over,last,ask);
    sheet->open();sheet->raise();sheet->activateWindow();
}
#endif
}
void ViewingSession::watchElevation() {
    connect(transport,&Link::elevationChanged,this,[this](int answer){
        elevation=answer;
        const auto text=W::viewerText(W::Answer(answer));
        // What the host settled. Its own log has the cause.
        if (!text.isEmpty() && !W::waiting(W::Answer(answer))) qCInfo(lcAccess).noquote()<<"Administrator access on the host:"<<text;
        if (!text.isEmpty()) tell(text);
    });
    connect(transport,&Link::abilitiesChanged,this,[this](Abilities allowed){if (!(allowed&ElevatedInput)) elevation=W::Off;});
    connect(transport,&Link::outOfReach,this,&ViewingSession::explainReach);
}
void ViewingSession::elevationMenu(QMenu *menu) {
    if (!(abilities&ElevatedInput) || !canControl()) return;
    const auto state=W::Answer(elevation);
    const bool on=state==W::On,waiting=W::waiting(state);
    auto *admin=menu->addAction(on?tr("End administrator access"):waiting?tr("Waiting for administrator access…"):tr("Request administrator access…"));
    admin->setObjectName("administratorAccess");
    admin->setEnabled(!waiting);
    admin->setToolTip(on?tr("Your input goes the ordinary way again, and programs there that run as administrator stop taking it."):
        tr("Asks the person there. Once they allow it and approve the Windows prompt, your keyboard and mouse also reach "
        "programs there that run as administrator. Windows prompts stay out of reach."));
    connect(admin,&QAction::triggered,this,[this,on]{
        if (!on) return requestAdministrator();
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport]{l->endElevation();});
    });
}
void ViewingSession::requestAdministrator() {
    if (stopping) return;
    if (abilities&AdminSignIn) return askAdministrator();
    QMetaObject::invokeMethod(transport,[l=transport]{l->requestElevation();});
}
// What the viewer did there shows nothing. See reachlink.cpp.
void ViewingSession::explainReach(int why) {
    if (stopping || !canControl()) return;
    if (why==HostWire::Elsewhere) return tell(tr("A window opened on a screen of that computer that you don't see. Share that screen there to use it."));
    const auto state=W::Answer(elevation);
    if (state==W::On || W::waiting(state)) return;
    const auto text=tr("This window runs as administrator there, so Windows keeps your mouse and keyboard away from it.");
    if (!(abilities&ElevatedInput)) return tell(text+" "+tr("Access before sign-in, set up on that computer, reaches it."));
    auto *over=voice();
    if (!over || toldBarred) return tell(text);
    toldBarred=true;
    // Once with a way out. Nothing typed for the other computer may accept it.
    auto *box=new QMessageBox(QMessageBox::Information,qApp->applicationName(),text,QMessageBox::Cancel,over);
    box->setObjectName("administratorNeeded");box->setAttribute(Qt::WA_DeleteOnClose);
    auto *ask=box->addButton(tr("Request administrator access…"),QMessageBox::AcceptRole);
    ask->setAutoDefault(false);box->setDefaultButton(QMessageBox::Cancel);
    connect(ask,&QPushButton::clicked,this,&ViewingSession::requestAdministrator);
    // Gone within a moment, it was closed by a key that was meant for the other computer. Then it comes once more.
    QElapsedTimer shown;shown.start();
    connect(box,&QDialog::finished,this,[this,shown]{if (shown.elapsed()<1000) toldBarred=false;});
    box->open();
}
void ViewingSession::askAdministrator() {
    QWidget *over=active?active.data():views.value(0).data();
    if (!over) return;
    askThere(over,adminName,[this,here=QPointer(this)](AdminAccountPtr account){
        if (!here || stopping) return;
        // Only the name, for another try in this session.
        if (account) adminName=account->name;
        QMetaObject::invokeMethod(transport,[l=transport,account=std::move(account)]{
            if (account) l->requestElevationAs(account);else l->requestElevation();
        });
    });
}
}
