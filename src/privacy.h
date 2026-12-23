#pragma once
#include <QString>
#include <functional>
#include <memory>

namespace flux {
// Darkens the displays of this computer and ignores its own keyboard, mouse,
// touch screen and pen while someone works on it from afar. The viewer's
// picture and input are not affected.
class Cover {
public:
    enum Event { Up, Failed, EndedHere, Lost };
    // Lifts it, so people here see what the viewer left open.
    virtual ~Cover()=default;
    // Locks the computer before lifting it.
    virtual void lock()=0;
    // While the viewer has a pen near, pens here are not held back.
    virtual void pen(bool used)=0;
};
// `tell` is called from another thread, until the object is gone.
using CoverFactory=std::function<std::unique_ptr<Cover>(std::function<void(Cover::Event)> tell)>;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
// `who` is shown to people here.
std::unique_ptr<Cover> coverDisplays(const QString &who,std::function<void(Cover::Event)> tell);
// This system can do it, at least once it is set up.
bool coverSupported();
#else
// X11 capture reads the screen itself, so the viewer would see the cover too,
// and Wayland sharing is view only.
inline std::unique_ptr<Cover> coverDisplays(const QString &,std::function<void(Cover::Event)>) {return {};}
inline bool coverSupported() {return false;}
#endif
}
