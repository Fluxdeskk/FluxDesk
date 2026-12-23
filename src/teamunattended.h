#pragma once
#include "team.h"
#include <QDeadlineTimer>
#include <QPointer>
#include <QTimer>
#include <optional>

namespace flux {
// The consent of the person signed in on this computer to unattended support from one
// workspace. It is stored here and decides here: the workspace keeps a copy so that
// members can find the computer, but a copy that allows more changes nothing.
struct UnattendedConsent {
    QStringList groups;  // Exact group names. A parent group does not cover the groups below it.
    QList<int> members;  // Optional. When set, only these people from those groups.
    QString name;        // How the computer appears in the workspace.
    bool control=false;
    bool valid() const;
    bool admits(int member,const QString &group) const;
    // Signed with this account's saved-access key, so a list changed elsewhere counts as off.
    static std::optional<UnattendedConsent> load(const QUrl &origin);
    bool save(const QUrl &origin) const;
    static void clear(const QUrl &origin);
};
// One request from unattended-poll, or nothing if a field is missing or malformed.
struct UnattendedRequest {
    QString id,name,group;
    int viewer=0;
    bool control=false;
    static std::optional<UnattendedRequest> parse(const QJsonObject &entry);
};

// Unattended support for this computer, and asking another computer for it.
class TeamUnattended final : public QObject {
    Q_OBJECT
public:
    using Done=std::function<void(QString error)>;
    explicit TeamUnattended(Team *team);
    static TeamUnattended *of(Team *team);
    // Checks for requests every five seconds while this computer is opted in and signed in.
    void start();
    void poll();
    bool polling() const {return busy;} // An answer is still on its way.
    std::optional<UnattendedConsent> consent() const;
    void allow(const UnattendedConsent &consent,Done done);
    // Local revocation: a visit in progress ends at once, then the workspace hears of it.
    void turnOff(Done done={});
    // Whether the person a lease names is the one who asked and is on this computer's list.
    bool admits(const QJsonObject &claimer,int expected) const;
    void refuse(const QString &id);
    // Prepares a share that answers a request. It starts without a prompt once the lease
    // names an allowed person, shows a notice with an End button while it runs, and
    // ends at once when the list no longer allows it.
    void attach(TeamShare *share,Link *link,const UnattendedRequest &request);
    QString state() const {return status;}
    // As a member: asks for a computer from the directory, waits for it and claims.
    static void visit(Team *team,int computer,bool control,const QString &code,QObject *context,
                      std::function<void(QString invitation,QString error)> done);
signals:
    void requested(flux::UnattendedRequest request);
    void changed();
private:
    void sync();
    void pause(const QString &why);
    QJsonObject report(const UnattendedConsent &consent) const;
    QPointer<Team> team;
    QTimer timer;
    QDeadlineTimer resume;
    QUrl loaded;
    std::optional<UnattendedConsent> current;
    QString status,place;
    QStringList handled;
    bool automatic=false,busy=false,reported=false;
};
}
