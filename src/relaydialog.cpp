// Settings → Connection: the relays, the proxy in front of them, and the
// question which relays to use, before the first connection over the internet.
#include "home.h"
#include "language.h"
#include "log.h"
#include "parts.h"
#include "relays.h"
#include "dialogsheet.h"
#include "team.h"
#include "unattended.h"
#include "workspace.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QtConcurrentRun>

namespace flux {
using namespace parts;
namespace {
QString guidePage() {return QStringLiteral("https://github.com/Fluxdeskk/FluxDesk/blob/main/guides/distribution.md#run-a-relay-of-your-own");}
QLineEdit *field(const QString &name,const QString &hint) {
    auto *f=new QLineEdit;f->setAccessibleName(name);f->setPlaceholderText(hint);f->setMinimumHeight(ui::dp(38));
    f->setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhUrlCharactersOnly);
    return f;
}
QPushButton *guideLink() {
    auto *more=button(tr("How to run a relay"),"link");
    QObject::connect(more,&QPushButton::clicked,more,[]{QDesktopServices::openUrl(QUrl(guidePage()));});
    return more;
}
// Whatever runs in the background for a dialog ends with it.
using Stop=std::shared_ptr<std::atomic<quint8>>;
void attempt(QObject *context,const Relays::Relay &relay,const QByteArray &proxy,const Stop &stop,std::function<void(Relays::Trial)> done) {
    auto *work=new QFutureWatcher<Relays::Trial>(context);
    QObject::connect(work,&QFutureWatcherBase::finished,context,[work,done=std::move(done)]{work->deleteLater();done(work->result());});
    work->setFuture(QtConcurrent::run([relay,proxy,stop]{return Relays::attempt(relay,proxy,*stop);}));
}
// The addresses of relays, each with its access token, and whether they work.
class RelayList final : public QWidget {
public:
    explicit RelayList(QList<Relays::Relay> list):relays(std::move(list)) {
        auto *v=column(this,0,10);
        rows=new QWidget;lines=column(rows,0,6);v->addWidget(rows);
        auto *add=row(v,8);
        address=field(tr("Address of the relay"),"relay.example.org");address->setObjectName("relayAddress");add->addWidget(address,3);
        token=field(tr("Access token"),tr("Token, if needed"));token->setObjectName("relayToken");
        token->setEchoMode(QLineEdit::PasswordEchoOnEdit);add->addWidget(token,2);
        plus=button(tr("Add"),"soft");plus->setObjectName("addRelay");add->addWidget(plus);
        problem=label("","error");problem->hide();v->addWidget(problem);
        auto *acts=new Wrap(8);
        test=action(tr("Test"),Icon::Wifi,"");test->setObjectName("testRelays");test->setToolTip(tr("Connects to each one for a moment"));
        auto *in=button(tr("Import"));in->setObjectName("importRelays");
        auto *from=new QMenu(in);in->setMenu(from);
        from->addAction(tr("From a file…"),this,&RelayList::readFile);from->addAction(tr("From the clipboard"),this,[this]{take(QApplication::clipboard()->text().toUtf8());});
        out=button(tr("Export"));out->setObjectName("exportRelays");
        auto *to=new QMenu(out);out->setMenu(to);
        to->addAction(tr("To a file…"),this,[this]{give(true);});to->addAction(tr("To the clipboard"),this,[this]{give(false);});
        to->addSeparator();
        secrets=to->addAction(tr("With the access tokens"));secrets->setObjectName("exportTokens");secrets->setCheckable(true);secrets->setChecked(true);
        secrets->setToolTip(tr("Whoever has them can use these relays. The other computer needs them too."));to->setToolTipsVisible(true);
        for (auto *b:{test,in,out}) acts->addWidget(b);
        acts->addWidget(guideLink());v->addLayout(acts);
        connect(plus,&QPushButton::clicked,this,[this]{addTyped();});
        for (auto *f:{address,token}) connect(f,&QLineEdit::returnPressed,this,[this]{addTyped();});
        connect(address,&QLineEdit::textChanged,this,[this]{say({});});
        connect(test,&QPushButton::clicked,this,&RelayList::tryAll);
        fill();
    }
    ~RelayList() override {if (stop) stop->store(1);}
    const QList<Relays::Relay> &list() const {return relays;}
    std::function<void()> changed;
    // Someone may type an address and press Save. False if it is no address.
    bool addTyped() {
        if (address->text().trimmed().isEmpty()) return true;
        QString why;
        const auto relay=Relays::Relay::typed(address->text(),token->text(),&why);
        if (!relay) {say(why);address->setFocus();return false;}
        relays.removeIf([&](const Relays::Relay &r){return r.url==relay->url;}); // A new token for one of them.
        if (relays.size()==Relays::most) {say(tr("Use at most %1 relays.").arg(Relays::most));return false;}
        relays.append(*relay);
        address->clear();token->clear();fill();address->setFocus();
        return true;
    }
    QByteArray proxy; // The one in the settings.
private:
    void say(const QString &text) {problem->setText(text);problem->setVisible(!text.isEmpty());if (!text.isEmpty()) ui::announce(problem,text);}
    void fill() {
        if (stop) stop->store(1);
        while (auto *item=lines->takeAt(0)) {delete item->widget();delete item;}
        states.clear();
        for (int i=0;i<relays.size();++i) {
            const auto &relay=relays[i];
            auto *card=frame("well");auto *r=horizontal(card,10);r->setContentsMargins(12,7,7,7);
            auto *words=column(nullptr,0,1);r->addLayout(words,1);
            words->addWidget(new Elided(relay.name(),"rowTitle"));
            auto *state=new Elided(relay.token.isEmpty()?tr("Without an access token"):tr("With an access token"),"subtle");
            words->addWidget(state);states.append(state);
            auto *drop=action("",Icon::Close,"step",Tone::Muted);drop->setAccessibleName(tr("Remove %1").arg(relay.name()));
            connect(drop,&QPushButton::clicked,this,[this,url=relay.url]{
                relays.removeIf([&](const Relays::Relay &r){return r.url==url;});
                QMetaObject::invokeMethod(this,[this]{fill();},Qt::QueuedConnection);
            });
            r->addWidget(drop);lines->addWidget(card);
        }
        rows->setVisible(!relays.isEmpty());
        secrets->setVisible(std::any_of(relays.begin(),relays.end(),[](const Relays::Relay &r){return !r.token.isEmpty();}));
        test->setEnabled(!relays.isEmpty());out->setEnabled(!relays.isEmpty());plus->setEnabled(relays.size()<Relays::most);
        if (changed) changed();
    }
    void tryAll() {
        if (!addTyped()) return;
        if (stop) stop->store(1);
        stop=std::make_shared<std::atomic<quint8>>(quint8(0));
        test->setEnabled(false);
        auto left=std::make_shared<int>(int(relays.size()));
        for (int i=0;i<relays.size();++i) {
            states[i]->say(tr("Checking…"));
            attempt(this,relays[i],proxy,stop,[this,i,left,mine=stop](const Relays::Trial &t){
                if (mine!=stop || mine->load()) return;
                states[i]->say(t.text());ui::announce(states[i],relays[i].name()+": "+t.text());
                if (!--*left) test->setEnabled(true);
            });
        }
    }
    void take(const QByteArray &data) {
        QString why;
        const auto found=Relays::imported(data,&why);
        if (!found) return say(why);
        if (found->isEmpty()) return say(tr("There are no relays in it."));
        relays=*found;say({});fill();
    }
    void readFile() {
        const auto path=QFileDialog::getOpenFileName(this,tr("Import relays"),{},tr("Relays (*.json);;All files (*)"));
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return say(tr("This file cannot be read."));
        take(file.read(16385));
    }
    void give(bool toFile) {
        const bool tokens=secrets->isChecked();
        const auto data=Relays::exported(relays,tokens);
        if (!toFile) {QApplication::clipboard()->setText(QString::fromUtf8(data));return;}
        const auto path=QFileDialog::getSaveFileName(this,tr("Export relays"),"fluxdesk-relays.json",tr("Relays (*.json)"));
        if (path.isEmpty()) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size() || !file.commit()) say(tr("The file could not be written."));
        else if (tokens) QFile::setPermissions(path,QFile::ReadOwner|QFile::WriteOwner);
    }
    QList<Relays::Relay> relays;
    QList<Elided *> states;
    QWidget *rows;
    QVBoxLayout *lines;
    QLineEdit *address,*token;
    QPushButton *plus,*test,*out;
    QAction *secrets;
    QLabel *problem;
    Stop stop;
};
// Two ways, with what each means.
class SourceChoice final : public QWidget {
public:
    SourceChoice(Relays::Source source,QList<Relays::Relay> own) {
        auto *v=column(this,0,10);
        group=new QButtonGroup(this);
        const auto card=[&](int id,const QString &title,const QString &text,const char *name) {
            auto *b=new QPushButton;b->setObjectName("choice");b->setProperty("which",name);b->setCheckable(true);b->setCursor(Qt::PointingHandCursor);
            b->setAccessibleName(title);b->setAccessibleDescription(text);b->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);ui::fix(b,0,76);
            auto *r=horizontal(b,12);r->setContentsMargins(14,8,14,8);
            auto *c=column(nullptr,0,2);r->addLayout(c,1);c->addStretch();c->addWidget(label(title,"rowTitle"));c->addWidget(label(text,"note"));c->addStretch();
            auto *dot=new Indicator("modeIndicator",19,15);r->addWidget(dot);dot->setChecked(false);
            connect(b,&QPushButton::toggled,dot,[dot](bool on){dot->setChecked(on);});
            for (auto *l:b->findChildren<QLabel *>()) l->setAttribute(Qt::WA_TransparentForMouseEvents);
            group->addButton(b,id);v->addWidget(b);
        };
        card(int(Relays::Source::Own),tr("My own relays"),tr("For everyday use. You or your company runs them."),"own");
        relays=new RelayList(std::move(own));v->addWidget(relays);
        card(int(Relays::Source::Public),tr("Public test relays"),
             tr("Free, for trying things out. The iroh project runs them, limits their speed and does not promise that they stay."),"public");
        connect(group,&QButtonGroup::idToggled,this,[this]{relays->setVisible(group->checkedId()==int(Relays::Source::Own));if (changed) changed();});
        if (auto *b=group->button(int(source))) b->setChecked(true);
        relays->setVisible(source==Relays::Source::Own);
    }
    Relays::Source source() const {return Relays::Source(qMax(0,group->checkedId()));}
    void choose(Relays::Source source) {if (auto *b=group->button(int(source))) b->setChecked(true);}
    RelayList *relays;
    std::function<void()> changed;
