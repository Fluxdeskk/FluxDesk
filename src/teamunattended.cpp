#include "teamunattended.h"
#include "language.h"
#include "home.h"
#include "log.h"
#include "managed.h"
#include "saveddevices.h"
#include "teamvisit.h"
#include "workspace.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageAuthenticationCode>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <openssl/crypto.h>

namespace flux {
namespace {
// The workspace's rule for names and groups.
bool label(const QString &text) {
    static const QRegularExpression pattern(R"(^[\w .@()+-]{1,48}$)",QRegularExpression::UseUnicodePropertiesOption);
    return text.trimmed()==text && pattern.match(text).hasMatch();
}
QByteArray originBytes(const QUrl &origin) {return origin.adjusted(QUrl::StripTrailingSlash).toEncoded();}
QString settingsKey(const QUrl &origin) {
    return "teamUnattended/"+QString::fromLatin1(QCryptographicHash::hash(originBytes(origin),QCryptographicHash::Sha256).toHex());
}
QJsonObject fields(const UnattendedConsent &consent) {
    QJsonArray members;
    for (int id:consent.members) members.append(id);
    return {{"groups",QJsonArray::fromStringList(consent.groups)},{"members",members},{"name",consent.name},{"control",consent.control}};
}
QByteArray tag(const UnattendedConsent &consent,const QUrl &origin,const QByteArray &key) {
    // The origin is part of it, so a list cannot move to another workspace either.
    const auto message="FluxDesk team unattended v1\n"+originBytes(origin)+"\n"+QJsonDocument(fields(consent)).toJson(QJsonDocument::Compact);
    return QMessageAuthenticationCode::hash(message,key,QCryptographicHash::Sha256);
}
QString computerName() {
    QString name;
    for (const QChar c:QSysInfo::machineHostName().section('.',0,0)) if (c.isLetterOrNumber() || QStringLiteral(" ._-").contains(c)) name+=c;
    name=name.trimmed().left(48).trimmed();
    return label(name)?name:tr("This computer");
}
QString originOf(const QUrl &url) {return url.adjusted(QUrl::RemoveUserInfo|QUrl::RemovePath|QUrl::RemoveQuery|QUrl::RemoveFragment).toString();}
// The workspace accepted this computer's list, at the start, after a pause or after a change.
void serving(const QUrl &origin,const UnattendedConsent &consent) {
    qCInfo(lcTeam).noquote()<<QString("This computer offers unattended support through %1 as \"%2\" to %3 group(s)%4, %5.").arg(originOf(origin),consent.name,
        QString::number(consent.groups.size()),consent.members.isEmpty()?QString():QString(" limited to %1 people").arg(consent.members.size()),
        consent.control?"with control":"view only");
}
QLabel *note(const QString &text,const char *style="note") {
    auto *l=new QLabel(text);l->setObjectName(style);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);return l;
}
QPushButton *push(QBoxLayout *layout,const QString &name,std::function<void()> run,const char *style="") {
    auto *b=new QPushButton(name);b->setObjectName(style);b->setAutoDefault(false);b->setCursor(Qt::PointingHandCursor);
    layout->addWidget(b);QObject::connect(b,&QPushButton::clicked,b,std::move(run));return b;
}
QListWidgetItem *choice(QListWidget *list,const QString &text,QVariant id,bool checked) {
    auto *item=new QListWidgetItem(text,list);item->setData(Qt::UserRole,id);
    item->setFlags((item->flags()|Qt::ItemIsUserCheckable)&~Qt::ItemIsEditable);
    item->setCheckState(checked?Qt::Checked:Qt::Unchecked);return item;
}

// In front of everything until the visit ends. Nobody should overlook it, and closing it ends the visit.
// The window that holds the setting cannot open during a visit, so turning it off is here too.
class Notice final : public QWidget {
public:
    Notice(const QString &person,const QString &workspace,bool control,std::function<void()> end,std::function<void()> off)
        : stop(std::move(end)) {
        setObjectName("unattendedNotice");setWindowTitle(tr("Unattended support"));setWindowIcon(mark());
        setWindowFlag(Qt::WindowStaysOnTopHint);setAttribute(Qt::WA_ShowWithoutActivating);setAttribute(Qt::WA_DeleteOnClose);
        auto *rows=new QVBoxLayout(this);rows->setContentsMargins(20,18,20,18);rows->setSpacing(8);
        rows->addWidget(note(tr("Unattended support"),"heading"));
        rows->addWidget(note((control?tr("%1 is connected through %2 and can see and control this computer."):tr("%1 is connected through %2 and can see this computer."))
            .arg(person,workspace),"body"));
        auto *row=new QHBoxLayout;rows->addLayout(row);row->addStretch();
        push(row,tr("Turn off unattended support"),[this,off]{stop={};off();})
            ->setToolTip(tr("Ends this visit and refuses new ones until you allow them again under Teams, Unattended."));
        push(row,tr("End"),[this]{close();},"danger")->setAccessibleName(tr("End unattended support"));
        setFixedWidth(420);adjustSize();
        if (auto *screen=QGuiApplication::primaryScreen()) {
            const auto area=screen->availableGeometry();
            move(area.right()-width()-24,area.top()+24);
        }
    }
    void dismiss() {stop={};close();}
private:
    void closeEvent(QCloseEvent *event) override {
        if (auto end=std::exchange(stop,{})) end();
        QWidget::closeEvent(event);
    }
    std::function<void()> stop;
};
}

