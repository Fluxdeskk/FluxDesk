#pragma once
#include "awake.h"
#include "recorder.h"
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <map>

namespace flux {
class Link;
// The recordings of one session at the viewer: a video of each display, by
// hand or of every session, a silent clip, and sound alone. The host has to
// allow them, and hears when one starts and ends.
class SessionRecorder final : public QObject {
    Q_OBJECT
public:
    // What a recording is of: a display by its number, or one of these.
    enum : int { Clip=-1, Sound=-2, None=-3 };
    SessionRecorder(Link *link,QObject *parent);
    ~SessionRecorder() override; // Files are still completed, in the background.
    void setComputer(const QString &name) {computer=name;}
    void setSound(bool on) {sounds=on;} // The host plays its sound here.
    bool hasSound() const {return sounds;}
    // The host allows recording, or no longer. What runs is saved then.
    void allow(bool on);
    bool allowed() const {return permitted;}
    void frame(int display,const Picture &picture);
    void removed(int display);
    // Where the host's pointer is in the picture of a display that leaves it out.
    void pointer(int display,const Recorder::Pointer &pointer);
    const Recorder::Pointer &pointerOf(int display) const {return pointers[size_t(display)];}
    // A clip needs the display it is of. False if there is nothing to record yet.
    bool start(int what,int display=0);
    void stop(int what);
    bool active(int what) const {const auto at=takes.find(what);return at!=takes.end() && !at->second.recorder->ending();}
    bool busy(int what) const {return takes.contains(what);} // Also while its file is completed.
    bool any() const {return !takes.empty();}
    // Every display of this session is recorded without being asked.
    bool automatic() const {return byItself;}
    void stopAll();
    QString path(int what) const;
    qint64 seconds(int what) const;
    QString lastFile() const {return latest;}
    // Again, after the host could not hear it.
    void repeatNotice();
    // What someone started by hand and still runs, with the display of each. After
    // a lost connection it goes on in other files, if the host still allows it.
    // None is among it once they ended those that began by themselves.
    QMap<int,int> byHand() const;
    void goOn(const QMap<int,int> &what);
    // The host allows this viewer something, and recording is not among it.
    void refuse();
signals:
    void changed();
    void notice(const QString &message);
    void attend(int display);           // It needs pictures, whether or not someone sees its window.
    void announce(const QByteArray &code); // To the host: R and E for pictures, A and Z for sound alone.
private:
    struct Take {std::unique_ptr<Recorder> recorder;int display=-1;};
    struct Tap;
    void finished(int what,Recorder *recorder);
    void feed();
    void tell();
    void resume(int display);
    void forgo();
    static void keep(const Recorder::Result &result);
    static void release(std::unique_ptr<Recorder> recorder);
    QPointer<Link> link;
    std::map<int,Take> takes;
    std::shared_ptr<Tap> tap;
    std::array<Picture,maxDisplays> pictures;
    std::array<Recorder::Pointer,maxDisplays> pointers;
    std::array<bool,maxDisplays> declined{}; // Not by itself again in this session.
    QMap<int,int> left;  // Of the connection before, and not yet begun again.
    QTimer attending;
    std::unique_ptr<Awake::Vigil> vigil; // While something is recorded.
    QString computer,latest;
    bool permitted=false,refused=false,stopped=false,sounds=false,byItself=false,toldPictures=false,toldSound=false;
};
}
