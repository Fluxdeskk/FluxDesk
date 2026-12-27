// The viewer chooses what matters most in the picture, its size and the most
// it may use, during a session. The host set the limits: nobody gets more than
// it would send by itself. Both sides said that they understand this before
// any message here, so earlier versions see none of it. The frame rate has a
// message of its own since the first version, see Preferences.
#include "link.h"
#include "language.h"
#include "log.h"
#include <QtEndian>

namespace flux {
namespace W=HostWire;
namespace {
constexpr int heights[]={0,2160,1440,1080,720,540};
constexpr qint64 pause=600000; // Each change starts the picture again.
void put16(QByteArray &b,int value) {char two[2];qToBigEndian(quint16(value),two);b.append(two,2);}
int get16(const QByteArray &b,int at) {return qFromBigEndian<quint16>(b.constData()+at);}
bool height(int value) {return std::find(std::begin(heights),std::end(heights),value)!=std::end(heights);}
constexpr QByteArrayView marker("FXPICT",6);
}
QByteArray W::pictureOffer(const PictureOffer &o) {
    QByteArray b(1,char(PictureOffered));
    if (!o.modes) return b; // No longer.
    b.append(char(o.modes));put16(b,o.height);put16(b,o.mbps);
    b.append(char(o.now.mode));put16(b,o.now.height);put16(b,o.now.mbps);
    return b;
}
std::optional<PictureOffer> W::readPictureOffer(const QByteArray &b) {
    if (b.size()==1) return PictureOffer{};
    if (b.size()!=11) return {};
    PictureOffer o;
    o.modes=quint8(b[1]);o.height=get16(b,2);o.mbps=get16(b,4);
    if (quint8(b[6])>quint8(Mode::Weave)) return {};
    o.now={Mode(b[6]),get16(b,7),get16(b,9)};
    if (!o.modes || o.modes>15 || !o.offers(o.now.mode) || !height(o.height) || !height(o.now.height) || o.mbps<1 || o.mbps>1000 || o.now.mbps<1 || o.now.mbps>o.mbps) return {};
    return o;
}
QByteArray W::pictureWish(const PictureChoiceNow &c) {
    QByteArray b(1,char(AskPicture));
    b.append(char(c.mode));put16(b,c.height);put16(b,c.mbps);
    return b;
}
std::optional<PictureChoiceNow> W::readPictureWish(const QByteArray &b) {
    if (b.size()!=6 || quint8(b[1])>quint8(Mode::Weave)) return {};
    const PictureChoiceNow c{Mode(b[1]),get16(b,2),get16(b,4)};
    if (!height(c.height) || c.mbps<1 || c.mbps>1000) return {};
    return c;
}
PictureChoiceNow PictureOffer::within(PictureChoiceNow wish) const {
    if (!offers(wish.mode)) wish.mode=now.mode;
    if (height && (!wish.height || wish.height>height)) wish.height=height;
    wish.mbps=qBound(1,wish.mbps,mbps);
    return wish;
}

// Host: what this viewer can have. Lossless has no speed limit, so it is only
// on offer where the host uses it itself.
PictureOffer Link::pictureOffer() const {
    const auto &c=*controls;
    PictureOffer o;
    if (!offersPicture()) return o;
    o.modes=1<<int(Mode::Weave);
    if (c.ceiling.mode==Mode::Exact) o.modes|=1<<int(Mode::Exact);
#ifndef FLUX_LITE
    if (supportsVideo || can(Vp9Video) || can(Av1Video)) o.modes|=1<<int(Mode::Motion);
    if (supportsVideo && !ordinaryVideo) o.modes|=1<<int(Mode::Studio);
#elif defined(FLUX_PHONE_VIDEO)
    if (supportsVideo && Encoder::makesVideo()) o.modes|=1<<int(Mode::Motion);
#endif
    o.modes|=1<<int(cfg.mode);
    o.height=c.ceiling.resolution;o.mbps=c.ceiling.mbps;
    o.now={pictureMode(),cfg.resolution,cfg.mbps};
    return o;
}
// The abilities depend on this, so it may not ask for them.
bool Link::offersPicture() const {
    return cfg.pictureChoice && !controls->withdrawn;
}
Mode Link::pictureMode() const {
    return cfg.otherVideo && (can(Vp9Video) || can(Av1Video)) ? Mode::Motion : cfg.mode;
}
void Link::keepLimits() {
    controls->ceiling={cfg.otherVideo?Mode::Motion:cfg.mode,cfg.resolution,cfg.mbps};
}
// Host: turns this on or off, also during the session. Off brings back what the
// host sends by itself.
void Link::allowPictureChoice(bool on) {
    if (!hosting || cfg.pictureChoice==on) return;
    const bool told=phase==Phase::Live && can(PictureChoice);
    cfg.pictureChoice=on;
    if (phase!=Phase::Live) return;
    auto &c=*controls;
    if (!on) {
        if (told) send(Machine,0,W::pictureOffer({}));
        if (phase==Phase::Live) changePicture({c.ceiling.mode,c.ceiling.resolution,c.ceiling.mbps});
    }
    if (phase!=Phase::Live) return;
    stateAbilities();tellPicture();
}
void Link::tellPicture() {
    if (hosting && phase==Phase::Live && can(PictureChoice)) send(Machine,0,W::pictureOffer(pictureOffer()));
}
void Link::askPicture(const PictureChoiceNow &wish) {
    auto &c=*controls;
    if (!can(PictureChoice)) return;
    // The last wish counts, after a moment.
    c.wish=wish;
    const auto now=micros();
    const auto wait=qMax<qint64>(0,c.pictureAt+pause-now);
    if (c.wishing) return;
    c.wishing=true;
    QTimer::singleShot(int(wait/1000),this,[this]{
        auto &c=*controls;
        c.wishing=false;
        if (phase!=Phase::Live || !can(PictureChoice)) return;
        c.pictureAt=micros();
        changePicture(pictureOffer().within(c.wish));
        tellPicture();
    });
}
void Link::changePicture(const PictureChoiceNow &next) {
    if (next==PictureChoiceNow{pictureMode(),cfg.resolution,cfg.mbps}) return;
    const auto before=cfg;
    cfg.otherVideo=false;
    cfg.mode=next.mode;cfg.resolution=next.height;cfg.mbps=next.mbps;
    settleMode();
    qCInfo(lcSession).noquote()<<tag()<<QString("sends %1 at up to %2 Mbps per display, as the viewer chose.")
        .arg(cfg.resolution?QString("%1p").arg(cfg.resolution):QString("the full size")).arg(cfg.mbps);
    for (int i=0;i<cfg.screens.size() && phase==Phase::Live;++i) if (present(i)) {
        if (before.mode==cfg.mode && before.otherVideo==cfg.otherVideo && before.mbps==cfg.mbps && before.streamSize(i)==cfg.streamSize(i)) continue;
        ++places[i].serial;senders[i].reset();
        // On the ordered stream of the display, ahead of the new pictures.
        auto b=marker.toByteArray();
        const auto size=cfg.streamSize(i);
        b.append(char(cfg.mode));put16(b,size.width());put16(b,size.height());
        send(Video,i,b);
        if (phase!=Phase::Live) return;
        startDisplay(i);
        if (stalledAt) senders[i]->setFrameRate(0);
        else senders[i]->setFrameRate(rateOf(i));
    }
    if (phase!=Phase::Live) return;
    stateAbilities(); // HDR and exact colors depend on the mode.
    emit pictureChanged(pictureMode(),cfg.resolution,cfg.mbps);
}
bool Link::pictureMarker(const QByteArray &b) {return b.size()==11 && b.startsWith(marker);}
bool Link::repicture(int i,const QByteArray &b) {
    const QSize size(get16(b,7),get16(b,9));
    if (!(abilities()&PictureChoice) || !controls->pictureOffered || quint8(b[6])>quint8(Mode::Weave)) return false;
    auto next=cfg;next.screens[i].pixels=size;
    if (!supported(size) || !next.supportedDisplays()) return false;
    const bool other=cfg.screens[i].pixels!=size;
    cfg.screens[i].pixels=size;
    cfg.mode=Mode(b[6]);
    // Pictures of the other displays may still be on their way as they were.
    modes[size_t(i)]=cfg.mode;
    ++places[i].serial;receivers[i].reset();
    latest[i]={};received[i]=submitted[i]=acknowledged[i]=0;
    startDisplay(i);
    if (other) emit displayResized(i,cfg.screens[i]);
    if (phase==Phase::Live) sayAbilities(); // Some depend on the mode.
    return true;
}
void Link::requestPicture(PictureChoiceNow wish) {
    if (hosting || phase!=Phase::Live || !can(PictureChoice) || !controls->pictureOffered) return;
    send(Machine,0,W::pictureWish(wish));
}
}