bool UnattendedConsent::valid() const {
    if (groups.isEmpty() || groups.size()>32 || members.size()>64 || !label(name)) return false;
    for (const auto &group:groups) if (!label(group) || groups.count(group)>1) return false;
    for (int id:members) if (id<=0 || members.count(id)>1) return false;
    return true;
}
bool UnattendedConsent::admits(int member,const QString &group) const {
    return member>0 && groups.contains(group) && (members.isEmpty() || members.contains(member));
}
std::optional<UnattendedConsent> UnattendedConsent::load(const QUrl &origin) {
    if (!origin.isValid() || origin.host().isEmpty()) return {};
    const auto stored=QSettings().value(settingsKey(origin)).toByteArray();
    if (stored.isEmpty() || stored.size()>16384) return {};
    const auto data=QJsonDocument::fromJson(stored).object();
    if (!data["groups"].isArray() || !data["members"].isArray() || !data["name"].isString() || !data["control"].isBool()
        || !data["tag"].isString()) return {};
    UnattendedConsent consent;
    for (const auto &group:data["groups"].toArray()) {
        if (!group.isString()) return {};
        consent.groups.append(group.toString());
    }
    for (const auto &member:data["members"].toArray()) {
        if (!member.isDouble() || member.toDouble()!=member.toInt()) return {};
        consent.members.append(member.toInt());
    }
    consent.name=data["name"].toString();consent.control=data["control"].toBool();
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity);
    const auto given=QByteArray::fromBase64(data["tag"].toString().toLatin1());
    const auto expected=key.size()==32?tag(consent,origin,key):QByteArray();
    if (!consent.valid() || given.size()!=32 || expected.size()!=32 || CRYPTO_memcmp(given.constData(),expected.constData(),32)) return {};
    return consent;
}
bool UnattendedConsent::save(const QUrl &origin) const {
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity,true);
    if (!valid() || key.size()!=32 || !origin.isValid() || origin.host().isEmpty()) return false;
    auto data=fields(*this);data["tag"]=QString::fromLatin1(tag(*this,origin,key).toBase64());
    QSettings prefs;prefs.setValue(settingsKey(origin),QJsonDocument(data).toJson(QJsonDocument::Compact));prefs.sync();
    return prefs.status()==QSettings::NoError;
}
void UnattendedConsent::clear(const QUrl &origin) {
    QSettings prefs;prefs.remove(settingsKey(origin));prefs.sync();
}
std::optional<UnattendedRequest> UnattendedRequest::parse(const QJsonObject &entry) {
    static const QRegularExpression id("^[0-9a-f]{16}$");
    UnattendedRequest request;
    request.id=entry["id"].toString();request.name=entry["name"].toString();request.group=entry["team"].toString();
    request.viewer=entry["viewer"].toInt();request.control=entry["control"].toBool();
    if (!id.match(request.id).hasMatch() || !entry["viewer"].isDouble() || request.viewer<=0
        || entry["viewer"].toDouble()!=request.viewer || !label(request.name) || !label(request.group) || !entry["control"].isBool()) return {};
    return request;
}

