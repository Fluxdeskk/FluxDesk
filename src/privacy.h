#pragma once
#include <QString>
#include <functional>
#include <memory>
class QObject;

namespace flux {
// Darkens the displays of this computer and ignores its own keyboard, mouse,
// touch screen and pen while someone works on it from afar. The viewer's
// picture and input are not affected.
class Cover {
public:
    enum Event { Up, Failed, EndedHere, Lost };
    // Dark: nobody here sees what is on the displays. Clear: everybody does,
    // with a small notice in front, and only the input here is ignored.
    enum Style { Dark, Clear };
    // Lifts it, so people here see what the viewer left open.
    virtual ~Cover()=default;
    // Locks the computer before lifting it.
    virtual void lock()=0;
    // While the viewer has a pen near, pens here are not held back.
    virtual void pen(bool used)=0;
};
// `tell` is called from another thread, until the object is gone.
using CoverFactory=std::function<std::unique_ptr<Cover>(Cover::Style style,std::function<void(Cover::Event)> tell)>;
// `who` is shown to people here.
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
std::unique_ptr<Cover> coverDisplays(const QString &who,Cover::Style style,std::function<void(Cover::Event)> tell);
// This system can do it, at least once it is set up.
bool coverSupported();
inline bool coverSupported(Cover::Style,QString * =nullptr) {return coverSupported();}
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
std::unique_ptr<Cover> coverDisplays(const QString &who,Cover::Style style,std::function<void(Cover::Event)> tell);
// What works depends on the desktop, see linuxcover.h. `why` says what is missing, for the log.
bool coverSupported(Cover::Style style,QString *why=nullptr);
bool coverNeedsSetup(Cover::Style style); // It would work with the service from before sign-in.
// The same for windows, which cannot wait for an answer of the desktop: what was
// found last. `changed` follows on the thread of the window when that is no longer right.
void watchCover(QObject *window,std::function<void()> changed);
bool coverSupported();   // The keyboard and mouse can be blocked, now or once that service is set up.
bool coverDarkens();     // The displays can go dark, too.
bool coverAwaitsSetup(); // Only that service is missing.
#else
inline std::unique_ptr<Cover> coverDisplays(const QString &,Cover::Style,std::function<void(Cover::Event)>) {return {};}
inline bool coverSupported() {return false;}
inline bool coverSupported(Cover::Style,QString * =nullptr) {return false;}
#endif
}
