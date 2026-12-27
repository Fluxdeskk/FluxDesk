#pragma once
#include "unattended.h"
#include "sharedinput.h"
#include "courier.h"
#include <array>
#include <memory>
class QLocalServer;
class QTimer;

namespace flux {
class Reception;
class TeamHost;
// The process that the Windows service keeps on this computer's screen. It has
// no window. It answers allowed devices, also at the sign-in screen, and
// follows Windows to whichever desktop people would see here.
class Agent final : public QObject {
    Q_OBJECT
public:
    // The service sets this event when the computer shuts down or someone else
    // signs in. Viewers are told to expect this computer back.
    explicit Agent(void *leaveEvent);
    ~Agent() override;
    void listen();
    bool onlyWorkspace=false;
private:
    std::optional<Unattended::Store> read() const;
    void closeListeners();
    void startTransport(Link *l);
    void begin(Link *l,std::shared_ptr<SharedInput> participant,const Saved::Device &device,bool invited=false);
    // Every display, or a virtual one for a computer without a monitor.
    void findScreens(Link *l,std::function<void(QVector<Display>)> ready);
    void accept(QVector<Display> screens);
    void live(const Config &cfg);
    void finished(const QString &error);
    void leave();
    void storeChanged();
    void offerGamepads();
    void callCompanion();
    void greet();
    void fromCompanion(int kind,const QByteArray &body);
    // People who come with this computer's address, see reception.h.
    void receive();
    bool admit(const Saved::Device &device);
    Reception *reception;
    TeamHost *workspace=nullptr; // Answers for this computer in its workspace.
    void answerWorkspace(const Unattended::Store &store);
    QByteArray known;              // The store as this process last read or wrote it.
    std::array<Link *,2> listeners{};
    Link *link=nullptr;
    std::shared_ptr<SharedInput> input;
    Saved::Device visitor;
    Config visit;                  // While someone is connected.
    bool connected=false,leaving=false,signingOut=false;
    bool settled=false;            // Visits of the process before this one are over.
    bool deskOpen=false;           // Someone is signed in at the screen.
    QString route;
    Unattended::Settings settings;
    std::shared_ptr<void> onlyScreen; // For a computer without a monitor.
    CancelScreen cancelled;
    QLocalServer *door=nullptr;
    QTimer *calling;
    qint64 companionId=0;
    bool asking=false;
    Courier *companion=nullptr;
    int tools=-1;                  // What the viewer may use, once it asked.
    bool extended=false;
    int pads=0;
    void *watched=nullptr,*changed=nullptr;
    QTimer *reload;
};
int runAgent(int argc,char **argv);
}