TeamUnattended::TeamUnattended(Team *client) : QObject(client),team(client) {
    timer.setInterval(5000);
    connect(&timer,&QTimer::timeout,this,&TeamUnattended::poll);
    connect(client,&Team::changed,this,&TeamUnattended::sync);
    sync();
}
TeamUnattended *TeamUnattended::of(Team *team) {
    return team?team->findChild<TeamUnattended *>(QString(),Qt::FindDirectChildrenOnly):nullptr;
}
void TeamUnattended::start() {automatic=true;sync();}
void TeamUnattended::sync() {
    const auto origin=team && team->signedIn()?team->origin():QUrl();
    if (origin!=loaded) {
        loaded=origin;current=origin.isEmpty()?std::nullopt:UnattendedConsent::load(origin);
        reported=false;handled.clear();status.clear();resume=QDeadlineTimer();
    }
    if (!automatic || !current) return timer.stop();
    if (!timer.isActive()) {timer.start();QTimer::singleShot(0,this,&TeamUnattended::poll);}
}
std::optional<UnattendedConsent> TeamUnattended::consent() const {
    if (!team || !team->signedIn() || team->origin()!=loaded) return {};
    return current;
}
void TeamUnattended::pause(const QString &why) {
    // An older workspace, a policy that is off or a lost connection: ask again in a minute.
    if (status.isEmpty()) qCWarning(lcTeam).noquote()<<QString("Unattended support through %1 is paused because %2. This computer asks again every minute.")
        .arg(originOf(loaded),why.isEmpty()?"the workspace does not allow it or sent an invalid answer":"a workspace request failed");
    status=why.isEmpty()?tr("Invalid workspace response."):why;reported=false;
    resume.setRemainingTime(60000);
}
QJsonObject TeamUnattended::report(const UnattendedConsent &consent) const {
    auto body=fields(consent);body["installation"]=place;body["enabled"]=true;return body;
}
void TeamUnattended::poll() {
    const auto list=consent();
    if (busy || !list || !resume.hasExpired()) return;
    place=Managed::installation(team->origin(),true);
    if (place.isEmpty()) return;
    busy=true;
    if (!reported) {
        team->call("unattended-report",report(*list),this,[this](QJsonObject reply,QString error){
            busy=false;
            if (!error.isEmpty() || !reply["enabled"].toBool()) return pause(error);
            if (current) serving(loaded,*current);
            reported=true;status.clear();poll();
        });
        return;
    }
    team->call("unattended-poll",{{"installation",place}},this,[this](QJsonObject reply,QString error){
        busy=false;
        if (!error.isEmpty() || !reply["requests"].isArray()) return pause(error);
        status.clear();
        for (const auto &item:reply["requests"].toArray()) {
            auto request=UnattendedRequest::parse(item.toObject());
            if (!request || handled.contains(request->id)) continue;
            handled.append(request->id);
            while (handled.size()>64) handled.removeFirst();
            // The workspace forwards what its copy allows. This computer decides.
            const auto list=consent();
            if (!list || !list->admits(request->viewer,request->group)) {
                qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1 of group \"%2\": this computer's list does not allow them.")
                    .arg(QString::number(request->viewer),request->group);
                refuse(request->id);continue;
            }
            request->control=request->control && list->control;
            emit requested(*request);
        }
    });
}
void TeamUnattended::allow(const UnattendedConsent &next,Done done) {
    if (!done) done=[](QString){};
    if (!team || !team->signedIn()) return done(tr("Sign in to the workspace first."));
    if (!next.valid()) return done(tr("Name this computer and choose at least one group."));
    if (!next.save(team->origin())) return done(tr("Could not save the list on this computer."));
    loaded=team->origin();current=next;handled.clear();resume=QDeadlineTimer();
    // Visits in progress follow the new list at once.
    emit changed();
    place=Managed::installation(loaded,true);
    busy=true;reported=false;
    team->call("unattended-report",report(next),this,[this,done](QJsonObject reply,QString error){
        busy=false;
        if (error.isEmpty() && reply["enabled"].toBool()) {
            if (current) serving(loaded,*current);
            reported=true;status.clear();
        }
        else pause(error);
        sync();
        done(status);
    });
}
void TeamUnattended::turnOff(Done done) {
    const auto origin=team && team->signedIn()?team->origin():loaded;
    current.reset();timer.stop();reported=false;handled.clear();status.clear();
    // The visit ends before anything else, and without the workspace if it is out of reach.
    emit changed();
    if (origin.isEmpty()) return done?done({}):void();
    qCInfo(lcTeam).noquote()<<"Turned off unattended support through"<<originOf(origin)+".";
    UnattendedConsent::clear(origin);
    const auto installation=Managed::installation(origin);
    if (!team || !team->signedIn() || team->origin()!=origin || installation.isEmpty()) return done?done({}):void();
    team->call("unattended-report",{{"installation",installation},{"enabled",false}},this,[done](QJsonObject,QString error){
        if (done) done(error);
    });
}
bool TeamUnattended::admits(const QJsonObject &claimer,int expected) const {
    const auto list=consent();
    const auto id=claimer["id"],group=claimer["team"],name=claimer["name"];
    return list && expected>0 && id.isDouble() && id.toDouble()==expected && group.isString() && name.isString()
        && label(name.toString()) && list->admits(expected,group.toString());
}
void TeamUnattended::refuse(const QString &id) {
    if (team && team->signedIn() && !place.isEmpty())
        team->call("unattended-refuse",{{"id",id},{"installation",place}},this,[](QJsonObject,QString){});
}
void TeamUnattended::attach(TeamShare *share,Link *link,const UnattendedRequest &request) {
    struct Visit {QString name,group;bool control=false,admitted=false;QPointer<Notice> notice;};
    auto visit=std::make_shared<Visit>();
    visit->name=request.name;visit->group=request.group;visit->control=request.control;
    QPointer<Link> guard(link);
    const auto stop=[guard](const QString &why){
        if (guard) QMetaObject::invokeMethod(guard,[guard,why]{if (guard) guard->stop(why);});
    };
    share->restrict(request.id,[self=QPointer<TeamUnattended>(this),visit,expected=request.viewer](const QJsonObject &claimer){
        if (!self || !self->admits(claimer,expected)) {
            qCWarning(lcTeam).noquote()<<QString("Refused the lease for the unattended visit that member #%1 asked for: it names member #%2 of group \"%3\".")
                .arg(QString::number(expected),QString::number(claimer["id"].toInt()),claimer["team"].toString());
            return false;
        }
        // Every lease is checked again. The first one starts the visit.
        if (!std::exchange(visit->admitted,true))
            qCInfo(lcTeam).noquote()<<QString("Admitted unattended support for member #%1 of group \"%2\".").arg(QString::number(expected),claimer["team"].toString());
        visit->name=claimer["name"].toString();visit->group=claimer["team"].toString();
        return true;
    });
    // No prompt: the first lease names the person, and capture starts only if this computer agrees.
    connect(link,&Link::pending,share,[share]{if (share->ready()) share->approve();});
    connect(this,&TeamUnattended::changed,share,[this,visit,stop,expected=request.viewer]{
        const auto list=consent();
        if (!list) return stop(tr("Unattended support was turned off on this computer."));
        if (!list->admits(expected,visit->group) || (visit->control && !list->control))
            stop(tr("This computer no longer allows this visit."));
    });
    connect(link,&Link::started,share,[self=QPointer<TeamUnattended>(this),visit,stop,workspace=team?team->title():QString()](const Config &cfg,bool){
        visit->control=cfg.control;
        visit->notice=new Notice(visit->name,workspace,cfg.control,[stop]{stop(tr("Ended on this computer."));},
                                 [self]{if (self) self->turnOff();});
        visit->notice->show();
    });
    const auto close=[visit]{if (visit->notice) visit->notice->dismiss();};
    connect(link,&Link::finished,share,close);
    connect(share,&QObject::destroyed,this,close);
}
void TeamUnattended::visit(Team *team,int computer,bool control,const QString &code,QObject *context,
                           std::function<void(QString,QString)> done) {
    visitTeamComputer(team,computer,control,code,context,std::move(done));
}

