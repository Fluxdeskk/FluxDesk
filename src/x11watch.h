#pragma once
#include "model.h"
#include <memory>
#include <vector>

struct _XDisplay;
namespace flux {
// The pictures of an X server, read only where something changed. Copying a
// whole screen many times each second to find that nothing did is most of the
// work that a slow computer has with sharing.
class X11Screen {
public:
    // `listen` is off in tests of servers that do not say what changes.
    explicit X11Screen(_XDisplay *display,bool listen=true);
    ~X11Screen();
    X11Screen(const X11Screen &)=delete;
    X11Screen &operator=(const X11Screen &)=delete;
    // Waits up to `ms` until something changes in `area` and reads that. False
    // if nothing did. Throws if the server gives no pictures of it.
    bool read(const QRect &area,int ms);
    // All of `area` as it was read last. Valid until the next time.
    QImage picture() const;
    // What changed there, from its upper left corner.
    const std::vector<weave::Box> &changes() const {return changed;}
    // For the log and for tests.
    bool shared() const;    // Through memory that the server writes to.
    bool told() const;      // The server says what changes.
private:
    struct State;
    std::unique_ptr<State> s;
    std::vector<weave::Box> changed;
};
// What the pointer of the server looks like now, or just `known` again.
PointerShape x11Pointer(_XDisplay *display,quint64 known);
}
