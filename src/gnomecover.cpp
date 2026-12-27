// The cover on GNOME with Wayland. Its compositor lets a program set the color
// tables of the monitors, as its own settings do. Version 49 also has a session
// for calibrations that nothing else disturbs. But if the monitor goes while one
// is open, the whole desktop can crash (tried with 50.1), so that only tells how
// long a table is.
#include "coverparts.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QHash>
#include <QJsonArray>
#include <QUuid>
#include <algorithm>
#include <mutex>
#include <optional>
#include <unistd.h>

namespace flux {
namespace {
using Table=QList<ushort>;
constexpr auto config="org.gnome.Mutter.DisplayConfig",configAt="/org/gnome/Mutter/DisplayConfig";
constexpr auto color="org.gnome.Mutter.ColorManager",colorAt="/org/gnome/Mutter/ColorManager",session="org.gnome.Mutter.ColorManager.Calibration";
Table straight(int size) {
    Table line(size);
    for (int i=0;i<size;++i) line[i]=ushort(i*65535/qMax(1,size-1));
    return line;
}
bool black(const Table &t) {return std::all_of(t.begin(),t.end(),[](ushort v){return !v;});}
QByteArray packed(const Table &t) {return QByteArray(reinterpret_cast<const char *>(t.constData()),t.size()*2).toBase64();}
Table unpacked(const QJsonValue &v) {
    const auto raw=QByteArray::fromBase64(v.toString().toLatin1());
    return Table(reinterpret_cast<const ushort *>(raw.constData()),reinterpret_cast<const ushort *>(raw.constData())+raw.size()/2);
}
constexpr auto made="MetaVendor"; // The monitors that Mutter makes for viewers. Nobody sits in front of them.
struct Crtc {quint32 id=0;Table red,green,blue;QString connector;bool dark() const {return red.size()>1 && black(red) && black(green) && black(blue);}};
// Its own connection, which a calibration lasts for.
class Mutter {
public:
    const QString name="flux-gnome-"+QUuid::createUuid().toString(QUuid::Id128);
    QDBusConnection bus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,name);
    ~Mutter() {QDBusConnection::disconnectFromBus(name);}
    QDBusMessage call(const char *service,const QString &path,const char *interface,const char *method,const QVariantList &arguments={}) {
        auto message=QDBusMessage::createMethodCall(service,path,interface,method);
        message.setArguments(arguments);
        return bus.call(message,QDBus::Block,3000);
    }
    static bool fine(const QDBusMessage &m) {return m.type()==QDBusMessage::ReplyMessage;}
    // How long the table of this monitor is, also if it has none yet. Zero if nobody can tell.
    int size(const Crtc &c) {
        if (c.red.size()>1) return int(c.red.size());
        auto &known=sizes[c.connector];
        if (known) return known;
        const auto start=call(color,colorAt,color,"CalibrateMonitor",{c.connector});
        const auto path=start.arguments().value(0).value<QDBusObjectPath>().path();
        if (!fine(start) || path.isEmpty()) return 0;
        const auto size=call(color,path,"org.freedesktop.DBus.Properties","Get",{QString(session),QString("GammaLutSize")}).arguments().value(0).value<QDBusVariant>().variant().toUInt();
        call(color,path,session,"Stop");
        return known=size>1 && size<=65536?int(size):0;
    }
    QHash<QString,int> sizes;
    // Everything that puts a picture on a monitor in front of people, and its table.
    // Nothing if it does not answer.
    std::optional<QList<Crtc>> crtcs(quint32 *serial) {
        const auto answer=call(config,configAt,config,"GetResources");
        if (!fine(answer) || !answer.signature().startsWith("ua(uxiiiiiuaua{sv})a(uxiausauaua{sv})")) return {};
        *serial=answer.arguments().value(0).toUInt();
        QList<Crtc> list;
        const auto all=answer.arguments().value(1).value<QDBusArgument>();
        all.beginArray();
        while (!all.atEnd()) {
            uint id=0,transform=0;qlonglong system=0;int x=0,y=0,w=0,h=0,mode=-1;QList<uint> transforms;QVariantMap more;
            all.beginStructure();
            all>>id>>system>>x>>y>>w>>h>>mode>>transform>>transforms>>more;
            all.endStructure();
            if (mode>=0) {Crtc c;c.id=id;list.append(c);}
        }
        all.endArray();
        const auto sockets=answer.arguments().value(2).value<QDBusArgument>();
        sockets.beginArray();
        while (!sockets.atEnd()) {
            uint id=0;qlonglong system=0;int crtc=-1;QList<uint> possible,modes,clones;QString name;QVariantMap more;
            sockets.beginStructure();
            sockets>>id>>system>>crtc>>possible>>name>>modes>>clones>>more;
            sockets.endStructure();
            if (crtc<0) continue;
            for (auto &c:list) if (int(c.id)==crtc) c.connector=name;
            if (more.value("vendor").toString()==made) list.removeIf([crtc](const Crtc &c){return int(c.id)==crtc;});
        }
        sockets.endArray();
        for (auto &c:list) {
            const auto table=call(config,configAt,config,"GetCrtcGamma",{*serial,c.id});
            if (!fine(table) || table.arguments().size()!=3) return {};
            c.red=qdbus_cast<Table>(table.arguments()[0]);c.green=qdbus_cast<Table>(table.arguments()[1]);c.blue=qdbus_cast<Table>(table.arguments()[2]);
        }
        return list;
    }
    bool write(quint32 serial,const Crtc &c) {
        return fine(call(config,configAt,config,"SetCrtcGamma",{serial,c.id,QVariant::fromValue(c.red),QVariant::fromValue(c.green),QVariant::fromValue(c.blue)}));
    }
    // Light for every monitor that is on and dark, also for one that nobody wrote
    // down. False if it has to be tried again.
    bool putBack(const QHash<uint,Crtc> &was) {
        quint32 serial=0;
        const auto now=crtcs(&serial);
        if (!now) return false;
        bool all=true;
        for (const auto &c:*now) if (c.dark()) { // Otherwise somebody has set it since.
            const auto size=c.red.size();
            auto old=was.value(c.id);
            if (old.red.size()!=size || old.green.size()!=size || old.blue.size()!=size) old={c.id,straight(int(size)),straight(int(size)),straight(int(size)),{}};
            all&=write(serial,old);
        }
        return all;
    }
};
}
// What the compositor says meanwhile.
class GnomeEar final : public QObject {
    Q_OBJECT
public:
    bool changed=false,warmer=false;
public slots:
    void news() {changed=true;}
    void colors() {warmer=true;}
};
namespace {
class GnomeShade final : public Shade {
    enum State {Dark,Late,Bright};
    Mutter m;
    GnomeEar ear;
    QHash<uint,Crtc> was;
    QHash<QString,qint64> late; // What is not dark yet, and since when.
    QList<qint64> undone;       // When something else made it bright.
    bool told=false;
    qint64 looked=0,quick=0,moved=0;
    // A monitor that comes on can be darkened once other parts of the desktop know
    // it, a moment later. That is no reason to give up on it, or on the others.
    State cover(QString *why) {
        const auto now=micros();
        const auto wait=[&](const QString &what,const QString &problem){
            auto &since=late[what];
            if (!since) since=now;
            if (why) *why=problem;
            return now-since<3000000?Late:Bright;
        };
        State all=Dark;
        bool fought=false;
        quint32 serial=0;
        const auto on=m.crtcs(&serial);
        if (!on) return wait({},"GNOME does not tell its monitors.");
        // It sets the tables before it says that a monitor came or went.
        QCoreApplication::sendPostedEvents(&ear);
        if (std::exchange(ear.changed,false)) quick=moved=now;
        // Without a monitor there is nothing to darken.
        for (const auto &gone:late.keys()) if (std::none_of(on->begin(),on->end(),[&](const Crtc &c){return c.connector==gone;})) late.remove(gone);
        for (const auto &c:*on) {
            const int size=m.size(c);
            if (!size) {all=qMax(all,wait(c.connector,"GNOME does not hand out the colors of "+c.connector+", or its graphics driver has none."));continue;}
            if (!was.contains(c.id)) {
                // It cannot have been dark before, whatever the driver says.
                auto first=c;
                if (c.dark() || c.red.size()<2) first.red=first.green=first.blue=straight(size);
                was.insert(c.id,first);
            } else if (c.dark()) {late.remove(c.connector);continue;}
            else fought=true;
            const Table none(size,0);
            if (m.write(serial,{c.id,none,none,none,c.connector})) late.remove(c.connector);
            else all=qMax(all,wait(c.connector,"GNOME did not take a dark color table for "+c.connector+"."));
        }
        // It sets them again itself when a monitor comes or goes, and now and then
        // for the night. Whoever keeps doing it wins.
        if (fought && now-moved>2000000) undone.append(now);
        undone.removeIf([now](qint64 at){return now-at>60000000;});
        if (undone.size()<3) return all;
        if (why) *why="something keeps setting the colors of the monitors.";
        return Bright;
    }
public:
    ~GnomeShade() override {lift();}
    // Mutter refuses while its monitors change, as they do when a screen that the
    // viewer added goes at the same time.
    bool lift() override {
        if (was.isEmpty()) return true;
        const auto end=micros()+3000000;
        while (!m.putBack(was)) {if (micros()>end) return false;::usleep(100000);}
        was.clear();
        return true;
    }
    static bool possible(QString *why) {
        Mutter one;
        quint32 serial=0;
        const auto on=one.crtcs(&serial);
        if (!on) return false; // It is not GNOME.
        // Some drivers have no table. Once is enough for the same monitors.
        static std::mutex guard;
        static std::optional<QStringList> asked;
        QStringList names;
        for (const auto &c:*on) names.append(c.connector);
        std::lock_guard lock(guard);
        if (asked==names || std::all_of(on->begin(),on->end(),[&](const Crtc &c){return one.size(c)>1;})) {asked=names;return true;}
        if (why) *why="GNOME cannot darken a monitor here. Its graphics driver has no color tables, or this version does not hand them out.";
        return false;
    }
    QJsonObject before() override {
        QJsonArray tables;
        quint32 serial=0;
        if (const auto now=m.crtcs(&serial)) for (const auto &c:*now) if (c.red.size()>1 && !c.dark())
            tables.append(QJsonObject{{"crtc",double(c.id)},{"red",QString::fromLatin1(packed(c.red))},{"green",QString::fromLatin1(packed(c.green))},{"blue",QString::fromLatin1(packed(c.blue))}});
        return {{"kind","gnome"},{"tables",tables}};
    }
    bool begin(QString *why) override {
        if (!m.bus.isConnected()) {if (why) *why="the session bus does not answer.";return false;}
        m.bus.connect(config,configAt,config,"MonitorsChanged",&ear,SLOT(news()));
        // Mutter sets the tables again when this changes at dusk and dawn.
        m.bus.connect("org.gnome.SettingsDaemon.Color","/org/gnome/SettingsDaemon/Color","org.freedesktop.DBus.Properties","PropertiesChanged",&ear,SLOT(colors()));
        auto state=cover(why);
        for (int i=0;i<30 && state==Late;++i) {::usleep(100000);state=cover(why);}
        return state==Dark;
    }
    bool step() override {
        QCoreApplication::sendPostedEvents(&ear);
        const auto now=micros();
        if (std::exchange(ear.changed,false)) quick=moved=now;
        if (std::exchange(ear.warmer,false)) quick=now;
        if (now-looked<(quick && now-quick<1500000?0:late.isEmpty()?300000:100000)) return true;
        looked=now;
        QString why;
        if (cover(&why)!=Bright) return true;
        if (!std::exchange(told,true)) qCWarning(lcInput).noquote()<<"A display does not stay dark:"<<why;
        return false;
    }
    void peek(bool) override {} // Nothing here can hide the whole screen meanwhile.
};
// A message of the desktop. It is what people here see before it gets dark, or
// for as long as only the keyboard and mouse are blocked.
class NoteSign final : public Sign {
    const QString who;
    QDBusConnection bus=QDBusConnection::sessionBus();
    uint id=0;
    int seconds=-1;
    static constexpr auto notes="org.freedesktop.Notifications",notesAt="/org/freedesktop/Notifications";
public:
    explicit NoteSign(QString name):who(std::move(name)) {}
    ~NoteSign() override {hide();}
    bool show(bool everything,int countdown) override {
        if (std::exchange(seconds,countdown)==countdown) return false;
        const auto lines=coverLines(who,everything,countdown);
        auto call=QDBusMessage::createMethodCall(notes,notesAt,notes,"Notify");
        // Urgent, so that it is there at once and stays, also over a full screen.
        call.setArguments({QString::fromUtf8(brand::name),id,QString(),lines.value(0),lines.value(1),QStringList(),QVariantMap{{"urgency",QVariant::fromValue(uchar(2))},{"transient",true}},0});
        const auto answer=bus.call(call,QDBus::Block,1500);
        if (Mutter::fine(answer)) id=answer.arguments().value(0).toUInt();
        return false;
    }
    void hide() override {
        if (!id) return;
        auto call=QDBusMessage::createMethodCall(notes,notesAt,notes,"CloseNotification");
        call.setArguments({std::exchange(id,0)});
        bus.call(call,QDBus::Block,1500);
        seconds=-1;
    }
};
}
bool gnomeShadePossible(QString *why) {return GnomeShade::possible(why);}
std::unique_ptr<Shade> gnomeShade() {return std::make_unique<GnomeShade>();}
std::unique_ptr<Sign> noteSign(const QString &who) {return std::make_unique<NoteSign>(who);}
bool gnomePutBack(const QJsonObject &before) {
    Mutter m;
    QHash<uint,Crtc> was;
    for (const auto &v:before.value("tables").toArray()) {
        const auto o=v.toObject();
        const auto id=quint32(o.value("crtc").toDouble());
        was.insert(id,{id,unpacked(o.value("red")),unpacked(o.value("green")),unpacked(o.value("blue"))});
    }
    return m.putBack(was);
}
}
#include "gnomecover.moc"