private:
    QButtonGroup *group;
};
class RelayDialog final : public Sheet {
public:
    RelayDialog(QWidget *parent,std::function<void()> changed):Sheet(parent,"relayDialog",tr("Relays"),540),before(Relays::settings()) {
        page->addWidget(label(tr("Over the internet, two computers find each other at a relay. Where no direct way leads from one to the other, it also carries the picture. "
            "It cannot see what you do, as everything is encrypted from end to end. It can see IP addresses, times and how much data flows."),"note"));
        choice=new SourceChoice(before.source==Relays::Source::Unset?Relays::Source::Own:before.source,before.own);page->addWidget(choice);
        choice->relays->proxy=Relays::proxyLine();
        page->addWidget(label(tr("Both computers need at least one relay in common. Export yours here and import them there."),"note"));
        const auto refresh=[this]{
            problem->hide();
            save->setEnabled(choice->source()!=Relays::Source::Unset);
            if (isVisible()) grow();
        };
        choice->changed=refresh;choice->relays->changed=refresh;
        connect(buttons,&QDialogButtonBox::accepted,this,[this,changed=std::move(changed)]{
            auto next=before;
            next.source=choice->source();
            if (next.source==Relays::Source::Own && !choice->relays->addTyped()) return;
            next.own=choice->relays->list();
            if (next.source==Relays::Source::Own && next.own.isEmpty()) return complain(tr("Add the address of a relay, or choose the public ones."));
            if (!Relays::save(next)) return complain(tr("The settings could not be saved. See the log for the reason."));
            const bool different=next!=before;
            accept();
            if (different) changed();
        });
        finish();
    }
private:
    const Relays::Settings before;
    SourceChoice *choice;
};
class ProxyDialog final : public Sheet {
public:
    ProxyDialog(QWidget *parent,std::function<void()> changed):Sheet(parent,"proxyDialog",tr("Proxy")),before(Relays::settings()) {
        page->addWidget(label(tr("Some networks reach the internet only through a proxy. Relays, updates and workspaces then go through it. "
                                 "A direct connection between two computers never does."),"note"));
        kind=new ui::Combo;kind->setObjectName("proxyKind");kind->setAccessibleName(tr("Kind of proxy"));
        kind->addItem(tr("No proxy"),int(Relays::Proxy::Direct));kind->addItem(tr("The one of this system"),int(Relays::Proxy::System));
        kind->addItem("HTTP",int(Relays::Proxy::Http));kind->addItem("SOCKS5",int(Relays::Proxy::Socks));
        kind->setCurrentIndex(qMax(0,kind->findData(int(before.proxy.kind))));setting(page,tr("Kind"),kind);
        fields=new QWidget;auto *v=column(fields,0,12);
        auto *where=row(v,8);
        host=field(tr("Address of the proxy"),"proxy.example.org");host->setObjectName("proxyHost");host->setText(before.proxy.host);where->addWidget(host,1);
        port=new QSpinBox;port->setObjectName("proxyPort");port->setAccessibleName(tr("Port"));port->setRange(0,65535);port->setSpecialValueText(tr("Port"));
        port->setButtonSymbols(QAbstractSpinBox::NoButtons);port->setValue(before.proxy.port);port->setMinimumHeight(ui::dp(38));ui::fix(port,86,0);where->addWidget(port);
        auto *who=row(v,8);
        user=field(tr("User name"),tr("User name, if it wants one"));user->setObjectName("proxyUser");user->setText(before.proxy.user);who->addWidget(user,1);
        password=field(tr("Password"),tr("Password"));password->setObjectName("proxyPassword");password->setEchoMode(QLineEdit::Password);
        password->setInputMethodHints(Qt::ImhSensitiveData|Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase);password->setText(before.proxy.password);who->addWidget(password,1);
        page->addWidget(fields);
        auto *check=horizontal(nullptr,12);page->addLayout(check);
        test=action(tr("Test"),Icon::Wifi,"");test->setObjectName("testProxy");check->addWidget(test);
        result=label("","note");check->addWidget(result,1);
        if (Relays::proxyFixed()) {
            for (QWidget *w:std::initializer_list<QWidget *>{kind,fields,save}) w->setEnabled(false);
            page->addWidget(label(tr("This computer names its proxy in FLUXDESK_PROXY, which goes before this setting."),"note"));
        }
        const auto refresh=[this]{
            const auto k=Relays::Proxy::Kind(kind->currentData().toInt());
            fields->setVisible(k==Relays::Proxy::Http || k==Relays::Proxy::Socks);
            problem->hide();result->clear();
            if (stop) stop->store(1);
            test->setEnabled(k!=Relays::Proxy::Direct);
            if (isVisible()) grow();
        };
        connect(kind,&QComboBox::currentIndexChanged,this,[this,refresh]{
            if (!port->value() || port->value()==8080 || port->value()==1080)
                port->setValue(kind->currentData().toInt()==Relays::Proxy::Socks?1080:kind->currentData().toInt()==Relays::Proxy::Http?8080:0);
            refresh();
        });
        for (auto *f:{host,user,password}) connect(f,&QLineEdit::textChanged,this,refresh);
        connect(port,&QSpinBox::valueChanged,this,refresh);
        connect(test,&QPushButton::clicked,this,&ProxyDialog::tryIt);
        connect(buttons,&QDialogButtonBox::accepted,this,[this,changed=std::move(changed)]{
            auto next=before;next.proxy=typed();
            if (const auto why=next.proxy.problem();!why.isEmpty()) return complain(why);
            if (!Relays::save(next)) return complain(tr("The settings could not be saved. See the log for the reason."));
            const bool different=next!=before;
            accept();
            if (different) changed();
        });
        refresh();finish();
    }
    ~ProxyDialog() override {if (stop) stop->store(1);}
private:
    Relays::Proxy typed() const {
        Relays::Proxy p;p.kind=Relays::Proxy::Kind(kind->currentData().toInt());
        if (p.named()) {p.host=host->text().trimmed();p.port=quint16(port->value());p.user=user->text();p.password=password->text();}
        return p;
    }
    void tryIt() {
        const auto proxy=typed();
        if (const auto why=proxy.problem();!why.isEmpty()) return complain(why);
        stop=std::make_shared<std::atomic<quint8>>(quint8(0));
        const auto relay=before.source==Relays::Source::Own && !before.own.isEmpty()?before.own.first():Relays::Relay();
        test->setEnabled(false);result->setText(tr("Checking…"));
        auto *work=new QFutureWatcher<Relays::Trial>(this);
        connect(work,&QFutureWatcherBase::finished,this,[this,work,mine=stop]{
            work->deleteLater();
            if (mine!=stop || mine->load()) return;
            test->setEnabled(true);
            const auto t=work->result();
            const auto text=t.result==Relays::Trial::Works?tr("The way to the relay is open."):t.result==Relays::Trial::Silent?tr("The proxy answers, but it does not reach the relay."):
                t.result==Relays::Trial::Canceled?tr("This system has no proxy at the moment."):t.text();
            result->setText(text);ui::announce(result,text);
        });
        work->setFuture(QtConcurrent::run([relay,proxy,stop=stop]{
            const auto line=proxy.kind==Relays::Proxy::System?Relays::systemProxy().line():proxy.line();
            return line.isEmpty()?Relays::Trial():Relays::attempt(relay,line,*stop);
        }));
    }
    const Relays::Settings before;
    ui::Combo *kind;
    QWidget *fields;
    QLineEdit *host,*user,*password;
    QSpinBox *port;
    QPushButton *test;
    QLabel *result;
    Stop stop;
};
class RelayQuestion final : public Sheet {
public:
    RelayQuestion(QWidget *parent,std::function<void(bool internet)> done):Sheet(parent,"relayQuestion",tr("How should computers find each other?"),540) {
        page->addWidget(label(tr("%1 has no servers of its own. On the same network, and with Tailscale or another VPN, it needs none. "
            "Over the internet, computers meet at a relay. It carries only encrypted data and cannot see what you do.").arg(QApplication::applicationName()),"note"));
        choice=new SourceChoice(Relays::Source::Unset,Relays::settings().own);page->addWidget(choice);
        choice->relays->proxy=Relays::proxyLine();
        page->addWidget(label(tr("You can change this at any time under Settings, Connection."),"subtle"));
        save->setText(tr("Continue"));save->setEnabled(false);
        auto *near=buttons->addButton(tr("Only on the same network"),QDialogButtonBox::ActionRole);near->setObjectName("onlyNearby");
        const auto refresh=[this]{
            problem->hide();save->setEnabled(choice->source()!=Relays::Source::Unset);
            if (isVisible()) grow();
        };
        choice->changed=refresh;choice->relays->changed=refresh;
        connect(near,&QPushButton::clicked,this,[this,done]{accept();done(false);});
        connect(buttons,&QDialogButtonBox::accepted,this,[this,done]{
            auto next=Relays::settings();
            next.source=choice->source();
            if (next.source==Relays::Source::Own && !choice->relays->addTyped()) return;
            next.own=choice->relays->list();
            if (next.source==Relays::Source::Own && next.own.isEmpty()) return complain(tr("Add the address of a relay, or choose the public ones."));
            if (!Relays::save(next)) return complain(tr("The settings could not be saved. See the log for the reason."));
            accept();done(true);
        });
        finish();
    }
private:
    SourceChoice *choice;
};
}
// The next connections go another way.
void Home::connectionChanged() {
    updateInternetAccess();
    refreshNetworks(true);
    if (served) {
        Unattended::apply(streamSettings());
        showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
    }
    stopListeners();refreshDevices();listenForSaved();checkPresence();
}
void Home::openRelays() {
    auto *dialog=new RelayDialog(this,[this]{
        // Whoever chooses relays wants to use them.
        if (internetAccess->isEnabled() && !internetAccess->isChecked()) internetAccess->setChecked(true);
        connectionChanged();
    });
    dialog->open();
}
void Home::openProxy() {
    auto *dialog=new ProxyDialog(this,[this]{
        Relays::lookAtSystem(this,[this]{connectionChanged();});
        connectionChanged();
    });
    dialog->open();
}
// Nobody uses a relay without having chosen it. The first connection that
// needs one asks, and goes on with the answer.
bool Home::askAboutRelays(std::function<void()> then) {
    if (!internetAccess->isChecked() || !Relays::undecided()) return false;
    if (relayQuestion) {relayQuestion->raise();relayQuestion->activateWindow();return true;}
    auto *dialog=new RelayQuestion(this,[this,then=std::move(then)](bool internet){
        if (!internet && internetAccess->isEnabled()) internetAccess->setChecked(false);
        connectionChanged();
        if (then) QMetaObject::invokeMethod(this,then,Qt::QueuedConnection);
    });
    relayQuestion=dialog;
    dialog->open();
    return true;
}
}