void Home::hostUnattended(const UnattendedRequest &request) {
    // Only an idle window takes a visit, as with saved Personal access.
    const auto idle=[this]{
        return !busy() && sessions.isEmpty() && team->signedIn() && !workspaceDialog
               && !QApplication::activeModalWidget() && !QApplication::activePopupWidget();
    };
    if (!idle()) {
        qCInfo(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: this computer is busy.").arg(request.viewer);
        return unattended->refuse(request.id);
    }
    // Answer with the policy and permissions of this moment.
    team->call("directory",{},this,[this,request,idle](QJsonObject,QString error){
        const auto consent=unattended->consent();
        if (!error.isEmpty() || !idle() || !consent || !consent->admits(request.viewer,request.group)) {
            qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2.").arg(QString::number(request.viewer),
                !error.isEmpty()?"the workspace directory could not be loaded":!idle()?"this computer became busy":"this computer's list does not allow them");
            return unattended->refuse(request.id);
        }
        const auto rules=team->rules();
        const int allowed=team->permissions(request.viewer);
        Config cfg;
        cfg.mode=Mode(modes->checkedId());cfg.fps=rates->currentData().toInt();cfg.mbps=mbps->value();
        cfg.resolution=resolutions->currentData().toInt();
        cfg.control=request.control && consent->control && (allowed&32);
        QString why;
        // Every display the policy allows. The Wayland screen picker needs someone here.
        for (const auto &display:displays()) {
            if (display.portal) why=tr("Wayland asks someone to pick the screen.");
            else if (supported(display.pixels) && cfg.screens.size()<rules["displays"].toInt()) cfg.screens.append(display);
        }
        // Chat and the board let someone who is there talk to the visitor. Nothing else was agreed to.
        cfg.options=Managed::shareDefaults();
        cfg.options.tools=Team::tools(allowed)&(Chat|Board);
        Managed::enforce(cfg.options);
        cfg.options.invitationSeconds=120;
        QHostAddress ip;
        online=!rules["lan"].toBool();cfg.automaticNetwork=online;cfg.relays=online?relayAccess():RelayAccess::Disabled;
        if (!online) for (const auto &net:QNetworkInterface::allInterfaces()) {
            if (!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
            for (const auto &entry:net.addressEntries())
                if (ip.isNull() && entry.ip().protocol()==QAbstractSocket::IPv4Protocol && entry.ip().isPrivateUse()) ip=entry.ip();
        }
        if (why.isEmpty() && (cfg.screens.isEmpty() || !cfg.supportedDisplays())) why=tr("No display can be shared.");
        if (why.isEmpty() && !online && ip.isNull()) why=tr("The team requires a local network.");
        if (why.isEmpty()) why=team->apply(cfg,request.viewer,online);
        if (why.isEmpty() && !requestPermissions(cfg.control,why) && why.isEmpty()) why=tr("Permission missing.");
        if (!why.isEmpty()) {
            qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2").arg(QString::number(request.viewer),why);
            unattended->refuse(request.id);
            return showNotice(tr("Unattended support for %1 was refused. %2").arg(request.name,why));
        }
        qCInfo(lcTeam).noquote()<<QString("Hosting unattended support for member #%1 of group \"%2\" on %3 display(s), %4, %5.")
            .arg(QString::number(request.viewer),request.group,QString::number(cfg.screens.size()),cfg.control?"with control":"view only",
                 online?"over the internet":"on the local network");
        setup(Role::Host);
        shareRequest=cfg;
        teamShare=new TeamShare(team,link,request.viewer,cfg,this);
        unattended->attach(teamShare,link,request);
        connect(teamShare,&TeamShare::published,this,[this,name=request.name]{
            status(tr("Unattended support"),tr("Waiting for %1 to connect through %2.").arg(name,team->title()));
        });
        status(tr("Unattended support"),tr("%1 asked to connect through %2. This computer checks who claims the visit before sharing.").arg(request.name,team->title()));
        access->setText(QString(cfg.control?tr("Keyboard and mouse"):tr("View only"))+"   ·   "+tr("Unattended support"));
        cancel->setText(tr("End"));
        QMetaObject::invokeMethod(link,[l=link,cfg,ip,remote=online]{if (remote) l->hostInternet(cfg);else l->host(cfg,ip);});
    });
}

void Workspace::unattended() {
    const auto info=features("unattended");
    const bool workspaceAdmin=admin && data["department"].toString().isEmpty();
    if (info.isEmpty() || (!info["enabled"].toBool() && !workspaceAdmin)) return;
    auto *v=page(tr("Unattended"));
    if (workspaceAdmin) {
        v->addWidget(note(tr("Workspace policy"),"field"));
        auto *row=new QHBoxLayout;v->addLayout(row);
        auto *on=new QCheckBox(tr("Allow unattended support on computers whose people turn it on"));
        auto *code=new QCheckBox(tr("Require an authenticator code"));
        on->setChecked(info["enabled"].toBool());code->setChecked(info["mfa"].toBool());
        auto *rules=new QVBoxLayout;rules->addWidget(on);rules->addWidget(code);row->addLayout(rules,1);
        push(row,tr("Save policy"),[this,on,code]{
            if (QMessageBox::question(this,tr("Unattended support"),tr("Save the policy and end unattended visits in progress?"))!=QMessageBox::Yes) return;
            execute("unattended-policy",{{"enabled",on->isChecked()},{"mfa",code->isChecked()}});
        });
    }
    if (!info["enabled"].toBool()) return v->addStretch();
    auto *client=TeamUnattended::of(team);
    if (client && canHost && QStringList{"owner","admin","member"}.contains(team->role())) {
        v->addWidget(note(tr("This computer"),"field"));
        const auto consent=client->consent();
        auto *allow=new QCheckBox(tr("Allow unattended support from my workspace"));allow->setObjectName("allowUnattended");
        allow->setChecked(consent.has_value());v->addWidget(allow);
        auto *form=new QWidget;auto *fieldsLayout=new QFormLayout(form);fieldsLayout->setContentsMargins(0,0,0,0);v->addWidget(form);
        auto *alias=new QLineEdit(consent?consent->name:computerName());alias->setMaxLength(48);
        fieldsLayout->addRow(tr("Name in the workspace"),alias);
        QStringList known;
        for (const auto &entry:data["members"].toArray()) known.append(entry.toObject()["team"].toString());
        if (consent) known+=consent->groups;
        known.removeDuplicates();known.sort();
        auto *groups=new QListWidget;groups->setAccessibleName(tr("Groups that may connect"));groups->setMaximumHeight(92);
        for (const auto &group:known) choice(groups,group,group,consent && consent->groups.contains(group));
        auto *other=new QLineEdit;other->setMaxLength(48);other->setPlaceholderText(tr("Another group, exactly as named"));
        fieldsLayout->addRow(tr("Groups that may connect"),groups);fieldsLayout->addRow(QString(),other);
        auto *people=new QListWidget;people->setAccessibleName(tr("Only these people"));people->setMaximumHeight(92);
        for (const auto &entry:data["members"].toArray()) {
            const auto m=entry.toObject();const int id=m["id"].toInt();
            if (id!=data["me"].toInt()) choice(people,m["name"].toString()+"  ·  "+m["team"].toString(),id,consent && consent->members.contains(id));
        }
        fieldsLayout->addRow(tr("Only these people (optional)"),people);
        auto *control=new QCheckBox(tr("Allow keyboard and mouse control"));
        control->setEnabled(team->rules()["allow"].toInt()&32);control->setChecked(control->isEnabled() && consent && consent->control);
        if (!control->isEnabled()) control->setToolTip(tr("The team policy allows viewing only."));
        fieldsLayout->addRow(QString(),control);
        v->addWidget(note(tr("While FluxDesk is open and signed in here, the people you choose can connect without asking. "
                          "Named people must also be in a chosen group. A notice names whoever is connected and can end the visit. "
                          "Turning this off ends a visit in progress at once.")));
        auto *row=new QHBoxLayout;v->addLayout(row);
        auto *state=note(client->state(),"warning");row->addWidget(state,1);
        auto *save=push(row,tr("Save"),[this,client,alias,groups,other,people,control,state]{
            UnattendedConsent next;next.name=alias->text().trimmed();next.control=control->isEnabled() && control->isChecked();
            for (int i=0;i<groups->count();++i) if (groups->item(i)->checkState()==Qt::Checked) next.groups.append(groups->item(i)->text());
            if (!other->text().trimmed().isEmpty()) next.groups.append(other->text().trimmed());
            next.groups.removeDuplicates();
            for (int i=0;i<people->count();++i) if (people->item(i)->checkState()==Qt::Checked) next.members.append(people->item(i)->data(Qt::UserRole).toInt());
            if (!next.valid()) return state->setText(tr("Name this computer and choose up to 32 groups with valid names."));
            // Ask for screen and input access now, while someone is here to answer.
            QString why;
            for (const auto &display:displays()) if (display.portal) why=tr("Unattended support needs X11. The Wayland screen picker asks someone each time.");
            if (why.isEmpty() && !requestPermissions(next.control,why) && why.isEmpty()) why=tr("Permission missing.");
            if (!why.isEmpty()) return state->setText(why);
            state->setText(tr("Saving…"));
            client->allow(next,[w=QPointer<Workspace>(this),state](QString error){
                if (w) state->setText(error.isEmpty()?tr("On. The workspace lists this computer while FluxDesk is open and signed in."):error);
            });
        },"primary");
        form->setEnabled(allow->isChecked());save->setEnabled(allow->isChecked());
        connect(allow,&QCheckBox::toggled,this,[this,client,form,save,state](bool on){
            form->setEnabled(on);save->setEnabled(on);
            if (on || !client->consent()) return;
            client->turnOff([w=QPointer<Workspace>(this),state](QString error){
                if (w) state->setText(error.isEmpty()?tr("Off. A visit in progress has ended."):tr("Off on this computer. %1").arg(error));
            });
        });
    }
    v->addWidget(note(tr("Computers you can support"),"field"));
    auto *list=new QTableWidget(0,4);list->setObjectName("unattendedComputers");
    list->setHorizontalHeaderLabels({tr("Computer"),tr("Person"),tr("Status"),tr("Access")});
    list->verticalHeader()->hide();list->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setSelectionMode(QAbstractItemView::SingleSelection);list->setMinimumHeight(78);v->addWidget(list,1);
    for (const auto &entry:info["computers"].toArray()) {
        const auto c=entry.toObject();const int r=list->rowCount();list->insertRow(r);
        const QStringList cells{c["name"].toString(),name(c["owner"].toInt()),c["online"].toBool()?tr("Online"):tr("Offline"),
                                c["control"].toBool()?tr("Keyboard and mouse"):tr("View only")};
        for (int i=0;i<cells.size();++i) {
            auto *item=new QTableWidgetItem(cells[i]);item->setData(Qt::UserRole,c["id"].toInt());
            item->setData(Qt::UserRole+1,c["control"].toBool());list->setItem(r,i,item);
        }
    }
    auto *row=new QHBoxLayout;v->addLayout(row);
    row->addWidget(note(list->rowCount()?tr("The person there sees a notice naming you and can end the visit."):
                        tr("No computer allows unattended support from you yet.")),1);
    auto *control=new QCheckBox(tr("Ask for keyboard and mouse"));row->addWidget(control);
    auto *go=push(row,tr("Connect"),[this,list,control,info]{
        auto *item=list->currentItem();
        if (!item) return status->setText(tr("Select a computer first."));
        QString code;
        if (info["mfa"].toBool() || data["stepUp"].toBool()) {
            bool ok=false;
            code=QInputDialog::getText(this,tr("Confirm identity"),tr("Enter a fresh workspace authenticator code."),QLineEdit::Password,{},&ok).trimmed();
            if (!ok) return;
        }
        tabs->setEnabled(false);status->setText(tr("Waiting for %1 to answer…").arg(list->item(item->row(),0)->text()));
        TeamUnattended::visit(team,item->data(Qt::UserRole).toInt(),control->isChecked() && item->data(Qt::UserRole+1).toBool(),code,this,
            [w=QPointer<Workspace>(this)](QString link,QString error){
                if (!w) return;
                w->tabs->setEnabled(true);w->status->setText(error);
                if (link.isEmpty()) return;
                w->accept();emit w->connectTo(link);
            });
    },"primary");
    go->setEnabled(list->rowCount()>0);
}
}
