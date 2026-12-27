#pragma once
#include "link.h"
#include "saveddevices.h"
#include "teamunattended.h"
#include "unattended.h"
#include <functional>

namespace flux {
// Answers unattended requests from a workspace in a process without a window:
// at the Windows sign-in screen, at the Mac login window and in the Linux
// service. The process keeps its own rules about who is connected at a time.
class TeamHost final : public QObject {
    Q_OBJECT
public:
    TeamHost(const TeamUnattended::Enrolled &computer,const Unattended::Settings &settings,QObject *parent);
    ~TeamHost() override;
    // The same computer goes on, so that nothing it is still telling the workspace is lost.
    bool same(const TeamUnattended::Enrolled &computer) const {return mark==computer.mark();}
    void use(const Unattended::Settings &stream) {settings=stream;}
    // Whoever has no key of their own here: the workspace vouches for them.
    static const QByteArray &visitorKey();
    static bool visits(const Saved::Device &device) {return device.key==visitorKey();}
    // Someone here ended recording. Tells what this computer's list is from now on, or nothing if it said so already.
    std::optional<TeamUnattended::Enrolled> endRecording();
    // A session for this visitor on its own thread, or nothing if someone is connected already.
    std::function<Link *(const Saved::Device &visitor)> take;
    // The displays to show, perhaps after making one for a computer without a monitor.
    std::function<void(Link *link,std::function<void(QVector<Display>)> ready)> screens;
    int tools=Chat|Board|Clipboard|Files|Recording; // What this process can deal with.
signals:
    void gone(); // The workspace no longer knows this computer's key.
private:
    void answer(const UnattendedRequest &request);
    void host(Link *link,const UnattendedRequest &request,const QVector<Display> &displays);
    Team *station;
    TeamUnattended *answers;
    Unattended::Settings settings;
    TeamUnattended::Enrolled mine;
    QByteArray mark;
};
}
