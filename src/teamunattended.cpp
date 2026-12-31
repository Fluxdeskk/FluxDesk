#include "teamunattended.h"
#include "desktopasks.h"
#include "startup.h"
#include "unattended.h"
#include "language.h"
#include "home.h"
#include "log.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include "managed.h"
#include "saveddevices.h"
#include "places.h"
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
// The workspace's rule for computers and groups.
bool label(const QString &text) {
    static const QRegularExpression pattern(R"(^[\w .@()+-]{1,48}$)",QRegularExpression::UseUnicodePropertiesOption);
    return text.trimmed()==text && pattern.match(text).hasMatch();
}
// A person may also be called D'Angelo.
bool personal(const QString &text) {return label(QString(text).replace('\'','.').replace(QChar(0x2019),'.'));}
QByteArray originBytes(const QUrl &origin) {return origin.adjusted(QUrl::StripTrailingSlash).toEncoded();}
QString settingsKey(const QUrl &origin) {
    return "teamUnattended/"+QString::fromLatin1(QCryptographicHash::hash(originBytes(origin),QCryptographicHash::Sha256).toHex());
}
QJsonObject fields(const UnattendedConsent &consent) {
    QJsonArray members;
    for (int id:consent.members) members.append(id);
    QJsonObject result{{"groups",QJsonArray::fromStringList(consent.groups)},{"members",members},{"name",consent.name},{"control",consent.control}};
    // Only what was granted, so that a list from before stays signed, and an older workspace understands it.
    if (consent.own) {result["own"]=true;result["owner"]=consent.owner;}
    if (consent.clipboard) result["clipboard"]=true;
    if (consent.files) result["files"]=true;
    if (consent.recording) result["recording"]=true;
    return result;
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
    if ((groups.isEmpty() && !own) || (own && owner<=0) || groups.size()>32 || members.size()>64 || !label(name)) return false;
    for (const auto &group:groups) if (!label(group) || groups.count(group)>1) return false;
    for (int id:members) if (id<=0 || members.count(id)>1) return false;
    return true;
}
bool UnattendedConsent::admits(int member,const QString &group) const {
    if (own && member>0 && member==owner) return true;
    return member>0 && groups.contains(group) && (members.isEmpty() || members.contains(member));
}
std::optional<UnattendedConsent> UnattendedConsent::load(const QUrl &origin) {
    if (!origin.isValid() || origin.host().isEmpty()) return {};
    const auto stored=QSettings().value(settingsKey(origin)).toByteArray();
    const auto data=QJsonDocument::fromJson(stored.size()>16384?QByteArray():stored).object();
    const auto read=unpack(stored);
    if (!read || !data["tag"].isString()) return {};
    const auto &consent=*read;
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity);
    const auto given=QByteArray::fromBase64(data["tag"].toString().toLatin1());
    const auto expected=key.size()==32?tag(consent,origin,key):QByteArray();
    if (!consent.valid() || given.size()!=32 || expected.size()!=32 || CRYPTO_memcmp(given.constData(),expected.constData(),32)) return {};
    return consent;
}
QByteArray UnattendedConsent::pack() const {return QJsonDocument(fields(*this)).toJson(QJsonDocument::Compact);}
std::optional<UnattendedConsent> UnattendedConsent::unpack(const QByteArray &stored) {
    if (stored.isEmpty() || stored.size()>16384) return {};
    const auto data=QJsonDocument::fromJson(stored).object();
    if (!data["groups"].isArray() || !data["members"].isArray() || !data["name"].isString() || !data["control"].isBool()) return {};
    UnattendedConsent consent;
    consent.own=data["own"].toBool();consent.owner=data["owner"].toInt();consent.clipboard=data["clipboard"].toBool();consent.files=data["files"].toBool();
    consent.recording=data["recording"].toBool();
    for (const auto &group:data["groups"].toArray()) {
        if (!group.isString()) return {};
        consent.groups.append(group.toString());
    }
    for (const auto &member:data["members"].toArray()) {
        if (!member.isDouble() || member.toDouble()!=member.toInt()) return {};
        consent.members.append(member.toInt());
    }
    consent.name=data["name"].toString();consent.control=data["control"].toBool();
    if (!consent.valid()) return {};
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
        || entry["viewer"].toDouble()!=request.viewer || !personal(request.name) || !label(request.group) || !entry["control"].isBool()) return {};
    if (entry["flags"].isDouble()) request.flags=entry["flags"].toInt()&511;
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
        loaded=origin;current=origin.isEmpty()?std::nullopt:team->computer()?given:UnattendedConsent::load(origin);
        reported=false;number=0;handled.clear();status.clear();resume=QDeadlineTimer();
        busy=false; // Answers to what was under way no longer arrive.
    }
    if (!automatic || !current) return timer.stop();
    if (!timer.isActive()) {timer.start();QTimer::singleShot(0,this,&TeamUnattended::poll);}
}
std::optional<UnattendedConsent> TeamUnattended::consent() const {
    if (!team || !team->signedIn() || team->origin()!=loaded) return {};
    return current;
}
void TeamUnattended::pause(const QString &why,int code) {
    if (team->computer() && code==401) {
        // Its owner or an administrator ended it there. The next sign-in here enrolls it again.
        qCWarning(lcTeam).noquote()<<"The workspace at"<<originOf(loaded)<<"no longer knows the key of this computer.";
        current.reset();timer.stop();
        emit enrolled(false);
        return;
    }
    // An older workspace, a policy that is off or a lost connection: ask again in a minute.
    if (status.isEmpty()) qCWarning(lcTeam).noquote()<<QString("Unattended support through %1 is paused because %2. This computer asks again every minute.")
        .arg(originOf(loaded),why.isEmpty()?"the workspace does not allow it or sent an invalid answer":"a workspace request failed");
    status=why.isEmpty()?tr("Invalid workspace response."):why;reported=false;
    // Right after a start the network may take a moment.
    resume.setRemainingTime(code?60000:10000);
}
QJsonObject TeamUnattended::report(const UnattendedConsent &consent) const {
    auto body=fields(consent);body.remove("owner");body["installation"]=place;body["enabled"]=true;return body;
}
void TeamUnattended::poll() {
    const auto list=consent();
    if (busy || !list || !resume.hasExpired() || (elsewhere && reported)) return;
    if (!team->computer()) place=Managed::installation(team->origin(),true);
    if (place.isEmpty()) return;
    busy=true;
    if (team->computer()) reported=true; // Its owner did that.
    if (!reported) {
        team->send("unattended-report",report(*list),this,[this](int code,QJsonObject reply,QString error){
            busy=false;
            if (!error.isEmpty() || !reply["enabled"].toBool()) return pause(error,code);
            if (current) serving(loaded,*current);
            reported=true;status.clear();
            settled(reply,false);
            poll();
        });
        return;
    }
    team->send("unattended-poll",{{"installation",place}},this,[this](int code,QJsonObject reply,QString error){
        busy=false;
        if (!error.isEmpty() || !reply["requests"].isArray()) return pause(error,code);
        status.clear();
        // The window that shows a visit at this computer can turn it off as well, in a process of its own.
        if (!team->computer() && !reply["requests"].toArray().isEmpty()) {
            QSettings().sync();
            current=UnattendedConsent::load(loaded);
            if (!current) return timer.stop();
        }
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
            if (team->computer()) team->learn(reply["policy"].toObject(),request->viewer,request->name,request->group,qMax(0,request->flags));
            emit requested(*request);
        }
    });
}
namespace {
constexpr char enrolledAt[]="teamComputer/origin",enrolledTitle[]="teamComputer/title",enrolledPlace[]="teamComputer/place";
// Kept as the keys of saved access are, which also let someone in while nobody is here.
constexpr char enrolledKey[]="reconnect/team-computer";
}
// The workspace has this list now. A key it gave out before still works with it.
void TeamUnattended::settled(const QJsonObject &reply,bool chosen) {
    number=reply["computer"].toInt();
    // One workspace at a time has this computer when nobody is signed in. Only a choice made here changes which.
    const auto at=QSettings().value(enrolledAt).toString();
    if (!chosen && !at.isEmpty() && at!=originOf(loaded)) return;
    const auto mine=enrollment();
    if (reply["enrolled"].toBool() && mine && originOf(mine->origin)==originOf(loaded) && mine->place==place) emit enrolled(true);
    else enroll();
}
// With a key of its own this computer is there after a restart, although
// nobody signs in to the workspace. A workspace from before has no such keys.
void TeamUnattended::enroll() {
    // A key made with a device certificate works only with it, and that is with the person.
    if (team->computer() || team->tls() || team->features()["unattended"].toObject()["version"].toInt()<2) return;
    team->call("unattended-enroll",{{"installation",place}},this,[this,origin=loaded,title=team->title(),installed=place](QJsonObject reply,QString error){
        const auto key=reply["key"].toString().toLatin1();
        if (!error.isEmpty() || key.size()!=43 || origin!=loaded) {qCWarning(lcTeam).noquote()<<"This computer could not be enrolled:"<<error;return;}
        if (!Saved::keep(enrolledKey,key)) {
            qCWarning(lcTeam)<<"The key of this computer could not be kept, so it answers only while someone is signed in.";
            return;
        }
        QSettings prefs;prefs.setValue(enrolledAt,originOf(origin));prefs.setValue(enrolledTitle,title);prefs.setValue(enrolledPlace,installed);
        qCInfo(lcTeam).noquote()<<"This computer is enrolled at"<<originOf(origin)+". It answers although nobody is signed in there.";
        emit enrolled(true);
    });
}
std::optional<TeamUnattended::Enrolled> TeamUnattended::enrollment() {
    const QUrl origin(QSettings().value(enrolledAt).toString());
    if (!origin.isValid() || origin.host().isEmpty()) return {};
    const auto consent=UnattendedConsent::load(origin);
    const auto key=Saved::kept(enrolledKey);
    const auto place=QSettings().value(enrolledPlace).toString();
    if (!consent || key.size()!=43 || place.size()!=32) return {};
    return Enrolled{origin,key,QSettings().value(enrolledTitle).toString().left(80),place,*consent};
}
QByteArray TeamUnattended::mark() {const auto computer=enrollment();return computer?computer->mark():QByteArray();}
QByteArray TeamUnattended::Enrolled::mark() const {
    return QCryptographicHash::hash("FluxDesk team computer v1\n"+key+"\n"+pack(),QCryptographicHash::Sha256).toHex();
}
QByteArray TeamUnattended::Enrolled::pack() const {
    return QJsonDocument(QJsonObject{{"origin",originOf(origin)},{"title",title},{"place",place},{"consent",QString::fromUtf8(consent.pack())}}).toJson(QJsonDocument::Compact);
}
std::optional<TeamUnattended::Enrolled> TeamUnattended::Enrolled::unpack(const QByteArray &info,const QByteArray &key) {
    const auto o=QJsonDocument::fromJson(info).object();
    const auto consent=UnattendedConsent::unpack(o["consent"].toString().toUtf8());
    const QUrl origin(o["origin"].toString());
    if (!consent || key.size()!=43 || origin.host().isEmpty() || o["place"].toString().size()!=32) return {};
    return Enrolled{origin,key,o["title"].toString().left(80),o["place"].toString(),*consent};
}
void TeamUnattended::forget() {
    if (Saved::kept(enrolledKey).isEmpty() && !QSettings().contains(enrolledAt)) return;
    Saved::keep(enrolledKey,{});
    QSettings().remove("teamComputer");
}
void TeamUnattended::answerAs(const Enrolled &computer) {
    given=computer.consent;place=computer.place;
    if (team->actAs(computer.origin,computer.key,computer.title)) start();
}
void TeamUnattended::allow(const UnattendedConsent &next,Done done) {
    if (!done) done=[](QString){};
    if (!team || !team->signedIn()) return done(tr("Sign in to the workspace first."));
    if (!next.valid()) return done(tr("Name this computer and choose at least one group."));
    if (!next.save(team->origin())) return done(tr("Could not save the list on this computer."));
    loaded=team->origin();current=next;handled.clear();resume=QDeadlineTimer();
    // Visits in progress follow the new list at once, and so does what answers before sign-in.
    emit changed();
    if (enrollment()) emit enrolled(true);
    place=Managed::installation(loaded,true);
    busy=true;reported=false;
    team->send("unattended-report",report(next),this,[this,done](int code,QJsonObject reply,QString error){
        busy=false;
        if (error.isEmpty() && reply["enabled"].toBool()) {
            if (current) serving(loaded,*current);
            reported=true;status.clear();
            settled(reply,true);
        }
        else pause(error,code);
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
    const auto installation=team && team->computer()?place:Managed::installation(origin);
    const auto own=enrollment();
    const bool mine=own && originOf(own->origin)==originOf(origin);
    if (mine) forget();
    UnattendedConsent::clear(origin);
    emit enrolled(false);
    if (!team || !team->signedIn() || team->origin()!=origin || installation.isEmpty()) return done?done({}):void();
    team->call("unattended-report",{{"installation",installation},{"enabled",false}},this,[done,own,again=mine && !team->computer()](QJsonObject,QString error){
        if (error.isEmpty() || !again) return done?done(error):void();
        // The sign-in may have ended there. The computer's own key can still say so.
        auto *station=new Team(qApp);
        if (!station->actAs(own->origin,own->key,own->title)) {station->deleteLater();return done?done(error):void();}
        station->call("unattended-report",{{"installation",own->place},{"enabled",false}},station,[station,done](QJsonObject,QString problem){
            station->deleteLater();
            if (done) done(problem);
        });
    });
}
void TeamUnattended::endRecording() {
    if (!current || !current->recording) return;
    auto less=*current;less.recording=false;
    if (!team->computer()) return allow(less,{});
    // With its own key this computer cannot change what the workspace shows. It decides here, and the next sign-in tells it.
    if (UnattendedConsent::load(loaded)) less.save(loaded);
    current=given=less;
}
bool TeamUnattended::admits(const QJsonObject &claimer,int expected) const {
    const auto list=consent();
    const auto id=claimer["id"],group=claimer["team"],name=claimer["name"];
    return list && expected>0 && id.isDouble() && id.toDouble()==expected && group.isString() && name.isString()
        && personal(name.toString()) && list->admits(expected,group.toString());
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
    connect(this,&TeamUnattended::changed,share,[this,visit,stop,guard,expected=request.viewer,tools=share->tools()&(Clipboard|Files)]{
        const auto list=consent();
        if (!list) return stop(tr("Unattended support was turned off on this computer."));
        if (!list->admits(expected,visit->group) || (visit->control && !list->control) || (tools&~((list->clipboard?Clipboard:0)|(list->files?Files:0))))
            return stop(tr("This computer no longer allows this visit."));
        if (guard && !list->recording) QMetaObject::invokeMethod(guard,&Link::withdrawRecording); // The visit goes on without.
    });
    connect(link,&Link::started,share,[self=QPointer<TeamUnattended>(this),visit,stop,workspace=team?team->title():QString()](const Config &cfg,bool){
        visit->control=cfg.control;
        if (!qobject_cast<QApplication *>(qApp)) return; // The companion window says it, once someone is signed in.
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

// While nobody is signed in to the workspace here, this computer answers for
// itself, unless the process at the sign-in screen does. That one goes by the
// list it was given, so after a change here it has to leave the workspace.
void Home::takeStation() {
    // A visit through it goes on. The next look comes when that is over.
    if (teamShare && station && teamShare->client()==station) return;
    const auto computer=TeamUnattended::enrollment();
    const auto service=Unattended::status();
    bool theirs=service.answersTeam();
    if (theirs && (!computer || computer->mark()!=service.team)) theirs=!Unattended::leaveTeam(); // Two would answer, one of them by the old list.
    servedTeam=theirs;
    // Behind a sign-in screen, the process there answers as well.
    const bool here=!theirs && !aside;
    unattended->leaveTo(!here);
    if (computer && here && !team->signedIn() && !going) {
        if (stationMark==computer->mark() && station) return;
    } else if (!station) return;
    if (station) std::exchange(station,nullptr)->deleteLater();
    stationMark.clear();
    if (computer && here && !team->signedIn() && !going) {
        station=new Team(this);
        stationMark=computer->mark();
        auto *answers=new TeamUnattended(station);
        connect(answers,&TeamUnattended::requested,this,[this,answers](const UnattendedRequest &request){hostUnattended(answers,request);});
        connect(answers,&TeamUnattended::enrolled,this,[this,title=computer->title](bool on){
            enrolled(on);
            // Nobody turned it off here, so the person should know that this computer is no longer there for others.
            if (!on) showNotice(tr("%1 no longer knows this computer. For unattended support, sign in to it here again.").arg(title));
        });
        answers->answerAs(*computer);
        qCInfo(lcTeam).noquote()<<"This computer answers requests from"<<originOf(computer->origin)<<"with its own key.";
    }
    keepAwake();
}
void Home::enrolled(bool on) {
    // Its key is worth nothing anymore, or the list is gone.
    if (!on) TeamUnattended::forget();
    // People will come over the internet, so someone chooses the relays while they are here.
    else askAboutRelays({});
#ifdef FLUX_LOGIN_AGENT
    LoginWindow::publish(Saved::devices(true));
#endif
    QTimer::singleShot(0,this,&Home::takeStation);
}
// Whether people of a workspace can come in through this window without anyone here.
bool Home::answersWorkspace() const {
    return station || (team->signedIn() && unattended->answers());
}
bool Home::comesBack() const {
    return (reconnecting && pendingDevice.control && pendingDevice.key.size()==32) ||
           (teamShare && teamShare->unattended() && shareRequest.resumable && shareRequest.control);
}
void Home::hostUnattended(TeamUnattended *by,const UnattendedRequest &request) {
    auto *team=by->client();
    if (team->computer()) {
        QSettings().sync();
        if (TeamUnattended::mark()!=stationMark) {
            by->refuse(request.id);
            QTimer::singleShot(0,this,&Home::takeStation);
            return;
        }
    }
    // Only an idle window takes a visit, as with saved Personal access.
    const auto idle=[this,by]{
        return !busy() && sessions.isEmpty() && by->client()->signedIn() && !workspaceDialog
               && !QApplication::activeModalWidget() && !QApplication::activePopupWidget();
    };
    if (!idle()) {
        qCInfo(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: this computer is busy.").arg(request.viewer);
        return by->refuse(request.id);
    }
    // Answer with the policy and permissions of this moment.
    const auto answer=[this,by,request,idle](QJsonObject,QString error){
        const auto consent=by->consent();
        if (!error.isEmpty() || !idle() || !consent || !consent->admits(request.viewer,request.group)) {
            qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2.").arg(QString::number(request.viewer),
                !error.isEmpty()?"the workspace directory could not be loaded":!idle()?"this computer became busy":"this computer's list does not allow them");
            return by->refuse(request.id);
        }
        const auto present=displays();
        if (!present.isEmpty() || !request.control || !consent->control) {hostFor(by,request,present);return;}
        // The screen only sleeps, or there is no monitor. Whoever controls this computer gets one made, as a saved device does.
        Saved::Device visitor;
        visitor.key=QByteArray(32,0);visitor.name=request.name;visitor.control=visitor.everyDisplay=true;
        const QPointer<TeamUnattended> still(by);
        admitWithoutDisplays(visitor,std::make_shared<std::atomic_bool>(false),
            [this,still,request](const Config &found){return still && hostFor(still,request,found.screens);},
            [still,request]{if (still) still->refuse(request.id);});
    };
    // The request itself brought all of that to an enrolled computer.
    if (team->computer()) answer({},{});
    else team->call("directory",{},this,answer);
}
// Whether it hosts that visit now. It starts once the workspace names who claimed it.
bool Home::hostFor(TeamUnattended *by,const UnattendedRequest &request,const QVector<Display> &present) {
    auto *team=by->client();
    const auto consent=by->consent();
    if (!consent || busy()) {by->refuse(request.id);return false;}
    const auto rules=team->rules();
    const int allowed=team->permissions(request.viewer);
    Config cfg;
    cfg.mode=Mode(modes->checkedId());cfg.fps=rates->currentData().toInt();cfg.mbps=mbps->value();cfg.pictureChoice=viewersChoose();
    cfg.resolution=resolutions->currentData().toInt();
    cfg.control=request.control && consent->control && (allowed&32);
    QString why;
    // Every display the policy allows. A desktop that asks which one needs someone here.
    for (const auto &display:present) {
        if (display.portal && !DesktopAsks::remembers(cfg.control)) why=tr("The desktop there asks someone to pick the screen.");
        else if (supported(display.pixels) && cfg.screens.size()<rules["displays"].toInt()) cfg.screens.append(display);
    }
    // Chat and the board let someone who is there talk to the visitor. The rest is what was agreed to here.
    cfg.options=Managed::shareDefaults();
    cfg.options.tools=Team::tools(allowed)&(Chat|Board|(consent->recording?Recording:0)|(cfg.control && consent->clipboard?Clipboard:0)|(cfg.control && consent->files?Files:0));
    Managed::enforce(cfg.options);
    cfg.options.invitationSeconds=120;
    // A workspace from before takes only the address of one adapter as local.
    const bool local=rules["lan"].toBool();
    const bool one=local && !team->computer() && team->features()["unattended"].toObject()["version"].toInt()<2;
    QHostAddress ip;
    if (one) for (const auto &a:Places::adapters())
        if (ip.isNull() && a.ip.protocol()==QAbstractSocket::IPv4Protocol && Places::direct(a.ip)) ip=a.ip;
    cfg.automaticNetwork=!one;cfg.relays=local?RelayAccess::Disabled:relayAccess();
    cfg.resumable=!one;
    if (why.isEmpty() && (cfg.screens.isEmpty() || !cfg.supportedDisplays())) why=tr("No display can be shared.");
    if (why.isEmpty() && one && ip.isNull()) why=tr("The team requires a local network.");
    if (why.isEmpty()) why=team->apply(cfg,request.viewer,!local,consent->own && request.viewer==consent->owner);
    if (why.isEmpty() && !requestPermissions(cfg.control,why) && why.isEmpty()) why=tr("Permission missing.");
    if (!why.isEmpty()) {
        qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2").arg(QString::number(request.viewer),why);
        by->refuse(request.id);
        showNotice(tr("Unattended support for %1 was refused. %2").arg(request.name,why));
        return false;
    }
    qCInfo(lcTeam).noquote()<<QString("Hosting unattended support for member #%1 of group \"%2\" on %3 display(s), %4, %5.")
        .arg(QString::number(request.viewer),request.group,QString::number(cfg.screens.size()),cfg.control?"with control":"view only",
             local?"on the local network":"over the internet");
    online=!one;
    setup(Role::Host);
    shareRequest=cfg;
    teamShare=new TeamShare(team,link,request.viewer,cfg,this);
    by->attach(teamShare,link,request);
    connect(teamShare,&TeamShare::published,this,[this,title=team->title(),name=request.name]{
        status(tr("Unattended support"),tr("Waiting for %1 to connect through %2.").arg(name,title));
    });
    status(tr("Unattended support"),tr("%1 asked to connect through %2. This computer checks who claims the visit before sharing.").arg(request.name,team->title()));
    access->setText(QString(cfg.control?tr("Keyboard and mouse"):tr("View only"))+"   ·   "+tr("Unattended support"));
    cancel->setText(tr("End"));
    QMetaObject::invokeMethod(link,[l=link,cfg,ip,one]{if (one) l->host(cfg,ip);else l->hostInternet(cfg);});
    return true;
}

void Workspace::unattended() {
    const auto info=features("unattended");
    const bool workspaceAdmin=admin && data["department"].toString().isEmpty();
    if (info.isEmpty() || (!info["enabled"].toBool() && !workspaceAdmin && team->role()!="member")) return;
    auto *v=page(tr("Unattended"));
    if (!info["enabled"].toBool() && !workspaceAdmin) {
        v->addWidget(note(tr("Reach your own computers, and those of others who agree, when nobody is there. "
                             "It is off for this workspace. An administrator or the owner can turn it on here.")));
        return v->addStretch();
    }
    if (workspaceAdmin) {
        v->addWidget(note(tr("Workspace policy"),"field"));
        auto *row=new QHBoxLayout;v->addLayout(row);
        auto *on=new QCheckBox(tr("Allow unattended support on computers whose people turn it on"));
        auto *code=new QCheckBox(tr("Require an authenticator code"));
        code->setToolTip(tr("Someone types it for each visit, so a visit does not come back by itself after a restart."));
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
        // A workspace from before knows neither these nor computers with their own key.
        const int version=info["version"].toInt();
        const bool newer=version>=2;
        const auto extra=[&](const QString &text,const char *id,int flag,bool on,int since=2) {
            auto *box=new QCheckBox(text);box->setObjectName(id);
            const bool offered=version>=since && (!flag || (team->rules()["allow"].toInt()&flag));
            box->setEnabled(offered);box->setChecked(offered && on);
            if (!offered) box->setToolTip(version>=since?tr("The team policy does not allow this."):tr("Update the Teams server to use this."));
            fieldsLayout->addRow(QString(),box);
            return box;
        };
        auto *clipboard=extra(tr("Share the clipboard with them"),"unattendedClipboard",2,consent && consent->clipboard);
        auto *files=extra(tr("Copy files both ways"),"unattendedFiles",4,consent && consent->files);
        auto *recording=extra(tr("Let them record what they see"),"unattendedRecording",16,consent && consent->recording,3);
        auto *own=extra(tr("Let me connect from my other computers with this account"),"unattendedOwn",0,!consent || consent->own);
        const auto follow=[clipboard,files](bool on){
            for (auto *box:{clipboard,files}) {
                if (!box->property("offered").isValid()) box->setProperty("offered",box->isEnabled());
                box->setEnabled(on && box->property("offered").toBool());
                if (!on) box->setChecked(false);
            }
        };
        follow(control->isChecked());
        connect(control,&QCheckBox::toggled,clipboard,follow);
#if defined(Q_OS_LINUX) && defined(FLUX_LOGIN_AGENT)
        if (LoginWindow::status().serving() && Unattended::status().answersTeam())
            v->addWidget(note(tr("On this Wayland desktop access before sign-in answers, which shows the screens and takes the mouse and keyboard, but has no clipboard and no files.")));
#endif
        v->addWidget(note(tr("While FluxDesk is open here, the people you choose can connect without asking, also when nobody is signed in to the workspace. "
                          "Named people must also be in a chosen group. A notice names whoever is connected and can end the visit. "
                          "Turning this off ends a visit in progress at once.")));
        auto *row=new QHBoxLayout;v->addLayout(row);
        auto *state=note(client->state(),"warning");row->addWidget(state,1);
        auto *save=push(row,tr("Save"),[this,client,alias,groups,other,people,control,clipboard,files,recording,own,state]{
            UnattendedConsent next;next.name=alias->text().trimmed();next.control=control->isEnabled() && control->isChecked();
            next.clipboard=next.control && clipboard->isChecked();next.files=next.control && files->isChecked();
            next.recording=recording->isChecked();
            next.own=own->isChecked();next.owner=next.own?data["me"].toInt():0;
            for (int i=0;i<groups->count();++i) if (groups->item(i)->checkState()==Qt::Checked) next.groups.append(groups->item(i)->text());
            if (!other->text().trimmed().isEmpty()) next.groups.append(other->text().trimmed());
            next.groups.removeDuplicates();
            for (int i=0;i<people->count();++i) if (people->item(i)->checkState()==Qt::Checked) next.members.append(people->item(i)->data(Qt::UserRole).toInt());
            if (!next.valid()) return state->setText(tr("Name this computer, and choose groups or your own computers."));
            // Ask for screen and input access now, while someone is here to answer.
            QString why;
            bool picker=false;
            for (const auto &display:displays()) picker|=display.portal && !DesktopAsks::remembers(next.control);
#ifndef FLUX_LOGIN_AGENT
            if (picker) why=tr("This desktop asks someone each time which screen to share. Share this computer once and let the desktop remember your choice.");
#endif
            if (why.isEmpty() && !requestPermissions(next.control,why) && why.isEmpty()) why=tr("Permission missing.");
            if (!why.isEmpty()) return state->setText(why);
            state->setText(tr("Saving…"));
            client->allow(next,[w=QPointer<Workspace>(this),state,picker](QString error){
                if (!w) return;
                state->setText(!error.isEmpty()?error:
                    Startup::accessDiffers()?tr("Saved. Access before sign-in still goes by the earlier list. Update it under Startup and sign-in."):
                    picker?tr("Saved. This desktop still asks someone which screen to share. Set up access before sign-in, or share this computer once and let the desktop remember your choice."):
                           tr("On. The workspace lists this computer while FluxDesk is open."));
            });
        },"primary");
#if defined(Q_OS_WIN) || defined(FLUX_LOGIN_AGENT)
        // With its own key it can also answer while nobody is signed in to it.
        if (newer) {
            auto *before=new QHBoxLayout;v->addLayout(before);
            before->addWidget(note(Startup::accessDiffers()?
                tr("Who may connect here changed since access before sign-in was set up. Update it, or this computer can't be reached after a restart until someone signs in."):
                tr("To reach this computer after a restart, before anyone signs in to it, save this first and then set up access before sign-in.")),1);
            push(before,tr("Startup and sign-in…"),[this]{accept();emit beforeSignIn();})->setObjectName("unattendedBeforeSignIn");
        }
#endif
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
    const auto *here=TeamUnattended::of(team);
    for (const auto &entry:info["computers"].toArray()) {
        const auto c=entry.toObject();
        if (here && here->consent() && here->self()==c["id"].toInt()) continue; // This very computer.
        const int r=list->rowCount();list->insertRow(r);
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
    control->setObjectName("askControl");
    // Someone who goes to a computer of their own wants to use it.
    connect(list,&QTableWidget::currentItemChanged,control,[this,list,control,info](QTableWidgetItem *item){
        if (!item) return;
        const int id=item->data(Qt::UserRole).toInt();
        control->setEnabled(item->data(Qt::UserRole+1).toBool());
        for (const auto &entry:info["computers"].toArray()) if (const auto c=entry.toObject();c["id"].toInt()==id)
            control->setChecked(control->isEnabled() && c["owner"].toInt()==data["me"].toInt());
    });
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
            [w=QPointer<Workspace>(this),id=item->data(Qt::UserRole).toInt(),asks=control->isChecked() && item->data(Qt::UserRole+1).toBool(),
             again=!info["mfa"].toBool() && !data["stepUp"].toBool(),title=list->item(item->row(),0)->text()](QString link,QString error){
                if (!w) return;
                w->tabs->setEnabled(true);w->status->setText(error);
                if (link.isEmpty()) return;
                w->accept();
                // With an authenticator, someone has to be here each time.
                if (again) emit w->connectToComputer(link,id,asks,title);
                else emit w->connectTo(link);
            });
    },"primary");
    go->setEnabled(list->rowCount()>0);
}
}
