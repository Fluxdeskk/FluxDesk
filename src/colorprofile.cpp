#include "colorprofile.h"
#include "log.h"
#include <QFile>
#include <QGuiApplication>
#include <QScreen>
#include <QWidget>
#include <QtEndian>
#ifdef _WIN32
#include "colorpass.h"
#include <windows.h>
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "x11.h"
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#endif

namespace flux {
namespace {
constexpr int header=int(profileMark.size())+9;
template<class T> T at(const QByteArray &b,qsizetype offset) {return qFromBigEndian<T>(b.constData()+offset);}
#ifndef __APPLE__
// What the system says about this display. Unusable profiles mean no match.
[[maybe_unused]] QColorSpace targetColors(const QByteArray &icc) {
    if (icc.isEmpty()) return QColorSpace::SRgb;
    const auto colors=QColorSpace::fromIccProfile(icc);
    return colors.isValidTarget() && colors.colorModel()==QColorSpace::ColorModel::Rgb ? colors : QColorSpace();
}
#endif
}
QColorSpace profileColors(const QByteArray &icc) {
    // A header, the number of tags and their table come before any data.
    if (icc.size()<132 || icc.size()>maxProfileBytes || at<quint32>(icc,0)!=quint32(icc.size())) return {};
    const auto field=[&](qsizetype offset){return QByteArrayView(icc.constData()+offset,4);};
    if (field(36)!="acsp" || field(16)!="RGB " || (field(20)!="XYZ " && field(20)!="Lab ") ||
        (field(12)!="mntr" && field(12)!="spac") || (icc[8]!=2 && icc[8]!=4)) return {};
    const auto tags=at<quint32>(icc,128);
    if (!tags || tags>100 || 132+12*qint64(tags)>icc.size()) return {};
    for (quint32 i=0;i<tags;++i) {
        const auto offset=at<quint32>(icc,132+12*i+4),size=at<quint32>(icc,132+12*i+8);
        if (offset<132+12*tags || size<8 || qint64(offset)+size>icc.size()) return {};
    }
    auto colors=QColorSpace::fromIccProfile(icc);
    if (!colors.isValid() || colors.colorModel()!=QColorSpace::ColorModel::Rgb) return {};
    return colors;
}

void ProfileSender::add(int display,quint64 serial,QByteArray icc) {
    std::erase_if(jobs,[&](const Job &j){return j.display==display;});
    jobs.push_back({display,serial,std::move(icc)});
    last=-1;
}
QByteArray ProfileSender::next(const std::function<bool(int,quint64)> &current) {
    last=-1;
    while (!jobs.empty() && !current(jobs.front().display,jobs.front().serial)) jobs.pop_front();
    if (jobs.empty()) return {};
    const auto &j=jobs.front();
    const auto part=qMin(piece,j.icc.size()-j.at);
    QByteArray b=profileMark.toByteArray();
    char numbers[9]{char(j.display)};
    qToBigEndian(quint32(j.icc.size()),numbers+1);qToBigEndian(quint32(j.at),numbers+5);
    b.append(numbers,9);
    b.append(j.icc.constData()+j.at,part);
    last=part;
    return b;
}
void ProfileSender::sent() {
    if (last<0 || jobs.empty()) return;
    auto &j=jobs.front();
    j.at+=std::exchange(last,-1);
    if (j.at>=j.icc.size()) jobs.pop_front();
}

ProfileReceiver::Result ProfileReceiver::add(const QByteArray &b,int &display) {
    // Pieces arrive in order on one stream, each as large as any transport carries at most.
    if (b.size()<header || b.size()>header+32768 || !b.startsWith(profileMark)) return Damaged;
    display=quint8(b[4]);
    const auto size=at<quint32>(b,5),offset=at<quint32>(b,9);
    const auto data=QByteArrayView(b).sliced(header);
    if (display>=maxDisplays || size>quint32(maxProfileBytes) || qint64(offset)+data.size()>size) return Damaged;
    auto &part=parts[size_t(display)];
    if (!size) {part={};return Complete;}
    if (data.isEmpty() || (offset && (part.size!=size || part.data.size()!=qsizetype(offset)))) return Damaged;
    if (!offset) part={size,{}};
    part.data.append(data);
    return part.data.size()==qsizetype(size) ? Complete : Partial;
}

bool ColorMatch::set(const QColorSpace &source,const QColorSpace &target) {
    if (source==from && target==to) return false;
    const bool was=on;
    from=source;to=target;
    on=from.isValid() && to.isValidTarget() && from!=to;
    convert=on ? from.transformationToColorSpace(to) : QColorTransform();
    if (convert.isIdentity()) {on=false;convert={};}
    return was || on;
}
void ColorMatch::apply(QImage &image) const {
    if (on && !image.isNull()) image.applyColorTransform(convert);
}
void ColorMatch::apply(QImage &image,QRect area) const {
    area&=image.rect();
    if (!on || area.isEmpty()) return;
    if (area==image.rect() || image.depth()!=32) return apply(image);
    // A view of the area, so that only it changes, in place.
    QImage part(image.bits()+qsizetype(area.y())*image.bytesPerLine()+qsizetype(area.x())*4,area.width(),area.height(),
                image.bytesPerLine(),image.format());
    part.applyColorTransform(convert);
}

#ifdef _WIN32
namespace {
QByteArray icmProfile(const std::wstring &device) {
    // A display in HDR or with automatic color management shows ordinary
    // pictures as sRGB, and capture here turns its desktop into sRGB as well.
    if (hdrWhite(device.c_str())>0) return QColorSpace(QColorSpace::SRgb).iccProfile();
    HDC dc=CreateDCW(device.c_str(),nullptr,nullptr,nullptr);
    if (!dc) return {};
    wchar_t path[MAX_PATH+1]{};
    DWORD size=MAX_PATH;
    const bool found=GetICMProfileW(dc,&size,path);
    DeleteDC(dc);
    QFile file(QString::fromWCharArray(path));
    if (!found) return {};
    if (!file.open(QIODevice::ReadOnly) || file.size()>maxProfileBytes) {
        qCWarning(lcCapture).noquote()<<"Could not read the color profile"<<file.fileName()<<"of"<<QString::fromStdWString(device)+":"
                                      <<(file.isOpen() ? "it is larger than "+Log::size(maxProfileBytes) : file.errorString());
        return {};
    }
    return file.read(maxProfileBytes);
}
}
QByteArray displayProfile(const Display &d) {
    return d.portal ? QByteArray() : icmProfile(d.id.toStdWString());
}
QColorSpace screenColors(const QWidget *widget) {
    if (!widget || QGuiApplication::platformName()!="windows") return QColorSpace::SRgb;
    MONITORINFOEXW info{};
    info.cbSize=sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(HWND(widget->window()->winId()),MONITOR_DEFAULTTONEAREST),&info)) return QColorSpace::SRgb;
    return targetColors(icmProfile(info.szDevice));
}
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
namespace {
// Desktops put the profile of each monitor on the root window, numbered in the
// order of the monitors: _ICC_PROFILE for the first, _ICC_PROFILE_1 next.
QByteArray x11Profile(const QString &monitor) {
    ::Display *x=openX11();
    if (!x) return {};
    int count=0,major=0,minor=0,index=-1;
    XRRMonitorInfo *list=XRRQueryVersion(x,&major,&minor) && (major>1 || (major==1 && minor>=5)) ?
        XRRGetMonitors(x,DefaultRootWindow(x),True,&count) : nullptr;
    for (int i=0;list && i<count && index<0;++i) {
        char *name=XGetAtomName(x,list[i].name);
        if (name && monitor==QString::fromLocal8Bit(name)) index=i;
        if (name) XFree(name);
    }
    if (list) XRRFreeMonitors(list);
    const auto property=index>0 ? "_ICC_PROFILE_"+QByteArray::number(index) : QByteArray("_ICC_PROFILE");
    const Atom atom=index<0 ? None : XInternAtom(x,property.constData(),True);
    Atom type=None;
    int format=0;
    unsigned long items=0,after=0;
    unsigned char *data=nullptr;
    QByteArray result;
    if (atom!=None && XGetWindowProperty(x,DefaultRootWindow(x),atom,0,maxProfileBytes/4,False,AnyPropertyType,
                                         &type,&format,&items,&after,&data)==Success && data && format==8 && !after)
        result=QByteArray(reinterpret_cast<const char *>(data),qsizetype(items));
    if (data) XFree(data);
    XCloseDisplay(x);
    return result;
}
}
QByteArray displayProfile(const Display &d) {
    return d.portal ? QByteArray() : x11Profile(d.id);
}
QColorSpace screenColors(const QWidget *widget) {
    const auto *screen=widget ? widget->screen() : nullptr;
    if (!screen || QGuiApplication::platformName()!="xcb") return QColorSpace::SRgb;
    return targetColors(x11Profile(screen->name()));
}
#elif !defined(__APPLE__)
QByteArray displayProfile(const Display &) {return {};}
QColorSpace screenColors(const QWidget *) {return QColorSpace::SRgb;}
#endif
}
