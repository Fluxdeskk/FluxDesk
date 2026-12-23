#include "hostcontrol.h"
#include "x11.h"
#include "log.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QRect>
#ifndef FLUX_X11_ONLY
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#endif
#include <cmath>
// Last, because Xlib defines common words as macros.
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

// Display modes through RandR on X11. Wayland, the screen picker and the
// monitors FluxDesk adds have none to offer. Restart and shutdown through
// systemd-logind, which may ask the person here to confirm.
namespace flux {
namespace {
bool x11() {
    return QGuiApplication::platformName()=="xcb" && qgetenv("XDG_SESSION_TYPE")!="wayland" &&
           qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}
struct Server {
    ::Display *x=openX11();
    Window root=x?DefaultRootWindow(x):0;
    XRRScreenResources *res=x?XRRGetScreenResourcesCurrent(x,root):nullptr;
    RROutput output=0;
    XRRCrtcInfo *crtc=nullptr;
    XRROutputInfo *info=nullptr;
    ~Server() {
        if (crtc) XRRFreeCrtcInfo(crtc);
        if (info) XRRFreeOutputInfo(info);
        if (res) XRRFreeScreenResources(res);
        if (x) XCloseDisplay(x);
    }
    // The one physical output behind this RandR monitor.
    bool find(const flux::Display &d) {
        if (!res || d.virtualScreen || d.portal) return false;
        int count=0;
        auto *monitors=XRRGetMonitors(x,root,True,&count);
        for (int i=0;monitors && i<count;++i) {
            char *name=XGetAtomName(x,monitors[i].name);
            if (name && QString::fromLocal8Bit(name)==d.id && monitors[i].noutput==1) output=monitors[i].outputs[0];
            if (name) XFree(name);
        }
        if (monitors) XRRFreeMonitors(monitors);
        info=output?XRRGetOutputInfo(x,res,output):nullptr;
        crtc=info && info->crtc?XRRGetCrtcInfo(x,res,info->crtc):nullptr;
        return crtc && crtc->mode;
    }
    bool turned() const {return crtc->rotation&(RR_Rotate_90|RR_Rotate_270);}
    DisplayMode modeOf(const XRRModeInfo &m) const {
        double lines=m.vTotal;
        if (m.modeFlags&RR_DoubleScan) lines*=2;
        const int refresh=m.hTotal && lines?int(std::lround(double(m.dotClock)*100/(double(m.hTotal)*lines))):0;
        const QSize size(int(m.width),int(m.height));
        return {turned()?size.transposed():size,refresh,false};
    }
    template<class F> void eachMode(F f) const {
        for (int i=0;i<info->nmode;++i) for (int j=0;j<res->nmode;++j)
            if (res->modes[j].id==info->modes[i] && !(res->modes[j].modeFlags&RR_Interlace)) f(res->modes[j]);
    }
};
class X11Modes final : public Resolutions {
public:
    QVector<DisplayMode> modes(const flux::Display &d,int &current) override {
        current=-1;
        Server s;
        if (!s.find(d)) return {};
        QVector<DisplayMode> result;
        s.eachMode([&](const XRRModeInfo &m){
            const auto mode=s.modeOf(m);
            if (!result.contains(mode)) result.append(mode);
            if (m.id==s.crtc->mode) current=int(result.indexOf(mode));
        });
        return result;
    }
    bool set(const flux::Display &d,const DisplayMode &mode) override {
        Server s;
        const auto wanted=QString("%1 to %2").arg(d.id,describe(mode));
        if (!s.find(d)) {qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": RandR has no single active output for it.";return false;}
        RRMode chosen=0;
        s.eachMode([&](const XRRModeInfo &m){if (!chosen && s.modeOf(m)==mode) chosen=m.id;});
        if (!chosen) {qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": RandR no longer offers that mode.";return false;}
        // The screen has to hold every display. It only grows, because the
        // virtual screens of a session live beyond the physical ones.
        QRect all(s.crtc->x,s.crtc->y,mode.pixels.width(),mode.pixels.height());
        for (int i=0;i<s.res->ncrtc;++i) if (s.res->crtcs[i]!=s.info->crtc) {
            if (auto *other=XRRGetCrtcInfo(s.x,s.res,s.res->crtcs[i])) {
                if (other->mode) all|=QRect(other->x,other->y,int(other->width),int(other->height));
                XRRFreeCrtcInfo(other);
            }
        }
        int minW=0,minH=0,maxW=0,maxH=0;
        XRRGetScreenSizeRange(s.x,s.root,&minW,&minH,&maxW,&maxH);
        const int screen=DefaultScreen(s.x);
        const QSize now(DisplayWidth(s.x,screen),DisplayHeight(s.x,screen));
        const QSize grown=now.expandedTo({all.right()+1,all.bottom()+1});
        if (grown.width()>maxW || grown.height()>maxH) {
            qCWarning(lcCapture).noquote()<<QString("Could not change %1: the X screen would be %2x%3, more than its %4x%5.").arg(wanted)
                .arg(grown.width()).arg(grown.height()).arg(maxW).arg(maxH);
            return false;
        }
        XGrabServer(s.x);
        if (grown!=now) XRRSetScreenSize(s.x,s.root,grown.width(),grown.height(),
            qMax(1,DisplayWidthMM(s.x,screen)*grown.width()/qMax(1,now.width())),
            qMax(1,DisplayHeightMM(s.x,screen)*grown.height()/qMax(1,now.height())));
        const Status result=XRRSetCrtcConfig(s.x,s.res,s.info->crtc,CurrentTime,s.crtc->x,s.crtc->y,chosen,s.crtc->rotation,
                                             s.crtc->outputs,s.crtc->noutput);
        const bool ok=result==RRSetConfigSuccess;
        XUngrabServer(s.x);
        XSync(s.x,False);
        if (ok) qCInfo(lcCapture).noquote()<<"Changed"<<wanted+".";
        else qCWarning(lcCapture).noquote()<<"The X server did not change"<<wanted+": XRRSetCrtcConfig gave status"<<int(result);
        return ok;
    }
    QVector<flux::Display> displays() override {return flux::displays();}
};
class LinuxPower final : public Power {
public:
    int actions() override {
#ifdef FLUX_X11_ONLY
        return 0;
#else
        auto bus=QDBusConnection::systemBus();
        if (!bus.isConnected()) return 0;
        auto can=[&](const char *method){
            const auto question=QDBusMessage::createMethodCall("org.freedesktop.login1","/org/freedesktop/login1",
                                                               "org.freedesktop.login1.Manager",method);
            const auto reply=bus.call(question,QDBus::Block,2000);
            const auto answer=reply.arguments().value(0).toString();
            return reply.type()==QDBusMessage::ReplyMessage && (answer=="yes" || answer=="challenge");
        };
        return (can("CanReboot")?Restart:0)|(can("CanPowerOff")?ShutDown:0);
#endif
    }
    void act(PowerAction action,std::function<void(QString)> done) override {
#ifdef FLUX_X11_ONLY
        (void)action;
        done("This build cannot restart or shut down the computer. Use the system menu there.");
#else
        if (action==SafeMode) return done("Safe mode is only available on Windows.");
        if (!qApp) return done("FluxDesk is not ready.");
        QMetaObject::invokeMethod(qApp,[action,done]{
            auto request=QDBusMessage::createMethodCall("org.freedesktop.login1","/org/freedesktop/login1",
                                                        "org.freedesktop.login1.Manager",action==Restart?"Reboot":"PowerOff");
            request<<true; // The system may ask the person here to confirm.
            auto *call=new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(request,60000),qApp);
            QObject::connect(call,&QDBusPendingCallWatcher::finished,qApp,[call,action,done]{
                call->deleteLater();
                if (call->isError()) {
                    qCWarning(lcAccess).noquote()<<QString("systemd-logind did not %1 this computer: %2 (%3).")
                        .arg(powerName(action),call->error().message(),call->error().name());
                    return done("The system did not "+powerName(action)+": "+call->error().message());
                }
                qCInfo(lcAccess).noquote()<<QString("systemd-logind accepted the request to %1 this computer.").arg(powerName(action));
                setPowerStarting();
                done({});
            });
        },Qt::QueuedConnection);
#endif
    }
};
}
std::shared_ptr<Resolutions> resolutions() {return x11()?std::make_shared<X11Modes>():nullptr;}
std::shared_ptr<Power> powerControl() {return std::make_shared<LinuxPower>();}
}
