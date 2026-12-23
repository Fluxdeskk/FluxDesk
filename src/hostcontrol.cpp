#include "hostcontrol.h"
#include "language.h"
#include "log.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTimer>
#include <QtEndian>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <atomic>
#include <cmath>

namespace flux {
namespace {
std::atomic<bool> leaving{false};
std::atomic<int> questions{0};
template<class T> void put(QByteArray &b,T v) {char bytes[sizeof(T)];qToBigEndian(v,bytes);b.append(bytes,sizeof(T));}
template<class T> T get(const QByteArray &b,int at) {return qFromBigEndian<T>(b.constData()+at);}
QString hertz(int refresh) {
    if (!refresh) return {};
    return refresh%100 ? QString::number(refresh/100.,'f',2)+" Hz" : QString("%1 Hz").arg(refresh/100);
}
// The system reports the new size a moment after the change.
void settle(std::shared_ptr<Resolutions> modes,QString id,QSize pixels,int tries,std::function<void(QVector<Display>)> done) {
    const auto now=modes->displays();
    const auto found=std::find_if(now.begin(),now.end(),[&](const Display &d){return d.id==id;});
    const bool shown=found!=now.end() && found->pixels==pixels;
    if (!shown && tries>=30)
        qCWarning(lcCapture).noquote()<<QString("Display %1 %2 3 s after the change to %3x%4.").arg(id)
            .arg(found==now.end()?QString("was gone"):QString("still showed %1x%2").arg(found->pixels.width()).arg(found->pixels.height()))
            .arg(pixels.width()).arg(pixels.height());
    if (shown || tries>=30) return done(found!=now.end()?now:QVector<Display>{});
    QTimer::singleShot(100,qApp,[=]{settle(modes,id,pixels,tries+1,done);});
}
}
void Resolutions::apply(const Display &display,const DisplayMode &mode,std::function<void(QVector<Display>)> done) {
    auto self=shared_from_this();
    if (!qApp) return done({});
    QMetaObject::invokeMethod(qApp,[self,display,mode,done]{
        if (!self->set(display,mode)) return done({});
        settle(self,display.id,mode.pixels,0,done);
    },Qt::QueuedConnection);
}
QString describe(const DisplayMode &m) {
    const auto look=m.scaled ? m.pixels/2 : m.pixels;
    QString text=QString("%1 × %2").arg(look.width()).arg(look.height());
    if (m.scaled) text+=" HiDPI";
    if (m.refresh) text+="  ·  "+hertz(m.refresh);
    return text;
}
int closestMode(const QVector<DisplayMode> &modes,QSize area,const DisplayMode &current) {
    if (modes.isEmpty() || area.isEmpty()) return -1;
    const double wanted=double(area.width())/area.height();
    auto score=[&](const DisplayMode &m) {
        const bool fits=m.pixels.width()<=area.width() && m.pixels.height()<=area.height();
        const qint64 size=qint64(m.pixels.width())*m.pixels.height();
        const double shape=std::abs(double(m.pixels.width())/m.pixels.height()-wanted);
        // In order: not cut off, the same kind of text, the most of the area or
        // the least too much, the right shape, then the refresh rate it had.
        return std::make_tuple(fits,m.scaled==current.scaled,fits?size:-size,-shape,m.refresh==current.refresh,m.refresh);
    };
    int best=0;
    for (int i=1;i<modes.size();++i) if (score(modes[i])>score(modes[best])) best=i;
    return best;
}

namespace ModeRecord {
namespace {
constexpr auto group="displayModes/restore";
QVariantList rows() {return QSettings().value(group).toList();}
void write(const QVariantList &list) {
    QSettings settings;
    if (list.isEmpty()) settings.remove(group);
    else settings.setValue(group,list);
    settings.sync();
    // Without this record, a mode a session changed stays if the app ends first.
    if (settings.status()!=QSettings::NoError)
        qCWarning(lcCapture).noquote()<<QString("Could not record display modes to put back in %1: settings error %2.")
                                         .arg(settings.fileName()).arg(int(settings.status()));
}
}
void remember(const Display &display,const DisplayMode &original) {
    auto list=rows();
    for (const auto &row:list) if (row.toMap().value("display").toString()==display.id) return; // The first one counts.
    list.append(QVariantMap{{"display",display.id},{"hardware",display.hardwareId},{"width",original.pixels.width()},
        {"height",original.pixels.height()},{"refresh",original.refresh},{"scaled",original.scaled}});
    write(list);
}
void forget(const QString &display) {
    auto list=rows();
    list.removeIf([&](const QVariant &row){return row.toMap().value("display").toString()==display;});
    write(list);
}
QList<Entry> entries() {
    QList<Entry> result;
    for (const auto &row:rows()) {
        const auto v=row.toMap();
        Entry e{v.value("display").toString(),v.value("hardware").toString(),
                {{v.value("width").toInt(),v.value("height").toInt()},v.value("refresh").toInt(),v.value("scaled").toBool()}};
        if (!e.display.isEmpty() && e.mode.valid()) result.append(e);
    }
    return result;
}
int restore(Resolutions &modes,const QVector<Display> &present) {
    int count=0;
    for (const auto &entry:entries()) {
        const auto found=std::find_if(present.begin(),present.end(),[&](const Display &d){
            return d.id==entry.display && d.hardwareId==entry.hardware && !d.virtualScreen;
        });
        if (found!=present.end()) {
            int current=-1;
            const auto list=modes.modes(*found,current);
            if (list.contains(entry.mode) && (current<0 || list[current]!=entry.mode)) {
                if (!modes.set(*found,entry.mode)) { // Try again next time.
                    qCWarning(lcCapture).noquote()<<"Could not put display"<<entry.display<<"back to"<<describe(entry.mode)
                                                  <<"after an earlier session. The next start tries again.";
                    continue;
                }
                ++count;
            }
        }
        // A display that is gone has its own mode when it returns.
        forget(entry.display);
    }
    if (count) qCInfo(lcCapture)<<"Put back the mode of"<<count<<"display(s) that an earlier session changed.";
    return count;
}
}

void hostQuestion(bool open) {
    if (open) ++questions;
    else if (questions.fetch_sub(1)<=0) ++questions; // Never below none.
}
bool hostQuestionOpen() {return questions>0;}
bool powerStarting() {return leaving;}
void setPowerStarting() {leaving=true;}
QString powerName(int action) {
    return action==Restart ? "restart" : action==ShutDown ? "shut down" :
           action==SafeMode ? "restart in safe mode with networking" : QString();
}
QByteArray publicKeyOf(const QByteArray &seed) {
    if (seed.size()!=32) return {};
    auto *key=EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,reinterpret_cast<const uchar *>(seed.constData()),32);
    if (!key) return {};
    QByteArray bytes(32,0);
    size_t size=32;
    const bool ok=EVP_PKEY_get_raw_public_key(key,reinterpret_cast<uchar *>(bytes.data()),&size)==1 && size==32;
    EVP_PKEY_free(key);
    return ok?bytes:QByteArray();
}
quint16 resumePort(const QByteArray &key) {
    return key.size()==32?quint16(49152+(qFromBigEndian<quint16>(key.constData())&0x3fff)):0;
}
QByteArray randomBytes(int size) {
    QByteArray bytes(size,0);
    return RAND_priv_bytes(reinterpret_cast<uchar *>(bytes.data()),size)==1?bytes:QByteArray();
}

