#include "teamvisit.h"
#include "language.h"
#include "managed.h"
#include <QDeadlineTimer>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

namespace flux {
namespace {
// A member's request: ask, wait for the computer to answer and claim the share.
class Asking final : public QObject {
public:
    Asking(Team *client,QString authenticator,QObject *context,std::function<void(QString,QString)> callback)
        : QObject(context),team(client),code(std::move(authenticator)),done(std::move(callback)) {
        timer.setSingleShot(true);timer.setInterval(1000);
        connect(&timer,&QTimer::timeout,this,&Asking::check);
        deadline.setRemainingTime(75000);
        // Without a sign-in, answers to what was asked no longer arrive.
        connect(client,&Team::changed,this,[this]{if (team && !team->signedIn()) end({},tr("Sign in to the workspace again."));},Qt::QueuedConnection);
    }
    ~Asking() override {withdraw();}
    void ask(int computer,bool control) {
        team->call("unattended-connect",{{"computer",computer},{"control",control}},this,[this](QJsonObject reply,QString error){
            static const QRegularExpression valid("^[0-9a-f]{16}$");
            if (!error.isEmpty()) return end({},error);
            if (!valid.match(reply["id"].toString()).hasMatch()) return end({},tr("Invalid workspace response."));
            id=reply["id"].toString();timer.start();
        });
    }
private:
    void check() {
        if (!team) return end({},tr("Sign in to the workspace again."));
        team->call("unattended-status",{{"id",id}},this,[this](QJsonObject reply,QString error){
            const auto state=reply["state"].toString();
            if (!error.isEmpty()) return end({},error);
            if (state=="ready") return claim(reply["session"].toString());
            if (state=="refused") return end({},tr("The computer declined. It may be in use, or its person has not allowed you."));
            if (state!="waiting" || deadline.hasExpired()) return end({},tr("The computer did not answer. Try again later."));
            timer.start();
        });
    }
    void claim(const QString &session) {
        QJsonObject body{{"id",session}};
        if (!code.isEmpty()) body["code"]=std::exchange(code,{});
        // Device admission checks on the server need the enrolled installation.
        if (const auto installation=Managed::installation(team->origin());!installation.isEmpty()) body["installation"]=installation;
        team->call("claim",body,this,[this](QJsonObject reply,QString error){
            const auto link=reply["link"].toString();
            if (!error.isEmpty()) return end({},error);
            if (!Invite::parse(link).valid()) return end({},tr("Invalid team invitation."));
            id.clear();end(link,{});
        });
    }
    void withdraw() {
        if (!id.isEmpty() && team) team->call("unattended-cancel",{{"id",std::exchange(id,{})}},team,[](QJsonObject,QString){});
    }
    void end(const QString &link,const QString &error) {
        timer.stop();withdraw();
        if (auto callback=std::exchange(done,{})) callback(link,error);
        deleteLater();
    }
    QPointer<Team> team;
    QString code,id;
    std::function<void(QString,QString)> done;
    QTimer timer;
    QDeadlineTimer deadline;
};
}
void visitTeamComputer(Team *team,int computer,bool control,const QString &code,QObject *context,
                       std::function<void(QString,QString)> done) {
    if (!team || !team->signedIn()) return done({},tr("Sign in to the workspace first."));
    (new Asking(team,code,context,std::move(done)))->ask(computer,control);
}
}
