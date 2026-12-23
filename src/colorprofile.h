#pragma once
#include "model.h"
#include <QColorSpace>
#include <QColorTransform>
#include <array>
#include <deque>
class QWidget;

namespace flux {
// A display profile says what the pixels of a display mean. With the host's,
// a viewer can show its colors the way they look there. Ordinary profiles have
// a few kilobytes, calibrated ones with tables some hundred.
constexpr int maxProfileBytes=1024*1024;
// A profile from anywhere, checked: one for an RGB display or color space that
// colors can be converted from. Anything else gives an invalid color space.
QColorSpace profileColors(const QByteArray &icc);
// Host: the profile of a display, as its pictures are captured. Empty if the
// system does not say.
QByteArray displayProfile(const Display &display);
// Viewer: the colors the window of `widget` is shown in. sRGB where the system
// does not say, invalid if what it says cannot be used.
QColorSpace screenColors(const QWidget *widget);

// Profiles travel as session messages that start with `profileMark`. Each one
// has a piece of the profile of one display, so that every transport carries
// it. Then come the display, the size of the whole profile and the place of the
// piece. A profile of size zero says that there is none.
constexpr QByteArrayView profileMark("FXCP",4);
class ProfileSender {
    struct Job {int display=0;quint64 serial=0;QByteArray icc;qsizetype at=0;};
    std::deque<Job> jobs;
    qsizetype last=-1;
public:
    static constexpr qsizetype piece=16*1024;
    // The newest profile of a display replaces one that is still waiting.
    void add(int display,quint64 serial,QByteArray icc);
    void clear() {jobs.clear();last=-1;}
    bool empty() const {return jobs.empty();}
    // The next message, for a display that is still the same, or empty.
    QByteArray next(const std::function<bool(int display,quint64 serial)> &current);
    // The message from next() is on its way.
    void sent();
};
class ProfileReceiver {
    struct Part {quint32 size=0;QByteArray data;};
    std::array<Part,maxDisplays> parts;
public:
    enum Result {Damaged,Partial,Complete};
    // `display` tells which one the message is about unless it is damaged.
    Result add(const QByteArray &message,int &display);
    // The profile, empty if there is none. Call once a message completes it.
    QByteArray take(int display) {return std::exchange(parts[size_t(display)],{}).data;}
    void reset(int display) {parts[size_t(display)]={};}
};

// Converts pictures from the colors of the host's display to the colors of the
// display here. Does nothing while either is unknown or both are the same.
class ColorMatch {
    QColorSpace from,to;
    QColorTransform convert;
    bool on=false;
public:
    // True if anything changed.
    bool set(const QColorSpace &source,const QColorSpace &target);
    bool active() const {return on;}
    // In place: all of a picture in 32-bit RGB, or only `area` of it.
    void apply(QImage &image) const;
    void apply(QImage &image,QRect area) const;
    const QColorTransform &transform() const {return convert;}
};
}
