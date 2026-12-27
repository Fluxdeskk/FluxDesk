#include "portaldesk.h"
#include "brandinfo.h"
#include "linuxinput.h"
#include "log.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#include <QDBusUnixFileDescriptor>
#include <QElapsedTimer>
#include <QSocketNotifier>
#include <QTimer>
#include <QUuid>
#include <QtMath>
#include <linux/input-event-codes.h>
#include <stdexcept>

namespace flux {
namespace {
const QString service="org.freedesktop.portal.Desktop";
const QString desktop="/org/freedesktop/portal/desktop";
const QString screencast="org.freedesktop.portal.ScreenCast";
const QString remoteDesktop="org.freedesktop.portal.RemoteDesktop";
const QString requestInterface="org.freedesktop.portal.Request";
const QString sessionInterface="org.freedesktop.portal.Session";
constexpr int firstPicture=20000; // Milliseconds from the answer to the first picture.

int lower(int code) {
    return (code>='A' && code<='Z') || (code>=0xc0 && code<=0xde && code!=0xd7)?code+32:code;
}
bool writes(int code) {return (code>32 && code<=126) || (code>=0xa1 && code<=0xff);}
}
// ------------------------------------------------------------ places and keys
QRect portalArea(QSize picture,QSize canvas) {
    QRect area(QPoint(),picture.scaled(canvas,Qt::KeepAspectRatio));
    area.moveCenter(QRect(QPoint(),canvas).center());
    return area;
}
QPointF portalSpot(quint16 x,quint16 y,QSize canvas,QSize picture,QSizeF screen) {
    const auto area=portalArea(picture,canvas);
    if (area.isEmpty() || screen.isEmpty()) return {};
    const QPointF at=QPointF(spotOn({{},canvas},x,y))+QPointF(.5,.5)-QPointF(area.topLeft());
    // The portal refuses a place on the far edge itself.
    const auto on=[](double share,double size){return qBound(0.,share*size,qMax(0.,size-1./64));};
    return {on(at.x()/area.width(),screen.width()),on(at.y()/area.height(),screen.height())};
}
std::optional<PortalKey> portalKey(const PortalBoard &board,int code) {
    if (const int key=Keyboard::special(code)) return PortalKey{false,key};
    if (board.placed) {
        const int key=Keyboard::place(board.layouts.isEmpty()?Keyboard::american():board.layouts.first(),code);
        return key?std::optional(PortalKey{false,key}):std::nullopt;
    }
    if (!writes(code)) return {};
    const auto letter=char32_t(lower(code));
    int have=0;
    std::optional<int> place;
    for (const auto &keys:board.layouts) if (const auto s=keys.letters.constFind(letter);s!=keys.letters.constEnd()) {
        ++have;
        if (!place) place=s->key;
    }
    // Every layout has it, or nobody knows them. The desktop finds the key itself.
    if (have==board.layouts.size()) return PortalKey{true,int(keysymFor(letter))};
    // Programs take a shortcut by the place of its key while another script is in use.
    if (place) return PortalKey{false,*place};
    const auto &keys=Keyboard::american();
    if (const auto s=keys.letters.constFind(letter);s!=keys.letters.constEnd()) return PortalKey{false,s->key};
    return {};
}
std::optional<char32_t> portalMakes(const PortalBoard &board,int code,bool shift) {
    if (code==Qt::Key_Space) return U' ';
    if (Keyboard::special(code)) return char32_t(0);
    const auto key=portalKey(board,code);
    if (!key) return {};
    const auto letter=char32_t(lower(code));
    const bool caps=board.locks&board.known&CapsLock;
    if (board.layouts.isEmpty()) {
        const auto large=QChar::toUpper(letter);
        if (large==letter) return {}; // Where the layout has it, nobody knows.
        return shift!=caps?large:letter;
    }
    std::optional<char32_t> made;
    for (const auto &keys:board.layouts) {
        const auto s=key->symbol?keys.letters.value(letter):Keyboard::Stroke{key->code};
        const auto row=keys.makes.value(s.key);
        // Caps Lock turns letters only.
        const bool turned=caps && !s.third && row[0]!=row[1] && QChar::toUpper(row[0])==row[1];
        const auto now=row[size_t(((shift || s.shift)!=turned?1:0)+(s.third?2:0))];
        if (made && *made!=now) return char32_t(0);
        made=now;
    }
    return made;
}
void PortalAim::begin(QSizeF size,QSize pixels,Counts likely) {
    if (size==screen && pixels==picture) return;
    screen=size;picture=pixels;here.reset();asked.reset();
    way=std::abs(scale()-1)<.01?Counts::Units:likely;
}
QList<PortalStep> PortalAim::go(QPointF to,qint64 now) {
    const double s=scale();
    sent=now;
    // Only a place that both ways of counting tell apart proves anything.
    asked=std::abs(s-1)>=.01 && (to.x()+to.y())*std::abs(s-1)>24?std::optional(to):std::nullopt;
    if (way==Counts::Units) {here=to;return {{false,to}};}
    const QPointF limit(qMax(0.,screen.width()-1),qMax(0.,screen.height()-1)),pixel=to*s;
    if (pixel.x()<=limit.x() && pixel.y()<=limit.y()) {here=to;return {{false,pixel}};}
    asked.reset(); // Steps end up in the same place either way.
    QList<PortalStep> steps;
    if (!here) {
        const QPointF near(qMin(pixel.x(),limit.x()),qMin(pixel.y(),limit.y()));
        steps.append({false,near});
        here=near/s;
    }
    steps.append({true,to-*here});
    here=to;
    return steps;
}
void PortalAim::moved(QPointF by) {
    asked.reset();
    if (here) here=QPointF(qBound(0.,here->x()+by.x(),screen.width()),qBound(0.,here->y()+by.y(),screen.height()));
}
void PortalAim::told(QPoint at,qint64 now) {
    const double s=scale();
    if (asked && now-sent<3000000) {
        const auto off=[&](QPointF place){return (place-QPointF(at)).manhattanLength();};
        const auto units=off(*asked*s),pixels=way==Counts::Units?off(*asked):units;
        // Where a place in pixels went tells nothing new: it is right, or somebody here moved the mouse.
        if (way==Counts::Units && units>8 && pixels<4) {way=Counts::Pixels;here=QPointF(at)/s;asked.reset();return;}
        if (way==Counts::Pixels) {
            // Counted in units after all, it went `s` times as far.
            if (units>8 && off(*asked*s*s)<4) {way=Counts::Units;here=QPointF(at)/s;asked.reset();return;}
        }
    }
    if (!fresh(now)) here=QPointF(at)/s;
}
int portalButton(int code) {
    static constexpr int codes[]{0,BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA};
    return code>=1 && code<=mouseButtons?codes[code]:0;
}
// ------------------------------------------------------------- what a viewer does
void PortalHands::key(const PortalKey &k,bool down) {
    say(k.symbol?"NotifyKeyboardKeysym":"NotifyKeyboardKeycode",{},{k.code,uint(down)});
}
void PortalHands::type(char32_t letter,const PortalBoard &board) {
    QList<PortalKey> parts;
    if (letter=='\n' || letter=='\r') parts={{false,KEY_ENTER}};
    else if (letter=='\t') parts={{false,KEY_TAB}};
    else {
        const bool caps=board.locks&board.known&CapsLock;
        // With Caps Lock on, the key of the other size makes this letter.
        const auto other=QChar::toUpper(letter)!=letter?QChar::toUpper(letter):QChar::toLower(letter);
        const auto wanted=caps && other!=letter?other:letter;
        const auto has=[&](const Keyboard::Keys &keys){return keys.letters.contains(wanted);};
        if (board.layouts.isEmpty() || std::any_of(board.layouts.begin(),board.layouts.end(),has)) parts={{true,int(keysymFor(wanted))}};
        else for (const auto &keys:board.layouts) {
            // An accent on a key of its own first, and then the letter.
            const auto both=QString::fromUcs4(&letter,1).normalized(QString::NormalizationForm_D).toUcs4();
            if (both.size()!=2 || !keys.accents.contains(char32_t(both[1])) || !keys.letters.contains(char32_t(both[0]))) continue;
            parts={{true,int(Keyboard::deadKey(char32_t(both[1])))},{true,int(keysymFor(char32_t(both[0])))}};
            break;
        }
        // The desktop may still know a way.
        if (parts.isEmpty()) parts={{true,int(keysymFor(letter))}};
    }
    // The desktop adds Shift and AltGr as the letter needs them, so nothing of that may be held.
    QList<PortalKey> held;
    for (const int code:{int(Qt::Key_Shift),int(Qt::Key_AltGr)}) if (const auto it=pressed.constFind(code);it!=pressed.cend()) held.append(*it);
    for (const auto &k:std::as_const(held)) key(k,false);
    for (const auto &k:std::as_const(parts)) {key(k,true);key(k,false);}
    for (const auto &k:std::as_const(held)) key(k,true);
}
void PortalHands::act(const Input &e,const PortalBoard &board,uint node,const QList<PortalStep> &way) {
    switch (e.action) {
    case Action::Release:return lift();
    case Action::WindowsSecurity:case Action::Pen:return;
    case Action::Text:case Action::Locks:case Action::KeyDown:case Action::KeyUp: {
        if (!(devices&PortalOffer::Keyboard)) return;
        if (e.action==Action::Text) return textScalar(e.code)?type(char32_t(e.code),board):void();
        if (e.action==Action::Locks) {
            for (const auto &[bit,place]:{std::pair{int(CapsLock),KEY_CAPSLOCK},{int(NumLock),KEY_NUMLOCK}})
                if ((e.code>>8&bit) && (board.known&bit) && bool(e.code&bit)!=bool(board.locks&bit)) {key({false,place},true);key({false,place},false);}
            return;
        }
        if (e.action==Action::KeyUp) {
            // A key goes up as it went down, also when the layouts changed meanwhile.
            if (const auto it=pressed.constFind(e.code);it!=pressed.cend()) {const auto k=*it;pressed.erase(it);key(k,false);}
            return;
        }
        // Programs repeat a key that stays down by themselves.
        if (pressed.contains(e.code)) return;
        if (const auto k=portalKey(board,e.code)) {pressed.insert(e.code,*k);key(*k,true);}
        return;
    }
    default:break;
    }
    if (!(devices&PortalOffer::Pointer)) return;
    if (!e.free) {
        if (way.isEmpty()) return;
        for (const auto &step:way) {
            if (step.by) say("NotifyPointerMotion",{},{step.at.x(),step.at.y()});
            else say("NotifyPointerMotionAbsolute",{},{node,step.at.x(),step.at.y()});
        }
    } else if (e.action==Action::Move) say("NotifyPointerMotion",{},{double(e.distance().x()),double(e.distance().y())});
    if ((e.action==Action::Scroll || e.action==Action::Pan) && e.code) {
        // Ours count up and to the left, those of the portal down and to the right.
        const bool side=e.action==Action::Pan;
        const int amount=-qBound(-2400,e.code,2400);
        if (pixels) {
            auto &left=rest[side];
            left+=amount*pixels;
            if (const int steps=left/120) {left-=steps*120;say("NotifyPointerAxisDiscrete",{},{uint(side),steps});}
        } else if (amount%120==0 && !turned) say("NotifyPointerAxisDiscrete",{},{uint(side),amount/120});
        else {
            // Small turns, as a trackpad makes them: two units for each pixel under the finger.
            const double way=amount/2.;
            say("NotifyPointerAxis",{},{side?way:0.,side?0.:way});
            turned=true;
        }
    }
    if (const int button=portalButton(e.code);button && (e.action==Action::Down || e.action==Action::Up)) {
        const bool down=e.action==Action::Down;
        if (down==buttons.contains(button)) return;
        if (down) buttons.insert(button);else buttons.remove(button);
        say("NotifyPointerButton",{},{button,uint(down)});
    }
}
void PortalHands::settle() {
    if (std::exchange(turned,false)) say("NotifyPointerAxis",{{"finish",true}},{0.,0.});
}
void PortalHands::lift() {
    settle();
    const auto keys=std::exchange(pressed,{});
    for (const auto &k:keys) key(k,false);
    const auto down=std::exchange(buttons,{});
    for (const int button:down) say("NotifyPointerButton",{},{button,0u});
}
// ------------------------------------------------------------- the conversation
namespace {
std::mutex registry;
QHash<QString,std::weak_ptr<PortalDesk>> &desks() {static auto &all=*new QHash<QString,std::weak_ptr<PortalDesk>>;return all;}
QString place(const QString &id,bool use) {return id+(use?"|use":"|view");}
std::shared_ptr<PortalDesk> known(const QString &id,bool use) {
    const auto desk=desks().value(place(id,use)).lock();
    return desk && !desk->over()?desk:nullptr;
}
}
PortalDesk::Parts &PortalDesk::parts() {static auto &one=*new Parts;return one;}
static QDBusConnection busFor(const QString &name) {
    const auto &where=PortalDesk::parts().bus;
    return where.isEmpty()?QDBusConnection::connectToBus(QDBusConnection::SessionBus,name):QDBusConnection::connectToBus(where,name);
}
PortalBoard PortalDesk::board() {
    {
        std::lock_guard lock(registry);
        for (const auto &one:std::as_const(desks())) if (const auto desk=one.lock();desk && desk->wish.use) {
            std::lock_guard acts(desk->acting);
            if (desk->direct && desk->direct->ready()) return desk->direct->board();
        }
    }
    return parts().board?parts().board():PortalBoard{};
}
namespace {
struct Offered {std::mutex guard;PortalOffer known;QString asked;};
Offered &offered() {static auto &one=*new Offered;return one;}
}
std::optional<bool> PortalDesk::canUseIfTold() {
    const std::unique_lock lock(offered().guard,std::try_to_lock);
    const auto &now=offered().known;
    if (!lock || !now.known || offered().asked!=parts().bus) return {};
    return now.uses() || (parts().handsPossible && parts().handsPossible());
}
PortalOffer PortalDesk::offer(int timeout) {
    auto &[guard,known,asked]=offered();
    std::lock_guard lock(guard);
    if (asked!=parts().bus) {asked=parts().bus;known={};}
    if (known.known) return known;
    auto bus=parts().bus.isEmpty()?QDBusConnection::sessionBus():busFor("fluxdesk-offer");
    const auto all=[&](const QString &of){
        auto message=QDBusMessage::createMethodCall(service,desktop,"org.freedesktop.DBus.Properties","GetAll");
        message<<of;
        const QDBusReply<QVariantMap> reply=bus.call(message,QDBus::Block,timeout);
        if (!reply.isValid()) qCInfo(lcCapture).noquote()<<"The desktop portal does not tell about"<<of.section('.',-1)+":"<<reply.error().message();
        return reply;
    };
    const auto cast=all(screencast);
    if (!cast.isValid()) return {};
    known.known=true;
    known.sources=cast.value().value("AvailableSourceTypes").toUInt();
    known.cursors=cast.value().value("AvailableCursorModes").toUInt();
    known.castVersion=cast.value().value("version").toUInt();
    if (const auto remote=all(remoteDesktop);remote.isValid()) {
        known.devices=remote.value().value("AvailableDeviceTypes").toUInt();
        known.remoteVersion=remote.value().value("version").toUInt();
    }
    qCInfo(lcCapture).noquote()<<QString("The desktop portal shares sources %1 with pointers %2 (version %3) and input devices %4 (version %5).")
        .arg(known.sources).arg(known.cursors).arg(known.castVersion).arg(known.devices).arg(known.remoteVersion);
    return known;
}
bool PortalDesk::canUse(int timeout) {
    const auto now=offer(timeout);
    return now.uses() || (now.known && parts().handsPossible && parts().handsPossible());
}
QString PortalDesk::promise(bool use,bool added) {
    return QString("portal/%1%2").arg(added?"added-":"",use?"use":"view");
}
bool PortalDesk::promised(bool use) {return parts().kept && !parts().kept(promise(use,false)).isEmpty();}
void PortalDesk::forget() {
    if (parts().keep) for (const bool use:{true,false}) for (const bool added:{true,false}) parts().keep(promise(use,added),{});
}
// Asks the desktop one thing after the other, on the thread of the desk. It
// answers each with a signal of its own, once someone chose.
class PortalTalk final : public QObject {
    Q_OBJECT
public:
    explicit PortalTalk(PortalDesk &d):desk(d),name("fluxdesk-portal-"+QUuid::createUuid().toString(QUuid::Id128)),bus(busFor(name)) {
        deadline.setSingleShot(true);
        connect(&deadline,&QTimer::timeout,this,[this]{
            if (step==Live) end(PortalDesk::End::Broken,"No picture came through the screen sharing portal.");
            else end(PortalDesk::End::Unanswered,"Nobody answered the desktop's question.");
        });
        connect(&rest,&QTimer::timeout,this,[this]{settle();});
        connect(&look,&QTimer::timeout,this,[this]{watchKeys();});
    }
    ~PortalTalk() override {
        end(PortalDesk::End::None,{});
        QDBusConnection::disconnectFromBus(name);
    }
    void begin() {
        if (!bus.isConnected()) return end(PortalDesk::End::Broken,"There is no session bus: "+bus.lastError().message());
        gone.setConnection(bus);gone.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);gone.addWatchedService(service);
        connect(&gone,&QDBusServiceWatcher::serviceUnregistered,this,[this]{end(PortalDesk::End::Broken,"The desktop portal went away.");});
        deadline.start(PortalDesk::parts().patience);
        // The portal keeps its promises for a program by this name. In a
        // sandbox it knows it already, and earlier versions do not ask.
        auto who=QDBusMessage::createMethodCall(service,desktop,"org.freedesktop.host.portal.Registry","Register");
        who<<QString::fromUtf8(brand::id)<<QVariantMap{};
        auto *told=new QDBusPendingCallWatcher(bus.asyncCall(who,5000),this);
        connect(told,&QDBusPendingCallWatcher::finished,this,[this,told]{told->deleteLater();create();});
    }
private:
    enum Step { Create,Devices,Sources,Start,Live };
    void create() {
        if (over) return;
        const auto offer=PortalDesk::offer(5000);
        const uint kind=desk.wish.added?PortalOffer::Virtual:PortalOffer::Monitor;
        if (!offer.known || !(offer.sources&kind))
            return end(PortalDesk::End::Broken,offer.known?"The desktop portal does not share this kind of screen.":"The desktop portal does not answer.");
        remote=desk.wish.use && offer.uses();
        cast=offer;
        ask(remote?remoteDesktop:screencast,"CreateSession",{},{});
    }
    void ask(const QString &interface,const QString &method,QVariantList args,QVariantMap options) {
        // Subscribe before the method call. Only the request handle is
        // returned synchronously. The person's decision arrives in Response.
        const auto token="fluxdesk_"+QUuid::createUuid().toString(QUuid::Id128);
        options.insert("handle_token",token);
        if (step==Create) options.insert("session_handle_token",token);
        request=desktop+"/request/"+bus.baseService().mid(1).replace('.','_')+"/"+token;
        if (!bus.connect(service,request,requestInterface,"Response",this,SLOT(answer(uint,QVariantMap))))
            return end(PortalDesk::End::Broken,"Cannot listen to the desktop portal: "+bus.lastError().message());
        args.append(options);
        auto message=QDBusMessage::createMethodCall(service,desktop,interface,method);
        message.setArguments(args);
        auto *call=new QDBusPendingCallWatcher(bus.asyncCall(message,10000),this);
        connect(call,&QDBusPendingCallWatcher::finished,this,[this,call,method,expected=request]{
            call->deleteLater();
            const QDBusPendingReply<QDBusObjectPath> reply=*call;
            if (reply.isError()) end(PortalDesk::End::Broken,"The desktop portal refused "+method+": "+reply.error().message()+" ("+reply.error().name()+")");
            else if (reply.value().path()!=expected) end(PortalDesk::End::Broken,"The desktop portal answered "+method+" for another request.");
        });
    }
    QVariant handle() const {return QVariant::fromValue(QDBusObjectPath(session));}
    // What the desktop promised before, or asks to promise now.
    void remember(QVariantMap &options) {
        const auto &parts=PortalDesk::parts();
        options.insert("persist_mode",2u);
        const auto token=parts.kept?QString::fromUtf8(parts.kept(promise())):QString();
        if (!token.isEmpty()) {options.insert("restore_token",token);spent=true;}
    }
    QString promise() const {return PortalDesk::promise(remote,desk.wish.added);}
    void next(const QVariantMap &result) {
        if (step==Create) {
            const auto path=result.value("session_handle").toString();
            if (!path.startsWith(desktop+"/session/") || !bus.connect(service,path,sessionInterface,"Closed",this,SLOT(closed())))
                return end(PortalDesk::End::Broken,"The desktop portal gave no session.");
            session=path;
            step=Devices;
            if (remote) {
                QVariantMap options{{"types",uint(PortalOffer::Keyboard|PortalOffer::Pointer)}};
                if (cast.remoteVersion>=2) remember(options);
                return ask(remoteDesktop,"SelectDevices",{handle()},options);
            }
        }
        if (step==Devices) {
            step=Sources;
            QVariantMap options{{"types",uint(desk.wish.added?PortalOffer::Virtual:PortalOffer::Monitor)},{"multiple",false}};
            // Who works here has a pointer of their own, and gets the shape of this one apart.
            const uint first=remote?PortalOffer::Apart:PortalOffer::Drawn,second=remote?PortalOffer::Drawn:PortalOffer::Apart;
            cursor=cast.cursors&first?first:cast.cursors&second?second:uint(PortalOffer::Hidden);
            if (cast.castVersion>=2) options.insert("cursor_mode",cursor);
            if (!remote && cast.castVersion>=4) remember(options);
            return ask(screencast,"SelectSources",{handle()},options);
        }
        if (step==Sources) {
            // A promise counts once. The next one comes with the answer.
            if (spent && PortalDesk::parts().keep) PortalDesk::parts().keep(promise(),{});
            step=Start;
            {
                std::lock_guard lock(desk.mutex);
                desk.asking=micros();
            }
            return ask(remote?remoteDesktop:screencast,"Start",{handle(),QString()},{});
        }
        if (step==Start) started(result);
    }
    static QSizeF pair(const QVariant &value) {
        if (value.metaType()!=QMetaType::fromType<QDBusArgument>()) return {};
        const auto argument=value.value<QDBusArgument>();
        if (argument.currentSignature()!="(ii)") return {};
        int a=0,b=0;
        argument.beginStructure();argument>>a>>b;argument.endStructure();
        return QSizeF(a,b);
    }
    void started(const QVariantMap &result) {
        const auto streams=result.value("streams").value<QDBusArgument>();
        if (streams.currentSignature()!="a(ua{sv})") return end(PortalDesk::End::Broken,"The desktop portal returned no screen.");
        uint node=~0u;
        QVariantMap about;
        streams.beginArray();
        if (!streams.atEnd()) {
            streams.beginStructure();
            streams>>node>>about;
            streams.endStructure();
        }
        streams.endArray();
        if (node==~0u) return end(PortalDesk::End::Broken,"The desktop portal chose no screen.");
        if (desk.wish.added && about.value("source_type").toUInt()!=PortalOffer::Virtual)
            return end(PortalDesk::End::Broken,"The desktop portal did not return a virtual monitor.");
        if (const auto token=result.value("restore_token").toString().toUtf8();!token.isEmpty() && token.size()<=1024 && PortalDesk::parts().keep)
            PortalDesk::parts().keep(promise(),token);
        granted.node=node;granted.serial=about.value("pipewire-serial").toULongLong();granted.cursor=cursor;
        if (desk.wish.added) granted.wanted=desk.wish.canvas;
        const auto corner=pair(about.value("position")),size=pair(about.value("size"));
        const auto &parts=PortalDesk::parts();
        const bool device=desk.wish.use && !remote && parts.handsPossible && parts.handsPossible();
        const uint devices=remote?result.value("devices").toUInt()&(PortalOffer::Keyboard|PortalOffer::Pointer):
                           device?uint(PortalOffer::Keyboard|PortalOffer::Pointer):0;
        {
            std::lock_guard one(desk.acting);
            std::lock_guard lock(desk.mutex);
            desk.node=node;desk.given=devices;desk.byDevice=device;desk.asking=0;
            desk.apart=cursor==PortalOffer::Apart;
            desk.screen=QRectF(QPointF(corner.width(),corner.height()),size);
            if (devices && remote && !(parts.devices && cast.remoteVersion>=2)) byCalls(devices);
        }
        if (devices && remote && parts.devices && cast.remoteVersion>=2) {
            // The better way in, where the desktop has it. The other one is closed from then on.
            auto open=QDBusMessage::createMethodCall(service,desktop,remoteDesktop,"ConnectToEIS");
            open.setArguments({handle(),QVariantMap{}});
            auto *call=new QDBusPendingCallWatcher(bus.asyncCall(open,5000),this);
            const auto mapping=about.value("mapping_id").toString();
            connect(call,&QDBusPendingCallWatcher::finished,this,[this,call,mapping,devices]{
                call->deleteLater();
                if (over) return;
                const QDBusPendingReply<QDBusUnixFileDescriptor> reply=*call;
                std::lock_guard one(desk.acting);
                if (!reply.isError() && reply.value().isValid()) {
                    auto file=reply.value();
                    desk.direct=PortalDesk::parts().devices(file.takeFileDescriptor());
                }
                if (!desk.direct) {
                    qCInfo(lcInput).noquote()<<"The desktop has no input channel of its own, so the portal passes everything on:"<<reply.error().message();
                    return byCalls(devices);
                }
                desk.direct->aim(mapping,desk.screen);
                news=std::make_unique<QSocketNotifier>(desk.direct->descriptor(),QSocketNotifier::Read);
                connect(news.get(),&QSocketNotifier::activated,this,[this]{heed();});
                QTimer::singleShot(0,this,[this]{heed();});
            });
        }
        qCInfo(lcCapture).noquote()<<QString("The desktop shares %1 with input devices %2%3.").arg(desk.wish.added?"a virtual monitor":"a monitor").arg(devices)
            .arg(device?" through /dev/uinput":"");
        if (desk.wish.use && !devices) qCInfo(lcInput)<<"The desktop shares its screen, but the person here did not let others use it.";
        step=Live;
        deadline.start(firstPicture);
        if (remote && devices) rest.start(120);
        if (devices) watchKeys();
        openPictures();
    }
    // Input through the calls of the portal itself.
    void byCalls(uint devices) {
        desk.hands=std::make_unique<PortalHands>([this](const QString &method,const QVariantMap &options,const QVariantList &arguments){
            enqueue({method,options,arguments});
        });
        desk.hands->devices=devices;desk.hands->pixels=PortalDesk::parts().pixels;
    }
    void heed() {
        bool there=true;
        {
            std::lock_guard one(desk.acting);
            there=!desk.direct || desk.direct->heed();
        }
        if (!there && !over) end(PortalDesk::End::Stopped,"The desktop took its input channel back.");
    }
    void openPictures() {
        auto open=QDBusMessage::createMethodCall(service,desktop,screencast,"OpenPipeWireRemote");
        open.setArguments({handle(),QVariantMap{}});
        auto *call=new QDBusPendingCallWatcher(bus.asyncCall(open,10000),this);
        connect(call,&QDBusPendingCallWatcher::finished,this,[this,call]{
            call->deleteLater();
            const QDBusPendingReply<QDBusUnixFileDescriptor> reply=*call;
            if (over) return;
            if (reply.isError() || !reply.value().isValid())
                return end(PortalDesk::End::Broken,"The desktop portal gave no PipeWire connection: "+(reply.isError()?reply.error().message():QString("its file descriptor is invalid")));
            auto remote=reply.value();
            show(remote.takeFileDescriptor());
        });
    }
    void show(int fd) {
        granted.remote=fd;
        const auto &factory=PortalDesk::parts().pictures;
        if (!factory) return end(PortalDesk::End::Broken,"This build shows no pictures of a portal.");
        try {
            auto made=factory(granted,{[this]{arrived();},[this](const PortalPictures::Pointer &p){pointer(p);},
                                       // It may say so from the middle of its own work, and has to be there until that is done.
                                       [this](const QString &why){QMetaObject::invokeMethod(this,[this,why]{end(PortalDesk::End::Broken,why);},Qt::QueuedConnection);}});
            if (over) return;
            std::lock_guard lock(desk.mutex);
            desk.pictures=std::move(made);
        } catch (const std::exception &error) {end(PortalDesk::End::Broken,QString::fromUtf8(error.what()));}
    }
    void arrived() {
        deadline.stop();
        std::lock_guard lock(desk.mutex);
        if (over || !desk.pictures) return;
        desk.natural=desk.pictures->size();
        desk.state=PortalDesk::Stage::Shared;
        ++desk.count;
        desk.changed.notify_all();
    }
    void pointer(const PortalPictures::Pointer &p) {
        std::lock_guard lock(desk.mutex);
        const auto picture=desk.pictures?desk.pictures->size():desk.natural;
        if (p.shape.key) desk.seen.shape=p.shape;
        const auto now=micros();
        // Right after a viewer moved it, this may be where it was before.
        if (!p.shown || picture.isEmpty() || desk.seen.at.x()<0 || !desk.aim.fresh(now)) desk.seen.at=p.shown && !picture.isEmpty()?p.at:QPoint(-1,-1);
        if (p.shown) desk.aim.told(p.at,now);
        desk.natural=picture.isEmpty()?desk.natural:picture;
    }
    // A desktop without a keyboard gets one with the first key that is pressed.
    void watchKeys() {
        const auto &parts=PortalDesk::parts();
        if (parts.look) parts.look();
        look.start(parts.board && parts.board().layouts.isEmpty()?300:3000);
    }
    void settle() {
        std::lock_guard one(desk.acting);
        if (micros()-desk.turnedAt<=200000) return;
        if (desk.direct) {if (desk.direct->turning()) desk.direct->settle();}
        else if (desk.hands && desk.hands->turning()) desk.hands->settle();
    }
    void end(PortalDesk::End how,const QString &why) {
        if (std::exchange(over,true)) return;
        for (auto *t:{&deadline,&rest,&look}) t->stop();
        news.reset(); // Before the file that it watches.
        if (!request.isEmpty()) bus.send(QDBusMessage::createMethodCall(service,request,requestInterface,"Close"));
        if (!why.isEmpty()) {
            if (how==PortalDesk::End::Broken) qCWarning(lcCapture).noquote()<<why;
            else qCInfo(lcCapture).noquote()<<why;
        }
        desk.finish(how);
        if (session.isEmpty()) return;
        // Keys and buttons go up before the session closes. Nothing of it stays
        // open while the visitors leave.
        if (how!=PortalDesk::End::Stopped) {
            if (under) under->waitForFinished();
            QElapsedTimer clock;
            clock.start();
            for (const auto &note:std::as_const(notes)) if (clock.elapsed()<1000) bus.call(message(note),QDBus::Block,300);
            bus.call(QDBusMessage::createMethodCall(service,session,sessionInterface,"Close"),QDBus::Block,800);
        }
        notes.clear();session.clear();
    }
    // The portal handles calls on several threads, so two that are on their
    // way at the same time can change places. Each one waits for the answer to
    // the one before. Motion that waits meanwhile becomes one step.
    struct Note {QString method;QVariantMap options;QVariantList arguments;};
    QDBusMessage message(const Note &note) const {
        auto call=QDBusMessage::createMethodCall(service,desktop,remoteDesktop,note.method);
        call.setArguments(QVariantList{handle(),note.options}+note.arguments);
        return call;
    }
    void enqueue(Note note) { // Any thread.
        std::lock_guard lock(queue);
        if (!notes.isEmpty() && notes.last().method==note.method && note.options.isEmpty() && notes.last().options.isEmpty()) {
            auto &last=notes.last().arguments;
            if (note.method=="NotifyPointerMotionAbsolute") {last=note.arguments;return;}
            if (note.method=="NotifyPointerMotion" || note.method=="NotifyPointerAxis") {
                for (int i=0;i<2;++i) last[i]=last[i].toDouble()+note.arguments[i].toDouble();
                return;
            }
        }
        if (notes.size()>=most) {stuck=true;return;}
        notes.append(std::move(note));
        if (notes.size()==1) QMetaObject::invokeMethod(this,[this]{pump();},Qt::QueuedConnection);
    }
    void pump() {
        if (over || under) return;
        Note note;
        {
            std::lock_guard lock(queue);
            if (stuck) notes.clear();
            else if (notes.isEmpty()) return;
            else note=notes.takeFirst();
        }
        if (stuck) return end(PortalDesk::End::Broken,"The desktop portal takes no input any more.");
        under=new QDBusPendingCallWatcher(bus.asyncCall(message(note),5000),this);
        connect(under,&QDBusPendingCallWatcher::finished,this,[this,call=under,method=note.method]{
            const QDBusPendingReply<> reply=*call;
            call->deleteLater();
            if (under==call) under=nullptr;
            // The session may be closing. Otherwise once is enough for the log.
            if (reply.isError() && !std::exchange(refused,true)) qCWarning(lcInput).noquote()<<"The desktop portal refused"<<method+":"<<reply.error().message();
            pump();
        });
    }
private slots:
    void answer(uint code,const QVariantMap &result) {
        if (over) return;
        bus.disconnect(service,request,requestInterface,"Response",this,SLOT(answer(uint,QVariantMap)));
        request.clear();
        if (!code) return next(result);
        const char *steps[]{"creating the session","choosing the devices","choosing what to share","starting"};
        // 1 is someone who closed the question, 2 anything else.
        end(code==1?PortalDesk::End::TurnedDown:PortalDesk::End::Broken,
            QString("The desktop portal said no while %1 (response %2).").arg(steps[qMin(int(step),3)]).arg(code));
    }
    void closed() {end(PortalDesk::End::Stopped,"The desktop ended the screen sharing session.");}
private:
    PortalDesk &desk;
    const QString name;
    QDBusConnection bus;
    QDBusServiceWatcher gone;
    PortalOffer cast;
    QString session,request;
    Step step=Create;
    uint cursor=0;
    bool remote=false,spent=false,over=false;
    PortalDesk::Granted granted;
    QTimer deadline,rest,look;
    std::unique_ptr<QSocketNotifier> news; // Of the desktop's own devices.
    static constexpr int most=4096; // Notes that wait. Far more than a person makes.
    std::mutex queue;
    QList<Note> notes;
    QDBusPendingCallWatcher *under=nullptr; // The one on its way.
    bool stuck=false,refused=false;
};
// ------------------------------------------------------------------- the desk
std::shared_ptr<PortalDesk> PortalDesk::enter(const Wish &wish) {
    std::lock_guard lock(registry);
    // Who only looks sees the same screen as those who work on it.
    if (auto desk=known(wish.id,true)) return desk;
    if (!wish.use) if (auto desk=known(wish.id,false)) return desk;
    auto desk=std::make_shared<PortalDesk>(wish);
    desks().insert(place(wish.id,wish.use),desk);
    desk->start();
    return desk;
}
std::shared_ptr<PortalDesk> PortalDesk::find(const QString &id,bool use) {
    std::lock_guard lock(registry);
    if (auto desk=known(id,true)) return desk;
    return use?nullptr:known(id,false);
}
PortalDesk::Seen PortalDesk::pointer() {
    std::lock_guard lock(registry);
    Seen last;
    for (const auto &one:std::as_const(desks())) if (const auto desk=one.lock()) {
        std::lock_guard inside(desk->mutex);
        if (desk->state!=Stage::Shared) continue;
        if (desk->seen.shape.key) last.shape=desk->seen.shape;
        if (desk->seen.at.x()<0 || desk->natural.isEmpty()) continue;
        const auto area=portalArea(desk->natural,desk->canvas);
        const auto &at=desk->seen.at;
        last.at=desk->wish.corner+area.topLeft()+QPoint(at.x()*area.width()/desk->natural.width(),at.y()*area.height()/desk->natural.height());
        return last;
    }
    return last;
}
void PortalDesk::inject(const Display &d,const Input &e) {
    if (e.action==Action::Release) return release();
    // A key goes up on the screen where it went down, wherever the pointer is by then.
    static std::mutex guard;
    static auto &where=*new QHash<int,std::weak_ptr<PortalDesk>>;
    const bool down=e.action==Action::KeyDown || e.action==Action::Down,up=e.action==Action::KeyUp || e.action==Action::Up;
    const int id=e.action==Action::KeyDown || e.action==Action::KeyUp?e.code:-1-e.code;
    auto now=find(d.id,true);
    {
        std::lock_guard lock(guard);
        if (up) if (const auto old=where.take(id).lock();old && old!=now) {
            auto lifted=e;
            lifted.free=true;
            return old->act(lifted,{});
        }
        if (down && now) where.insert(id,now);
    }
    if (now) now->act(e,d.pixels);
}
void PortalDesk::release() {
    QList<std::shared_ptr<PortalDesk>> all;
    {
        std::lock_guard lock(registry);
        for (const auto &one:std::as_const(desks())) if (auto desk=one.lock()) all.append(std::move(desk));
    }
    for (const auto &desk:std::as_const(all)) desk->lift();
}
int PortalDesk::keyId(int code) {
    const auto key=portalKey(board(),code);
    return !key?-1:key->symbol?0x10000000|key->code:key->code;
}
PortalDesk::PortalDesk(Wish w):wish(std::move(w)),canvas(wish.canvas) {setObjectName("portal");}
PortalDesk::~PortalDesk() {quit();QThread::wait();}
void PortalDesk::run() {
    PortalTalk talk(*this);
    talk.begin();
    exec();
}
void PortalDesk::finish(End how) {
    {
        std::lock_guard one(acting);
        letGo();
        hands.reset();direct.reset();byDevice=false;
    }
    std::unique_ptr<PortalPictures> gone;
    {
        std::lock_guard busy(taking);
        std::lock_guard lock(mutex);
        gone=std::move(pictures);
        state=Stage::Over;ended=how;given=0;asking=0;seen={};
        changed.notify_all();
    }
}
bool PortalDesk::wait(quint64 &last,int ms) {
    std::unique_lock lock(mutex);
    changed.wait_for(lock,std::chrono::milliseconds(ms),[&]{return state==Stage::Over || count!=last;});
    if (state==Stage::Over) throw std::runtime_error(reason(ended).toStdString());
    if (count==last) return false;
    last=count;
    return true;
}
QString PortalDesk::reason(End how) {
    switch (how) {
    case End::Unanswered:return tr("Nobody answered this computer's desktop when it asked which screen to share.");
    case End::TurnedDown:return tr("Sharing the screen was turned down when this computer's desktop asked.");
    case End::Stopped:return tr("This computer's desktop stopped sharing the screen. It does so when someone here ends it or the screen locks.");
    default:return tr("Screen sharing stopped. This needs the desktop's own portal and PipeWire to work.");
    }
}
QImage PortalDesk::picture(QSize on) {
    std::lock_guard busy(taking);
    PortalPictures *from=nullptr;
    {
        std::lock_guard lock(mutex);
        from=pictures.get();
        canvas=on;
    }
    return from?from->take(on):QImage();
}
QSize PortalDesk::size() const {std::lock_guard lock(mutex);return natural;}
PortalDesk::Stage PortalDesk::stage() const {std::lock_guard lock(mutex);return state;}
PortalDesk::End PortalDesk::end() const {std::lock_guard lock(mutex);return ended;}
uint PortalDesk::devices() const {std::lock_guard lock(mutex);return given;}
qint64 PortalDesk::askingSince() const {std::lock_guard lock(mutex);return asking;}
void PortalDesk::act(const Input &e,QSize on) {
    std::lock_guard one(acting);
    uint to=0;
    QSize picture;
    QRectF area;
    std::optional<QPointF> spot;
    QList<PortalStep> way;
    const bool points=e.action==Action::Move || e.action==Action::Down || e.action==Action::Up || e.action==Action::Scroll || e.action==Action::Pan;
    {
        std::lock_guard lock(mutex);
        if (state!=Stage::Shared || !given) return;
        to=node;picture=natural;area=screen;
        if (area.size().isEmpty()) area.setSize(picture);
        if (points && !e.free && !picture.isEmpty() && !on.isEmpty()) spot=portalSpot(e.x,e.y,on,picture,area.size());
        aim.begin(area.size(),picture,parts().counts);
        if (spot && direct) aim.go(*spot,micros()); // It only has to know when.
        else if (spot && hands) way=aim.go(*spot,micros());
        else if (e.free && e.action==Action::Move) aim.moved(e.distance());
    }
    const auto &parts=PortalDesk::parts();
    if (direct && !direct->ready()) return;
    const auto board=direct?direct->board():parts.board?parts.board():PortalBoard{};
    if (direct || hands) {
        if (direct) {
            if (!points || spot || e.free) direct->act(e,board.layouts.isEmpty()?Keyboard::american():board.layouts.first(),[&]{return *spot;});
        } else hands->act(e,board,to,way);
        if (direct?direct->turning():hands->turning()) turnedAt=micros();
        // The desktop tells where the pointer went a little later, and leaves
        // out steps that come fast. Whoever only watches sees it move now.
        std::lock_guard lock(mutex);
        if (spot && apart && seen.at.x()>=0 && natural==picture)
            seen.at={qMin(picture.width()-1,int(spot->x()*picture.width()/area.width())),qMin(picture.height()-1,int(spot->y()*picture.height()/area.height()))};
    } else if (byDevice && parts.hands && (spot || e.free || !points))
        parts.hands(e,board,area,spot.value_or(QPointF()));
}
void PortalDesk::lift() {
    std::lock_guard one(acting);
    letGo();
}
void PortalDesk::letGo() {
    if (direct) direct->lift();
    else if (hands) hands->lift();
    else if (byDevice && parts().handsLift) parts().handsLift();
}
}
#include "portaldesk.moc"
