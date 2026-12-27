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
    bool own=false;      // Whoever opted in may come from their other computers.
    bool clipboard=false,files=false; // Only together with control.
    bool recording=false; // The visitor may record what it sees. The workspace cannot turn this on.
    int owner=0;         // Their number in the workspace, for `own`.
    bool valid() const;
    bool admits(int member,const QString &group) const;
    QByteArray pack() const;           // For the process at the sign-in screen.
    static std::optional<UnattendedConsent> unpack(const QByteArray &data);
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
    int flags=-1;        // What the workspace allows, for an enrolled computer.
    static std::optional<UnattendedRequest> parse(const QJsonObject &entry);
};

// Unattended support for this computer, and asking another computer for it.
class TeamUnattended final : public QObject {
    Q_OBJECT
public:
    using Done=std::function<void(QString error)>;
    explicit TeamUnattended(Team *team);
    Team *client() const {return team;}
    // An enrolled computer answers with its own key, also when nobody signed in.
    struct Enrolled {
        QUrl origin;QByteArray key;QString title,place;UnattendedConsent consent;
        QByteArray pack() const; // Everything but the key.
        // Tells whether another process answers with this very key and list, without telling the key.
        QByteArray mark() const;
        static std::optional<Enrolled> unpack(const QByteArray &info,const QByteArray &key);
    };
    static std::optional<Enrolled> enrollment(); // Of this person.
    static QByteArray mark();                    // Of that, or empty.
    static void forget();
    void answerAs(const Enrolled &computer);
    // The process at the sign-in screen answers for this computer, so this one only keeps the list up to date.
    void leaveTo(bool other) {elsewhere=other;}
    bool answers() const {return automatic && current && !elsewhere;}
    int self() const {return number;} // This computer in the workspace, if it told.
    static TeamUnattended *of(Team *team);
    // Checks for requests every five seconds while this computer is opted in and signed in.
    void start();
    void poll();
    bool polling() const {return busy;} // An answer is still on its way.
    std::optional<UnattendedConsent> consent() const;
    void allow(const UnattendedConsent &consent,Done done);
    // Local revocation: a visit in progress ends at once, then the workspace hears of it.
    void turnOff(Done done={});
    // Someone here ended the recording of a visit, which counts for later ones as well.
    void endRecording();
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
    void enrolled(bool on);
    void requested(flux::UnattendedRequest request);
    void changed();
private:
    void sync();
    void pause(const QString &why,int status=0);
    void enroll();
    void settled(const QJsonObject &reply,bool chosen);
    QJsonObject report(const UnattendedConsent &consent) const;
    QPointer<Team> team;
    QTimer timer;
    QDeadlineTimer resume;
    QUrl loaded;
    std::optional<UnattendedConsent> current,given;
    QString status,place;
    QStringList handled;
    int number=0;
    bool automatic=false,busy=false,reported=false,elsewhere=false;
};
}
