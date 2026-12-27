#include "teams.h"
#include "language.h"
#include "design.h"
#include "log.h"
#include "managed.h"
#include "sheet.h"
#include "teamvisit.h"
#include <QDateTime>
#include <QDesktopServices>
#include <QEvent>
#include <QJsonArray>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

namespace flux {
namespace {
QLineEdit *line(QVBoxLayout *v,const QString &title,const QString &hint,const QString &name,bool secret=false) {
    auto *box=new QWidget;auto *in=new QVBoxLayout(box);in->setContentsMargins(0,0,0,14);in->setSpacing(6);
    in->addWidget(phoneText("field",title));
    auto *e=new QLineEdit;e->setPlaceholderText(hint);e->setAccessibleName(title);e->setObjectName(name);e->setMinimumHeight(50);
    e->setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|(secret?Qt::ImhSensitiveData|Qt::ImhHiddenText:Qt::ImhNone));
    if (secret) e->setEchoMode(QLineEdit::Password);
    in->addWidget(e);v->addWidget(box);
    return e;
}
QLineEdit *digits(QVBoxLayout *v,const QString &title,const QString &hint,const QString &name) {
    auto *e=line(v,title,hint,name);e->setMaxLength(6);e->setInputMethodHints(Qt::ImhDigitsOnly|Qt::ImhSensitiveData);
    return e;
}
// The place of a person or computer, with a dot if it answers.
QPixmap badge(ui::Icon icon,bool there,bool dot) {
    const auto &c=ui::colors();
    QPixmap pm(40*3,40*3);pm.fill(Qt::transparent);
    QPainter p(&pm);p.setRenderHint(QPainter::Antialiasing);p.scale(3,3);
    p.setPen(Qt::NoPen);p.setBrush(ui::darkMode()?c.selected:c.canvas);p.drawRect(QRectF(0,0,40,40));
    p.drawPixmap(QRect(10,10,20,20),ui::symbol(icon,20,there?c.ink:c.disabled));
    if (dot) {p.setBrush(ui::darkMode()?c.field:c.surface);p.drawRect(QRectF(27,27,13,13));p.setBrush(c.green);p.drawRect(QRectF(30,30,10,10));}
    p.end();pm.setDevicePixelRatio(3);
    return pm;
}
}
Teams::Teams(QWidget *parent) : QWidget(parent),client(new Team(this)) {
    auto *page=new QVBoxLayout(this);page->setContentsMargins(20,16,20,28);page->setSpacing(0);
    auto *top=new QHBoxLayout;page->addLayout(top);
    name=phoneText("title",tr("Teams"));top->addWidget(name,1);
    more=roundButton([](const ui::Colors &c){return phoneSymbol(PhoneIcon::More,22,c.ink);},tr("More for this team"),"teamMore");more->hide();top->addWidget(more,0,Qt::AlignTop);
    connect(more,&QPushButton::clicked,this,&Teams::offer);
    state=phoneText("body");page->addSpacing(8);page->addWidget(state);state->hide();

    entrance=new QWidget;page->addWidget(entrance);
    auto *v=new QVBoxLayout(entrance);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
    v->addWidget(phoneText("body",tr("Support the computers of your team from here.")));v->addSpacing(22);
    server=line(v,tr("Team server"),"https://team.example.com","teamOrigin");server->setInputMethodHints(server->inputMethodHints()|Qt::ImhUrlCharactersOnly);
    server->setText(QSettings().value("teamOrigin").toString());
    // Three ways in. Only what the chosen one needs is on the page.
    v->addWidget(phoneText("field",tr("Sign in with")));v->addSpacing(6);
    way=new Segments({tr("Key"),tr("Browser"),tr("Directory")});way->setObjectName("teamWay");v->addWidget(way);v->addSpacing(18);
    browser=new QWidget;v->addWidget(browser);
    auto *b=new QVBoxLayout(browser);b->setContentsMargins(0,0,0,16);b->setSpacing(12);
    b->addWidget(phoneText("body",tr("Sign in on your team's page. It shows a key that works once, within 90 seconds. Paste it here.")));
    auto *single=phoneButton(tr("Open the sign-in page"),Weight::Soft,"teamSso");b->addWidget(single);
    key=line(v,tr("Workspace key"),tr("Your private key"),"teamKey",true);
    account=new QWidget;v->addWidget(account);
    auto *a=new QVBoxLayout(account);a->setContentsMargins(0,0,0,0);a->setSpacing(0);
    user=line(a,tr("Username"),tr("Your name in the directory"),"directoryUser");password=line(a,tr("Password"),tr("Your directory password"),"directoryPassword",true);
    code=digits(v,tr("Authenticator code"),tr("6 digits, if your team uses them"),"teamCode");
    stay=new Toggle(tr("Stay signed in on this device"));stay->setObjectName("teamRemember");
    stay->setChecked(QSettings().value("teamRemember",true).toBool());
    auto *staying=new Group;staying->add(stay);v->addWidget(staying);
    connect(stay,&QCheckBox::toggled,this,[this](bool on){QSettings().setValue("teamRemember",on);client->remember(on);});
    client->remember(stay->isChecked());
    v->addSpacing(20);
    enterKey=phoneButton(tr("Sign in"),Weight::Primary,"teamEnter");v->addWidget(enterKey);
    connect(enterKey,&QPushButton::clicked,this,[this]{enter(way->current()==2);});
    connect(key,&QLineEdit::returnPressed,this,[this]{enter(false);});
    connect(password,&QLineEdit::returnPressed,this,[this]{enter(true);});
    connect(way,&Segments::chosen,this,[this]{say({});choose();});
    connect(single,&QPushButton::clicked,this,[this]{
        QUrl url(server->text().trimmed(),QUrl::StrictMode);
        if (!Team::trustedOrigin(url) || url.scheme()!="https") return say(tr("Enter your team's HTTPS server first."));
        url.setPath("/sso/start");
        if (!QDesktopServices::openUrl(url)) return say(tr("Unable to open the browser."));
        key->clear();
    });
    choose();

    inside=new QWidget;inside->hide();page->addWidget(inside);
    v=new QVBoxLayout(inside);v->setContentsMargins(0,16,0,0);v->setSpacing(0);
    codePart=new QWidget;v->addWidget(codePart);
    auto *f=new QVBoxLayout(codePart);f->setContentsMargins(0,0,0,6);f->setSpacing(0);
    fresh=digits(f,tr("Authenticator code"),tr("6 digits, new for each connection"),"freshCode");
    v->addWidget(phoneText("field",tr("Computers")));v->addSpacing(8);
    computers=new Group;v->addWidget(computers);v->addSpacing(22);
    v->addWidget(phoneText("field",tr("Invitations for you")));v->addSpacing(8);
    invitations=new Group;v->addWidget(invitations);
    page->addStretch(1);
    connect(client,&Team::changed,this,[this]{
        if (client->signedIn()) return fill(client->directory());
        // Answers to what was under way no longer arrive.
        busy(false);
        inside->hide();more->hide();entrance->show();name->setText(tr("Teams"));
    });
}
// The pictures of the rows keep the colors they were drawn with.
void Teams::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type()==QEvent::PaletteChange && client->signedIn()) QTimer::singleShot(0,this,[this]{if (client->signedIn()) fill(client->directory());});
}
void Teams::choose() {
    const int now=way->current();
    browser->setVisible(now==1);account->setVisible(now==2);key->parentWidget()->setVisible(now!=2);
    key->setPlaceholderText(now==1?tr("The key from that page"):tr("Your private key"));
}
void Teams::offer() {
    auto *sheet=new Sheet(window(),client->title());
    connect(sheet->add(ui::Icon::Refresh,tr("Refresh"),"teamRefresh"),&QPushButton::clicked,this,&Teams::refresh);
    // The computers saved on this device are there again, and the sign-in is kept.
    if (Team::remembered(client->origin()))
        connect(sheet->add(ui::Icon::Monitor,tr("Use Personal"),"teamPersonal"),&QPushButton::clicked,this,[this]{resumed=true;client->signOut(true);});
    auto *leave=sheet->add(ui::Icon::Exit,tr("Sign out"),"teamLeave");leave->setDanger(true);
    connect(leave,&QPushButton::clicked,this,[this]{resumed=true;client->signOut();toast(window(),tr("Signed out"));});
    sheet->open();
}
void Teams::say(const QString &message) {state->setText(message);state->setVisible(!message.isEmpty());}
void Teams::busy(bool on) {entrance->setEnabled(!on);inside->setEnabled(!on);}
void Teams::enter(bool withDirectory) {
    const QUrl url(server->text().trimmed(),QUrl::StrictMode);
    const auto done=[this,url](const QJsonObject &,const QString &error){
        busy(false);say(error);
        if (!error.isEmpty()) return;
        QSettings().setValue("teamOrigin",url.toString());
        fill(client->directory());
    };
    if (!Team::trustedOrigin(url)) return say(tr("Enter an HTTPS server origin."));
    const auto digits=code->text().trimmed();code->clear();
    if (withDirectory) {
        const auto who=user->text().trimmed(),secret=password->text();
        password->clear();
        if (who.isEmpty() || secret.isEmpty()) return say(tr("Enter your directory username and password."));
        busy(true);say(tr("Signing in…"));
        return client->directorySignIn(url,who,secret,done,digits);
    }
    const auto token=key->text().trimmed().toLatin1();key->clear();
    if (token.isEmpty()) return say(tr("Enter your workspace key."));
    busy(true);say(tr("Signing in…"));
    client->signIn(url,token,done,digits);
}
void Teams::refresh() {
    if (!client->signedIn()) {
        // Someone who stayed signed in here is asked for nothing.
        const QUrl last(QSettings().value("teamOrigin").toString(),QUrl::StrictMode);
        if (resumed || !Team::remembered(last)) return;
        resumed=true;busy(true);say(tr("Signing in…"));
        return client->resume(last,[here=QPointer<Teams>(this)](const QJsonObject &,const QString &error){
            if (!here) return;
            here->busy(false);here->say(error);
            here->resumed=error.isEmpty(); // Without a network, the next look tries again.
            if (error.isEmpty()) here->fill(here->client->directory());
        });
    }
    client->call("directory",{},this,[this](const QJsonObject &data,const QString &error){
        if (!error.isEmpty()) return say(error);
        fill(data);
    });
}
void Teams::fill(const QJsonObject &data) {
    if (data.isEmpty()) return;
    entrance->hide();inside->show();more->show();
    name->setText(client->title());
    const auto unattended=data["features"].toObject()["unattended"].toObject();
    stepUp=data["stepUp"].toBool();needsCode=stepUp || unattended["mfa"].toBool();
    codePart->setVisible(needsCode);
    computers->clear();invitations->clear();
    const auto empty=[](const QString &text){auto *row=new Row(text);row->setEnabled(false);return row;};
    const auto list=unattended["computers"].toArray();
    for (const auto &entry:list) {
        const auto c=entry.toObject();
        const int id=c["id"].toInt();
        const auto title=c["name"].toString();
        const bool online=c["online"].toBool(),control=c["control"].toBool();
        const auto owner=client->member(c["owner"].toInt())["name"].toString();
        auto *row=new Row(title,owner+QString::fromUtf8("  ·  ")+(online?tr("Online"):tr("Offline")));
        row->setObjectName("teamComputer");row->setPicture(badge(ui::Icon::Monitor,online,online));row->setOpens(online);row->setEnabled(online);
        connect(row,&QPushButton::clicked,this,[this,id,title,owner,control]{
            auto *sheet=new Sheet(window(),title,owner);
            if (control) connect(sheet->add(ui::Icon::Mouse,tr("Control it"),"visitControl"),&QPushButton::clicked,this,[this,id,title]{visit(id,true,title);});
            connect(sheet->add(ui::Icon::Eye,tr("Only look"),"visitView"),&QPushButton::clicked,this,[this,id,title]{visit(id,false,title);});
            sheet->open();
        });
        computers->add(row);
    }
    if (list.isEmpty()) computers->add(empty(tr("No computer allows unattended support from you yet.")));
    const auto inbox=data["inbox"].toArray();
    for (const auto &entry:inbox) {
        const auto s=entry.toObject();
        const auto id=s["id"].toString(),from=client->member(s["host"].toInt())["name"].toString();
        const auto until=QDateTime::fromSecsSinceEpoch(s["until"].toInteger());
        auto *row=new Row(from,(s["preapproved"].toBool()?tr("Preapproved view"):Team::describe(s["flags"].toInt()))+
                          tr("  ·  until ")+QLocale().toString(until.time(),QLocale::ShortFormat));
        row->setObjectName("inboxConnect");row->setPicture(badge(ui::Icon::User,true,false));row->setOpens(true);
        connect(row,&QPushButton::clicked,this,[this,id,from]{claim(id,from);});
        invitations->add(row);
    }
    if (inbox.isEmpty()) invitations->add(empty(tr("None right now.")));
}
bool Teams::confirmed(QString &digits) {
    digits=fresh->text().trimmed();fresh->clear();
    if (digits.size()==6) return true;
    say(tr("Enter a fresh authenticator code first."));fresh->setFocus();
    return false;
}
void Teams::visit(int computer,bool control,const QString &title) {
    QString digits;
    if (needsCode && !confirmed(digits)) return;
    busy(true);say(tr("Waiting for %1 to answer…").arg(title));
    visitTeamComputer(client,computer,control,digits,this,[this,title,control,again=needsCode?0:computer](const QString &link,const QString &error){
        busy(false);say(error);
        // With an authenticator, someone has to be here each time.
        if (!link.isEmpty()) emit join(link,title,again,control);
    });
}
void Teams::claim(const QString &id,const QString &from) {
    QJsonObject body{{"id",id}};
    QString digits;
    if (stepUp) {if (!confirmed(digits)) return;body["code"]=digits;}
    busy(true);say(tr("Connecting…"));
    client->call("claim",body,this,[this,from](const QJsonObject &reply,const QString &error){
        busy(false);say(error);
        if (!error.isEmpty()) return;
        const auto link=reply["link"].toString();
        if (!Invite::parse(link).valid()) return say(tr("Invalid team invitation."));
        emit join(link,from,0,false);
    });
}
}