namespace HostWire {
QByteArray mode(const DisplayMode &m,quint8 flags) {
    QByteArray b;
    put(b,quint16(m.pixels.width()));put(b,quint16(m.pixels.height()));put(b,quint16(m.refresh));
    b.append(char(flags|(m.scaled?Scaled:0)));
    return b;
}
std::optional<DisplayMode> readMode(const QByteArray &b,int at,quint8 *flags) {
    if (at<0 || b.size()<at+modeBytes) return {};
    const auto bits=quint8(b[at+6]);
    DisplayMode m{{get<quint16>(b,at),get<quint16>(b,at+2)},get<quint16>(b,at+4),bool(bits&Scaled)};
    if (bits>7 || !m.valid()) return {};
    if (flags) *flags=bits;
    return m;
}
QList<QByteArray> modeList(int display,const QVector<DisplayMode> &modes,int current,int original) {
    QList<QByteArray> parts;
    const int count=int(qMin<qsizetype>(modes.size(),maxModes));
    const int total=qMax(1,(count+modesPerPart-1)/modesPerPart);
    for (int part=0;part<total;++part) {
        QByteArray b;
        b.append(char(Modes)).append(char(display)).append(char(part)).append(char(total));
        for (int i=part*modesPerPart;i<qMin(count,(part+1)*modesPerPart);++i)
            b+=mode(modes[i],quint8((i==current?Current:0)|(i==original?Original:0)));
        parts.append(b);
    }
    return parts;
}
std::optional<Part> readPart(const QByteArray &b) {
    if (b.size()<4 || quint8(b[0])!=Modes || (b.size()-4)%modeBytes) return {};
    Part p{quint8(b[1]),quint8(b[2]),quint8(b[3])};
    const int count=int((b.size()-4)/modeBytes);
    if (p.display>=maxDisplays || p.parts<1 || p.parts>maxParts || p.part>=p.parts || count>modesPerPart ||
        (p.part<p.parts-1 && count!=modesPerPart)) return {};
    for (int i=0;i<count;++i) {
        quint8 flags=0;
        const auto m=readMode(b,4+i*modeBytes,&flags);
        if (!m || p.modes.contains(*m)) return {};
        // At most one is shown now, and at most one is the one to go back to.
        if (flags&Current) {if (p.current>=0) return {};p.current=i;}
        if (flags&Original) {if (p.original>=0) return {};p.original=i;}
        p.modes.append(*m);
    }
    return p;
}
QVector<DisplayMode> usable(const QVector<DisplayMode> &modes,int &current) {
    QVector<DisplayMode> result;
    const auto now=current>=0 && current<modes.size() ? std::optional(modes[current]) : std::nullopt;
    // The current one first, so that it is never the one left out.
    if (now && now->valid()) result.append(*now);
    for (const auto &m:modes) if (m.valid() && !result.contains(m) && result.size()<maxModes) result.append(m);
    std::stable_sort(result.begin(),result.end(),[](const DisplayMode &a,const DisplayMode &b){
        const auto sa=a.scaled?a.pixels/2:a.pixels,sb=b.scaled?b.pixels/2:b.pixels;
        return std::make_tuple(qint64(sa.width())*sa.height(),a.scaled,a.refresh)>std::make_tuple(qint64(sb.width())*sb.height(),b.scaled,b.refresh);
    });
    current=now ? int(result.indexOf(*now)) : -1;
    return result;
}
QByteArray ticket(int seconds,const QByteArray &secret,const QByteArray &host,const QByteArray &routes) {
    QByteArray b(1,char(Ticket));
    put(b,quint16(seconds));
    return b+secret+host+routes;
}
bool readTicket(const QByteArray &b,int &seconds,QByteArray &secret,QByteArray &host,QByteArray &routes) {
    if (b.size()<67 || b.size()>91 || (b.size()-67)%6 || quint8(b[0])!=Ticket) return false;
    seconds=get<quint16>(b,1);
    secret=b.mid(3,32);host=b.mid(35,32);routes=b.mid(67);
    for (int i=0;i<routes.size();i+=6) if (!get<quint16>(routes,i+4)) return false;
    return seconds>=10 && seconds<=3600;
}
QString answerText(int display,quint8 answer,const DisplayMode &m) {
    const auto name=tr("Display %1").arg(display+1);
    switch (answer) {
    case Done: return tr("%1 now shows %2.").arg(name,describe(m));
    case Restored: return tr("%1 is back to its own resolution.").arg(name);
    case Declined: return tr("The host did not allow another resolution.");
    case Failed: return tr("The host could not change display %1.").arg(display+1);
    case Busy: return tr("The host is answering another request. Try again in a moment.");
    case Unavailable: return tr("The host does not offer that resolution now.");
    case Asking: return tr("Waiting for the host to allow %1…").arg(describe(m));
    }
    return {};
}
QList<QByteArray> layout(quint8 serial,const QVector<Arrange::Spot> &spots) {
    QList<QByteArray> parts;
    const int count=int(qMin<qsizetype>(spots.size(),maxSpots));
    const int total=qMax(1,(count+spotsPerPart-1)/spotsPerPart);
    for (int part=0;part<total;++part) {
        QByteArray b;
        b.append(char(Layout)).append(char(serial)).append(char(part)).append(char(total));
        for (int i=part*spotsPerPart;i<qMin(count,(part+1)*spotsPerPart);++i) {
            const auto &s=spots[i];
            b.append(char(s.display<0?255:s.display));
            put(b,qint16(s.area.x()));put(b,qint16(s.area.y()));put(b,quint16(s.area.width()));put(b,quint16(s.area.height()));
        }
        parts.append(b);
    }
    return parts;
}
std::optional<LayoutPart> readLayout(const QByteArray &b) {
    if (b.size()<4 || quint8(b[0])!=Layout || (b.size()-4)%spotBytes) return {};
    LayoutPart p{quint8(b[1]),quint8(b[2]),quint8(b[3]),{}};
    const int count=int((b.size()-4)/spotBytes);
    if (p.parts<1 || p.parts>layoutParts || p.part>=p.parts || count>spotsPerPart ||
        (p.part<p.parts-1 && count!=spotsPerPart)) return {};
    for (int i=0;i<count;++i) {
        const int at=4+i*spotBytes,id=quint8(b[at]);
        const QRect area(get<qint16>(b,at+1),get<qint16>(b,at+3),get<quint16>(b,at+5),get<quint16>(b,at+7));
        if ((id>=maxDisplays && id!=255) || area.isEmpty()) return {};
        p.spots.append({id==255?-1:id,area});
    }
    return p;
}
QByteArray places(quint8 serial,const QVector<QPoint> &at) {
    QByteArray b;
    b.append(char(AskLayout)).append(char(serial)).append(char(at.size()));
    for (const auto &p:at) {put(b,qint16(p.x()));put(b,qint16(p.y()));}
    return b;
}
bool readPlaces(const QByteArray &b,quint8 &serial,QVector<QPoint> &at) {
    if (b.size()<3 || quint8(b[0])!=AskLayout) return false;
    const int count=quint8(b[2]);
    if (count<1 || count>maxSpots || b.size()!=3+count*4) return false;
    serial=quint8(b[1]);at.clear();
    for (int i=0;i<count;++i) at.append({get<qint16>(b,3+i*4),get<qint16>(b,5+i*4)});
    return true;
}
QString layoutText(quint8 answer) {
    switch (answer) {
    case Done: return tr("The displays are arranged.");
    case Busy: return tr("The host is busy with another change. Try again in a moment.");
    case Unavailable: return tr("The displays there changed in the meantime. Look at them again.");
    }
    return tr("The host could not arrange its displays.");
}
}

HostControls::HostControls()=default;
HostControls::~HostControls() {
    // No more calls into the Link once it is gone.
    std::lock_guard lock(anchor->mutex);
    anchor->owner=nullptr;
}
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS) && !defined(Q_OS_LINUX)
std::shared_ptr<Resolutions> resolutions() {return {};}
std::shared_ptr<Power> powerControl() {return {};}
#endif
}
