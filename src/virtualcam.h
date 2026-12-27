#pragma once
// A camera of this computer that shows what another computer's camera sees, so
// that any program here can choose it. Made only while a viewer shares a
// camera, except where the system lists it all the time.
//
// Windows 11: a Media Foundation virtual camera. Windows 10: a DirectShow
// filter. Both are in FluxCamera.dll (packaging/camera), which FluxScreen.exe
// registers once with an administrator's approval.
// macOS: a camera extension inside the app (packaging/camera), which macOS asks
// about once. Linux: the v4l2loopback module, or else a PipeWire camera, which
// only programs that ask PipeWire for cameras can see.
#include <QImage>
#include <QString>
#include <functional>
#include <memory>

namespace flux {
class VirtualCamera {
public:
    // Programs expect a camera to keep its size, so everything is fitted into this one.
    static constexpr int width=1280,height=720,rate=30;
    enum class Setup { Done, Needed, Impossible };
    virtual ~VirtualCamera()=default;
    // Whether a program takes pictures from it now. Asked a few times a second.
    virtual bool inUse()=0;
    // One picture of width x height in Format_RGB32.
    virtual void show(const QImage &picture)=0;
    // It can no longer show anything, such as after its device went away.
    virtual bool broken() const {return false;}

    // Whether this build and this system can have one at all.
    static bool possible();
    static Setup setup(QString *why=nullptr);
    // Whether every program here finds it. On Linux it can work for some without any setup.
    static bool complete();
    // Both may ask for an administrator and take minutes. Never on the GUI thread.
    static bool setUp(QString *why);
    static bool tearDown(QString *why);
    // Null, with the reason, when it cannot be made.
    static std::unique_ptr<VirtualCamera> open(QString *why);
    // What other programs show.
    static QString label();
    // For tests: stands in for the system's cameras. An empty one ends that.
    struct Stand {
        std::function<Setup()> setup;
        std::function<bool()> setUp;
        std::function<std::unique_ptr<VirtualCamera>()> open;
    };
    static void setStand(Stand stand);
};
namespace camerapixels {
// Studio range BT.601, as webcams send. The target holds width*height*3/2 bytes
// for NV12 and width*height*2 for YUYV. Sides are even.
void nv12(const QImage &from,uchar *to);
void yuyv(const QImage &from,uchar *to);
}
}
