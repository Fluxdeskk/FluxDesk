#pragma once
#include "unattended.h"
#include "sharedinput.h"
#include "courier.h"
#include "signedin.h"
#include <QThreadPool>
#include <memory>
class QLocalServer;
class QTimer;

namespace flux {
class Halls;
class Reception;
class TeamHost;
// One person at this computer: their session, and the window that shows it to
// whoever is signed in here and lets them end it.
class AgentVisit final : public QObject {
    Q_OBJECT
public:
    AgentVisit(Link *link,const Saved::Device &device,int place,QObject *parent);
    ~AgentVisit() override;
    // Its access was looked at. From here on it counts as a visit.
    void begin(const Saved::Device &device);
    void live(const Config &cfg);
    // What only one visitor at a time can have.
    bool wantsLead() const {return connected && (config.privacy || visitor.displayChanges);}
    void lead();
    void leave();
    void stop();
    Link *const link;
    const int place;               // Of its window, counted from the corner.
    Saved::Device visitor;
    Config config;                 // Once it is live.
    bool begun=false,connected=false,leads=false;
    bool remote=false;             // On the screen of someone over Remote Desktop.
    std::shared_ptr<void> onlyScreen; // For a computer without a monitor. Whoever sees it holds it.
signals:
    void recordingEnded(); // By someone here.
    void unseen();         // It ends, as nothing shows it to whoever is signed in.
private:
    void offerGamepads();
    void noteRecording(const QByteArray &message);
    void callCompanion();
    void greet();
    void fromCompanion(int kind,const QByteArray &body);
    QString route;
    QLocalServer *door=nullptr;
    QTimer *calling;
    qint64 companionId=0,hidden=0; // Since when someone is here and has no window.
    bool asking=false,signingOut=false,extended=false;
    Courier *companion=nullptr;
    int tools=-1;                  // What the viewer may use, once it asked.
    QByteArray recordings;         // What it said of them that still holds, for a companion that comes later.
    int pads=0;
};
// The process that the Windows service keeps on this computer's screen. It has
// no window. It answers allowed devices, also at the sign-in screen, and
// follows Windows to whichever desktop people would see here.
class Agent final : public QObject {
    Q_OBJECT
public:
    // The service sets this event when the computer shuts down or someone else
    // signs in. Viewers are told to expect this computer back. `chosen`: this
    // is the session of someone else than who is at the computer, for a device
    // that may see everyone who is signed in. See packaging/serviceplace.h.
    explicit Agent(void *leaveEvent,bool chosen=false);
    ~Agent() override;
    void listen();
    bool onlyWorkspace=false;
private:
    std::optional<Unattended::Store> read() const;
    void keep(const Saved::Device &device);
    AgentVisit *visitOf(const Link *l) const;
    bool full() const;
    void shareOut();
    AgentVisit *enter(const Saved::Device &device);
    void arrived(int way,quint64 visitor,const QByteArray &peer);
    void begin(AgentVisit *visit,const Saved::Device &device);
    // Every display, or a virtual one for a computer without a monitor.
    using Ready=std::function<void(QVector<Display>)>;
    void findScreens(Link *l,Ready ready);
    void makeScreen();
    void accept(AgentVisit *visit,QVector<Display> screens);
    void lead();
    void offerShells();
    void finished(Link *l,const QString &error);
    void leave();
    void storeChanged();
    // Whose screen this shows, for those who may choose. While it is not that of
    // the computer itself, only they come in.
    bool elsewhere() const;
    static bool mayChoose(const Unattended::Store &store,const QByteArray &key);
    void offerPeople();
    void choose(Link *l,quint32 id);
    void turnBack();               // To the computer's own screen, if nobody is here.
    void tellVisits();             // To the service, how many there are.
    void tellService(const QString &word,std::function<void(QByteArray)> then={});
    const bool chosen;
    bool choosing=false,away=false;
    QThreadPool errands;           // Requests to the service, one after the other.
    // People who come with this computer's address, see reception.h.
    void receive();
    bool admit(const Saved::Device &device);
    Reception *reception;
    TeamHost *workspace=nullptr; // Answers for this computer in its workspace.
    void answerWorkspace(const Unattended::Store &store);
    void endTeamRecording();
    QByteArray known;              // The store as this process last read or wrote it.
    Halls *halls;
    QList<AgentVisit *> visits;
    std::shared_ptr<SharedInput> input; // One pointer and one keyboard for all of them.
    bool leaving=false;
    bool settled=false;            // Visits of the process before this one are over.
    bool deskOpen=false;           // Someone is signed in at the screen.
    bool blind=false;              // The last visit had no window for that person, so no other one begins for now.
    Unattended::Settings settings;
    QList<std::pair<Link *,Ready>> waiting; // For the virtual screen that is being made.
    CancelScreen making;
    void *watched=nullptr,*changed=nullptr;
    QTimer *reload;
};
int runAgent(int argc,char **argv);
}
