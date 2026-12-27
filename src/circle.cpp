#include "circle.h"
#include "guard.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "marks.h"
#include "places.h"
#include "relays.h"
#include "wake.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <QtEndian>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

extern "C" {
void *fx_circle_open(const uint8_t *seed,quint16 port,int options,size_t user,void (*heard)(size_t,const uint8_t *,int,const uint8_t *,size_t));
int fx_circle_tell(const void *,const uint8_t *list,size_t size,const uint8_t *text,size_t length,int open,int now);
quint16 fx_circle_port(const void *);
void fx_circle_close(void *);
}
namespace flux {
namespace {
enum Heard {Known=1,Stranger=0,TurnedAway=-1,Silent=-2};
constexpr int mostDevices=16,mostEver=64,mostComputers=200,mostMarks=2000,mostCard=128<<10,mostText=4<<20;
constexpr qint64 minute=60*1000;
constexpr char kind[]="FXC1";
const uint8_t *bytes(const QByteArray &data) {return reinterpret_cast<const uint8_t *>(data.constData());}
QByteArray random(int size) {
    QByteArray data(size,0);
    if (RAND_bytes(reinterpret_cast<uchar *>(data.data()),size)!=1) data.clear();
    return data;
}
QString hex(const QByteArray &key) {return QString::fromLatin1(key.toHex());}
QByteArray key(const QString &hex) {
    const auto data=QByteArray::fromHex(hex.toLatin1());
    return data.size()==32 && hex.size()==64?data:QByteArray();
}
constexpr auto url=QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals;
QString packed(const QByteArray &data) {return QString::fromLatin1(data.toBase64(url));}
QByteArray unpacked(const QString &text,int most) {
    if (text.size()>most*2) return {};
    const auto data=QByteArray::fromBase64Encoding(text.toLatin1(),url|QByteArray::AbortOnBase64DecodingErrors);
    return data && (*data).size()<=most?*data:QByteArray();
}
int system() {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return 4;
#elif defined(Q_OS_WIN)
    return 1;
#elif defined(Q_OS_MACOS)
    return 2;
#else
    return 3;
#endif
}
// A time, or the number of a card.
qint64 count(const QJsonValue &v) {
    const double d=v.toDouble();
    return d>0 && d<9e15?qint64(d):0;
}
// The devices sign with the keys that they are known by. What comes first says
// what for, so nothing that is signed with them elsewhere can be used here.
constexpr char myself[]="fluxdesk-devices: what I say about myself, 1",isOut[]="fluxdesk-devices: this one is out, 1";
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Digest=std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>;
QByteArray purpose(const char *what,const QByteArray &text) {return QByteArray(what,qsizetype(qstrlen(what))+1)+text;}
QByteArray sealOf(const QByteArray &secret,const char *what,const QByteArray &said) {
    if (secret.size()!=32) return {};
    const Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,bytes(secret),32),EVP_PKEY_free);
    const Digest digest(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    const auto text=purpose(what,said);
    QByteArray seal(64,0);
    size_t size=64;
    return key && digest && EVP_DigestSignInit(digest.get(),nullptr,nullptr,nullptr,key.get())==1 &&
        EVP_DigestSign(digest.get(),reinterpret_cast<uchar *>(seal.data()),&size,bytes(text),size_t(text.size()))==1 && size==64?seal:QByteArray();
}
bool sealFits(const QByteArray &who,const char *what,const QByteArray &said,const QByteArray &seal) {
    if (who.size()!=32 || seal.size()!=64) return false;
    const Key key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,nullptr,bytes(who),32),EVP_PKEY_free);
    const Digest digest(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    const auto text=purpose(what,said);
    return key && digest && EVP_DigestVerifyInit(digest.get(),nullptr,nullptr,nullptr,key.get())==1 &&
        EVP_DigestVerify(digest.get(),bytes(seal),64,bytes(text),size_t(text.size()))==1;
}
// Pairs of a computer and a key, or of a device and the computers it can reach now.
QJsonObject pairs(const QJsonValue &v) {
    QJsonObject fine;
    const auto o=v.toObject();
    for (auto it=o.begin();it!=o.end() && fine.size()<mostComputers;++it) {
        if (key(it.key()).isEmpty()) continue;
        if (it->isString()) {if (!key(it->toString()).isEmpty()) fine[it.key()]=*it;continue;}
        QJsonArray list;
        for (const auto &k:it->toArray()) if (!key(k.toString()).isEmpty() && list.size()<mostComputers) list.append(k);
        if (!list.isEmpty()) fine[it.key()]=list;
    }
    return fine;
}
bool routesFit(const QByteArray &routes) {return routes.size()%Places::routeSize==0 && routes.size()<=Places::routeSize*Places::mostRoutes;}
// How a computer is told, and read. It is only a hint where to find it.
QJsonObject written(const Saved::Device &d) {
    QJsonObject o{{"key",hex(d.key)},{"name",d.name},{"local",d.local}};
    if (d.control) o["control"]=true;
    if (!d.routes.isEmpty()) o["routes"]=packed(d.routes);
    if (!d.place.isEmpty()) o["place"]=d.place;
    if (d.system) o["system"]=d.system;
    if (!d.cards.isEmpty()) o["cards"]=packed(d.cards);
    return o;
}
std::optional<Saved::Device> read(const QJsonObject &o) {
    Saved::Device d;
    d.key=key(o["key"].toString());
    if (d.key.isEmpty() || o["name"].toString().trimmed().isEmpty()) return {};
    d.name=Saved::cleaned(o["name"].toString());
    d.local=o["local"].toBool(true);d.control=o["control"].toBool();
    d.routes=unpacked(o["routes"].toString(),24);
    if (d.routes.size()%Places::toldSize) d.routes.clear();
    if (const auto place=Places::typed(o["place"].toString().left(300))) d.place=place->text();
    d.system=qBound(0,o["system"].toInt(),3);
    d.cards=unpacked(o["cards"].toString(),64);
    if (!Wake::unpack(d.cards)) d.cards.clear();
    return d;
}
}
// Calls come from a thread of the transport, also while this object goes away.
struct Circle::Ear {
    QMutex lock;
    Circle *to=nullptr;
    static void hear(size_t user,const uint8_t *from,int what,const uint8_t *text,size_t size) {
        auto *ear=reinterpret_cast<Ear *>(user);
        const QMutexLocker held(&ear->lock);
        if (!ear->to) return;
        const QByteArray who(reinterpret_cast<const char *>(from),32),said(reinterpret_cast<const char *>(text),qsizetype(size));
        QMetaObject::invokeMethod(ear->to,[to=ear->to,ear,who,what,said]{if (to->ear==ear) to->heard(who,what,said);},Qt::QueuedConnection);
    }
};
Circle::Circle(QObject *parent):QObject(parent) {
    clock.start();soon.setSingleShot(true);
    connect(&soon,&QTimer::timeout,this,[this]{
        if (refresh()) owed=true;
        store();tell(std::exchange(owed,false) || pack()!=told);
    });
    // This device can have moved to another network.
    round.setInterval(10*60*1000);
    connect(&round,&QTimer::timeout,this,[this]{if (refresh()) {store();tell(true);}});
    load();
}
Circle::~Circle() {
    close();
    OPENSSL_cleanse(secret.data(),size_t(secret.size()));
}
QString Circle::path(const char *what) const {return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(home+'/'+what);}
Circle::Member *Circle::member(const QByteArray &key) {
    for (auto &m:members) if (m.key==key) return &m;
    return nullptr;
}
QList<Circle::Member> Circle::others() const {
    QList<Member> list;
    for (const auto &m:members) if (m.key!=me) list.append(m);
    return list;
}
QList<Circle::Member> Circle::through(const QByteArray &key) const {
    QList<Member> list;
    for (const auto &m:members) if (m.key!=me && m.trail.contains(key)) list.append(m);
    return list;
}
// ---------------------------------------------------------------- kept here
void Circle::load() {
    const auto seed=Saved::kept(home+"/key");
    if (seed.size()!=32) return;
    me=Saved::publicKey(seed);secret=seed;
    QFile file(path("list"));
    if (!file.open(QIODevice::ReadOnly) || file.size()>2*mostText) return;
    const auto o=QJsonDocument::fromJson(file.readAll()).object();
    for (const auto &v:o["members"].toArray()) {
        const auto d=v.toObject();
        Member m;Card card;
        const auto who=key(d["key"].toString());
        if (who.isEmpty() || member(who)) continue;
        // One that was let in and has not said anything yet has none.
        if (open(d["card"].toString().toUtf8(),unpacked(d["seal"].toString(),64),&m,&card) && m.key==who) cards[who]=card;
        else if (who==me) continue;
        else {m={who};m.name=Saved::cleaned(d["name"].toString());m.system=qBound(0,d["system"].toInt(),9);}
        m.met=count(d["met"]);m.seen=count(d["seen"]);
        for (const auto &t:d["trail"].toArray()) if (const auto k=key(t.toString());!k.isEmpty()) m.trail.append(k);
        members.append(m);
    }
    const auto out=o["gone"].toObject();
    for (auto it=out.begin();it!=out.end();++it) if (const auto k=key(it.key());!k.isEmpty()) {
        const auto g=it->toObject();
        gone[k]={count(g["at"]),key(g["by"].toString()),unpacked(g["seal"].toString(),64),g["known"].toBool()};
    }
    refused=pairs(o["refused"]);
    for (const auto &v:o["claimed"].toArray()) claimed.insert(key(v.toString()));
    // What it said last, so that a new start alone is no news.
    if (cards.contains(me)) {
        auto said=QJsonDocument::fromJson(cards[me].text).object();
        said.remove("number");saying=QJsonDocument(said).toJson(QJsonDocument::Compact);
    }
}
void Circle::store() {
    if (me.isEmpty() || leaving) return;
    QJsonArray people;
    for (const auto &m:members) {
        const auto card=cards.value(m.key);
        QJsonObject o{{"key",hex(m.key)},{"name",m.name},{"system",m.system},{"met",double(m.met)},{"seen",double(m.seen)}};
        if (!card.text.isEmpty()) {o["card"]=QString::fromUtf8(card.text);o["seal"]=packed(card.seal);}
        QJsonArray trail;for (const auto &t:m.trail) trail.append(hex(t));
        if (!trail.isEmpty()) o["trail"]=trail;
        people.append(o);
    }
    const auto out=everyGone(true);
    QStringList got;for (const auto &k:claimed) got.append(hex(k));
    got.sort();
    const auto text=QJsonDocument(QJsonObject{{"v",1},{"members",people},{"gone",out},{"claimed",QJsonArray::fromStringList(got)},{"refused",refused}}).toJson(QJsonDocument::Compact);
    if (text==stored) return;
    QSaveFile file(path("list"));
    if (!QDir().mkpath(QFileInfo(file.fileName()).path()) || !file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner|QFile::WriteOwner) ||
        file.write(text)!=text.size() || !file.commit())
        qCWarning(lcAccess).noquote()<<"Could not write what is known about your other devices to"<<file.fileName()+":"<<file.errorString();
    else stored=text;
}
void Circle::drop() {
    Saved::keep(home+"/key",{});
    if (const auto list=path("list");QFile::exists(list)) QFile::remove(list);
}
void Circle::forget() {
    close();drop();
    OPENSSL_cleanse(secret.data(),size_t(secret.size()));
    stored.clear();saying.clear();me.clear();secret.clear();members.clear();cards.clear();gone.clear();token.clear();asked.reset();host.reset();told.clear();toldTo.clear();claimed.clear();wished.clear();denied.clear();away.clear();refused={};
    leaving=wantsInvite=owed=farewell=false;
}
// ---------------------------------------------------------- what they say
QJsonArray Circle::mine() const {
    QJsonArray list;
    // All of it has to fit into a card, with the keys for those of the others.
    int room=mostCard-(40<<10);
    for (const auto &d:computers?computers():Saved::devices(false)) if (d.key.size()==32 && !d.until && list.size()<mostComputers) {
        const auto o=written(d);
        room-=int(QJsonDocument(o).toJson(QJsonDocument::Compact).size())+1;
        if (room<0) break;
        list.append(o);
    }
    return list;
}
bool Circle::refresh() {
    if (me.isEmpty() || leaving) return false;
    if (!member(me)) members.append(Member{me});
    auto *own=member(me);
    if (const quint16 port=circle?fx_circle_port(circle):0) {
        QByteArray routes;
        for (const auto &a:Places::adapters()) if (Places::direct(a.ip)) Places::add(routes,Places::route(a.ip,port));
        if (loopback) routes=Places::route(QHostAddress(QHostAddress::LocalHost),port);
        own->routes=routes;
    }
    own->name=Saved::ownName();own->system=system();
    auto &card=cards[me];
    card.computers=mine();card.wants=wants();
    QJsonObject o{{"key",hex(me)},{"name",own->name},{"system",own->system},{"computers",card.computers}};
    if (!own->routes.isEmpty()) o["routes"]=packed(own->routes);
    if (!card.wants.isEmpty()) o["wants"]=card.wants;
    if (!card.brought.isEmpty()) o["brought"]=card.brought;
    if (!card.let.isEmpty()) o["let"]=card.let;
    const auto now=QJsonDocument(o).toJson(QJsonDocument::Compact);
    if (now==saying && !card.seal.isEmpty()) return false;
    // Always more than before, also when the clock went back.
    card.number=qMax(QDateTime::currentMSecsSinceEpoch(),card.number+1);
    o["number"]=double(card.number);
    card.text=QJsonDocument(o).toJson(QJsonDocument::Compact);card.seal=sealOf(secret,myself,card.text);
    saying=now;
    return true;
}
// The key this device would use at each computer that it can't reach yet. Such
// a key is public, and good for that computer only.
QJsonObject Circle::wants() const {
    QJsonObject wish;
    const auto root=keyFor?QByteArray():Saved::seed(Saved::Identity::Viewer,true);
    for (const auto &d:elsewhere()) if (wish.size()<100) {
        const auto k=keyFor?keyFor(d.key):Saved::publicKey(Saved::viewerSecret(root,d.key));
        if (k.size()==32) wish[hex(d.key)]=hex(k);
    }
    return wish;
}
QList<std::pair<QByteArray,QString>> Circle::wanting(const QByteArray &computer) const {
    QList<std::pair<QByteArray,QString>> list;
    if (!allowed || computer.isEmpty()) return list;
    const QJsonValue there=hex(computer);
    // One that someone there took out could ask again with another key.
    const auto done=[&](const Member &m){
        return refused[hex(m.key)].toArray().contains(there) ||
            std::any_of(cards.begin(),cards.end(),[&](const Card &c){return c.brought[hex(m.key)].toArray().contains(there);});
    };
    for (const auto &m:others()) if (const auto k=key(cards.value(m.key).wants[hex(computer)].toString());!k.isEmpty() && !done(m)) {
        list.append({k,m.name});
        if (wished.size()>1000) wished.clear();
        wished[k]=m.key;
    }
    return list;
}
void Circle::letIn(const QByteArray &computer,const QByteArray &which,bool in) {
    // The answer is about the device that was asked for, whatever key its card names by now.
    const auto whose=wished.value(which);
    for (const auto &m:others()) if (whose.isEmpty()?key(cards.value(m.key).wants[hex(computer)].toString())==which:m.key==whose) {
        if (!in) {
            auto no=refused[hex(m.key)].toArray();
            if (no.contains(hex(computer))) return;
            no.append(hex(computer));refused[hex(m.key)]=no;
            return store();
        }
        auto &brought=cards[me].brought;
        auto known=brought[hex(m.key)].toArray();
        if (known.contains(hex(computer))) return;
        known.append(hex(computer));brought[hex(m.key)]=known;
        qCInfo(lcAccess).noquote()<<"Brought"<<m.name<<"to computer"<<Log::fingerprint(computer)+".";
        if (refresh()) owed=true;
        store();share();
        return;
    }
}
bool Circle::claim() {
    bool news=false;
    // It has to be one that this device wanted to reach. And one with the name of a computer here would take its place
    // in the list, so that takes a person.
    const auto wanted=cards.value(me).wants;
    QSet<QString> names;
    for (const auto &d:computers?computers():Saved::devices(false)) names<<d.name.toCaseFolded()<<Saved::nameOf(d).toCaseFolded();
    for (const auto &m:others()) {
        const auto list=cards.value(m.key);
        for (const auto &v:list.brought[hex(me)].toArray()) {
            const auto computer=key(v.toString());
            if (claimed.contains(computer) || !wanted.contains(hex(computer))) continue;
            for (const auto &c:list.computers) if (auto d=read(c.toObject());d && d->key==computer) {
                if (names.contains(d->name.toCaseFolded())) break;
                claimed.insert(computer);
                if (!(keep?keep(*d):Saved::save(*d,false))) break;
                names<<d->name.toCaseFolded();
                qCInfo(lcAccess).noquote()<<m.name<<"brought this device to"<<d->name+".";
                emit broughtTo(d->name,m.name);
                news=true;break;
            }
        }
    }
    return news;
}
QSet<QByteArray> Circle::about() const {
    QSet<QByteArray> ids;
    for (const auto &d:computers?computers():Saved::devices(false)) if (d.key.size()==32) ids.insert(Mark::id(d.key));
    for (const auto &card:cards) for (const auto &c:card.computers) if (const auto k=key(c.toObject()["key"].toString());!k.isEmpty()) ids.insert(Mark::id(k));
    return ids;
}
QByteArray Circle::pack(bool brief) const {
    QJsonArray devices;
    for (const auto &m:members) if (!brief || m.key==me) if (const auto card=cards.value(m.key);!card.seal.isEmpty() && !gone.contains(m.key)) {
        QJsonObject o{{"key",hex(m.key)},{"card",QString::fromUtf8(card.text)},{"seal",packed(card.seal)}};
        QJsonArray trail;for (const auto &t:m.trail) trail.append(hex(t));
        if (!trail.isEmpty()) o["trail"]=trail;
        devices.append(o);
    }
    QJsonObject marks;
    const auto known=Mark::all();
    const auto ids=brief?QSet<QByteArray>():about();
    for (auto it=known.begin();it!=known.end() && marks.size()<mostMarks;++it) if (ids.contains(it.key())) {
        QJsonArray when;for (const auto at:it->when) when.append(double(at));
        QJsonObject o{{"when",when}};
        if (!it->name.isEmpty()) o["name"]=it->name;
        if (!it->group.isEmpty()) o["group"]=it->group;
        if (!it->tags.isEmpty()) o["tags"]=QJsonArray::fromStringList(it->tags);
        if (it->favorite) o["favorite"]=true;
        marks[QString::fromLatin1(it.key())]=o;
    }
    return kind+QJsonDocument(QJsonObject{{"v",1},{"devices",devices},{"gone",everyGone()},{"marks",marks}}).toJson(QJsonDocument::Compact);
}
bool Circle::open(const QByteArray &text,const QByteArray &seal,Member *who,Card *card) {
    if (text.size()>mostCard) return false;
    const auto o=QJsonDocument::fromJson(text).object();
    Member m;Card c{text,seal};
    m.key=key(o["key"].toString());c.number=count(o["number"]);
    if (!c.number || o["name"].toString().trimmed().isEmpty() || !sealFits(m.key,myself,text,seal)) return false;
    m.name=Saved::cleaned(o["name"].toString());m.system=qBound(0,o["system"].toInt(),9);
    m.routes=unpacked(o["routes"].toString(),Places::routeSize*Places::mostRoutes);
    if (!routesFit(m.routes)) m.routes.clear();
    for (const auto &v:o["computers"].toArray()) if (const auto d=read(v.toObject());d && c.computers.size()<mostComputers) c.computers.append(written(*d));
    c.wants=pairs(o["wants"]);c.brought=pairs(o["brought"]);
    for (const auto &v:o["let"].toArray()) if (!key(v.toString()).isEmpty() && c.let.size()<mostEver) c.let.append(v);
    *who=m;*card=c;
    return true;
}
QJsonObject Circle::everyGone(bool here) const {
    QJsonObject out;
    for (auto it=gone.begin();it!=gone.end();++it) {
        QJsonObject o{{"at",double(it->at)},{"by",hex(it->by)},{"seal",packed(it->seal)}};
        if (here && it->known) o["known"]=true;
        out[hex(it.key())]=o;
    }
    return out;
}
void Circle::note(const QByteArray &who,const Gone &since) {
    const bool known=member(who) || gone.value(who).known;
    gone[who]=since;gone[who].known=known;
    // What it said about devices that nobody here ever saw only takes the room of others.
    if (since.by!=who) gone.removeIf([&](const std::pair<const QByteArray &,Gone &> &g){return g.second.by==who && !g.second.known && g.first!=who;});
    // One of them can bring devices and let them go again without an end. Those that left by themselves make room first.
    while (gone.size()>8*mostEver) {
        auto least=gone.end();
        const auto order=[](const auto &it){return std::pair(it->by!=it.key(),it->at);};
        for (auto it=gone.begin();it!=gone.end();++it) if (it.key()!=who && (least==gone.end() || order(it)<order(least))) least=it;
        gone.erase(least);
    }
    refused.remove(hex(who));
}
// Whatever came through it since then may be made up. A few minutes more, as
// clocks differ, and as someone who has a device can be quicker than its owner.
// One that leaves by itself takes nobody along, and the one that decided this
// stays: a new device often takes out the one that let it in.
QList<Circle::Member> Circle::strike(const QByteArray &who,const Gone &since) {
    QList<Member> all;
    const auto from=since.by==who?since.at:since.at-10*minute;
    note(who,since);
    members.removeIf([&](const Member &m){
        if (m.key==me || (m.key!=who && (m.key==since.by || m.seen<from || !m.trail.contains(who)))) return false;
        if (m.key!=who) qCInfo(lcAccess).noquote()<<m.name<<"goes too, as it came through a device that was taken out.";
        all.append(m);cards.remove(m.key);denied.remove(m.key);
        return true;
    });
    return all;
}
bool Circle::merge(const QByteArray &text,const QByteArray &from,bool first) {
    if (text.size()<12 || text.size()>mostText+8 || text.mid(8,4)!=kind) return false;
    const auto o=QJsonDocument::fromJson(text.mid(12)).object();
    if (o["v"].toInt()!=1) return false;
    // Its times are read by the clock here. A clock that is far ahead must not win for years.
    const auto now=QDateTime::currentMSecsSinceEpoch();
    const auto there=qint64(qMin(qFromBigEndian<quint64>(text.constData()),quint64(9e15)));
    const bool agree=qAbs(now-there)<=2*minute;
    const auto time=[&](const QJsonValue &v){const auto at=count(v);return at?qBound(qint64(1),at+(agree?0:now-there),now):0;};
    bool people=false,list=false;
    const auto out=o["gone"].toObject();
    // Whoever takes one out signs that. Out is out for good, so it does not matter when that was.
    int checks=2*mostEver;
    const auto signedBy=[&](const QByteArray &by,const QByteArray &who,const QJsonObject &said){return checks-->0 && sealFits(by,isOut,who,unpacked(said["seal"].toString(),64));};
    if (const auto it=out.constFind(hex(me));it!=out.constEnd() && signedBy(key(it->toObject()["by"].toString()),me,it->toObject())) {
        qCInfo(lcAccess)<<"Another device took this one out of the common list.";
        forget();
        emit removed();emit devicesChanged();emit listChanged();
        return true;
    }
    // Whoever has a lost device could take the others out with it, so nobody goes unnoticed.
    QList<std::pair<Member,QString>> left; // And who took them out.
    const auto nameOf=[&](const QByteArray &k){const auto *m=member(k);return m?m->name:QString();};
    for (auto it=out.begin();it!=out.end();++it) {
        const auto who=key(it.key());
        const auto said=it->toObject();
        const auto by=key(said["by"].toString());
        if (who.isEmpty() || who==me || by.isEmpty()) continue;
        auto at=time(said["at"]);
        if (!at) at=now;
        // It may have left by itself to hide that someone had taken it out before. There is always room for one that belongs to those here.
        if (const auto known=gone.constFind(who);known==gone.constEnd()?gone.size()>=mostEver && !member(who):by==who || at>=known->at-minute) continue;
        if (!signedBy(by,who,said)) continue;
        const auto name=by==who?QString():by==me || nameOf(by).isEmpty()?nameOf(from):nameOf(by);
        for (const auto &m:strike(who,{at,by,unpacked(said["seal"].toString(),64)})) left.append({m,name});
        people=list=true;
    }
    QList<QByteArray> fresh; // New ones.
    bool introduce=false;
    // One that just left has nothing more to say.
    const bool heeded=!gone.contains(from);
    if (heeded) for (const auto &v:o["devices"].toArray()) {
        const auto d=v.toObject();
        const auto said=d["card"].toString().toUtf8();
        if (const auto known=cards.constFind(key(d["key"].toString()));known!=cards.constEnd() && known->text==said) continue;
        Member next;Card card;
        if (!open(said,unpacked(d["seal"].toString(),64),&next,&card) || gone.contains(next.key)) continue;
        if (next.key==me) {
            // Only this device can have signed that, so what it keeps here is older. It goes on from there.
            if (auto &own=cards[me];card.number>own.number) {own.number=card.number;saying.clear();share();}
            continue;
        }
        if (auto *m=member(next.key)) {
            if (card.number<=cards.value(m->key).number) continue;
            m->name=next.name;m->system=next.system;m->routes=next.routes;
        } else {
            if (others().size()>=mostDevices || now-away.value(next.key)<60*minute) continue;
            next.seen=now;
            if (next.key!=from) {
                const auto add=[&](const QByteArray &k){if (!next.trail.contains(k) && next.trail.size()<mostEver) next.trail.append(k);};
                bool sound=true;
                // Those that come with the first list were there before this device, so they did not come through the one that lets it in.
                if (!first) add(from);
                if (const auto *teller=member(from)) for (const auto &t:teller->trail) if (!gone.contains(t)) add(t);
                for (const auto &t:d["trail"].toArray()) {
                    const auto k=key(t.toString());
                    // The one that tells this knows that it is gone and kept what came through it before, so it answers for that.
                    if (k.isEmpty() || out.contains(hex(k))) break;
                    if (gone.contains(k)) {sound=false;break;}
                    add(k);
                }
                if (!sound) continue;
            }
            members.append(next);
            if (!first) fresh.append(next.key);
        }
        // The others do not listen to one that they have not heard of, so they hear of it from here.
        introduce|=!first && cards.value(next.key).seal.isEmpty();
        cards[next.key]=card;people=list=true;
    }
    if (const auto marks=o["marks"].toObject();heeded && !marks.isEmpty()) {
        const auto ids=about();
        int left=mostMarks;
        for (auto it=marks.begin();it!=marks.end() && left-->0;++it) {
            const auto id=it.key().toLatin1();
            if (!ids.contains(id)) continue;
            const auto m=it->toObject();
            Mark mark;
            mark.name=m["name"].toString();mark.group=m["group"].toString();mark.favorite=m["favorite"].toBool();
            for (const auto &t:m["tags"].toArray()) mark.tags.append(t.toString());
            for (int p=0;p<Mark::Parts;++p) mark.when[p]=time(m["when"][p]);
            list|=Mark::take(id,mark);
        }
    }
    // Two clocks that agree are right. Notes from when this one was ahead must not win for years.
    if (agree) Mark::settle(now+2*minute);
    if (list && claim()) list=true;
    // What this device would like to reach depends on the others.
    if (refresh() || introduce) {owed=true;share();}
    store();
    // Without calling everyone again: whoever has the news calls them all.
    tell(false);
    // Someone answers for one that would have gone along, so nothing happened to it.
    left.removeIf([&](const auto &l){return fresh.removeAll(l.first.key)>0;});
    if (people) emit devicesChanged();
    if (list) emit listChanged();
    for (const auto &[m,by]:left) {
        qCInfo(lcAccess).noquote()<<m.name<<"is no longer in the common list of computers."<<(by.isEmpty()?QString("It left."):by+" took it out.");
        emit vanished(m.name,by);
    }
    for (const auto &who:fresh) if (const auto *m=member(who)) {
        // Whoever let it in says so itself. Otherwise it is the one that tells of it.
        const auto *let=member(from);
        for (const auto &l:members) if (l.key!=who && cards.value(l.key).let.contains(hex(who))) let=&l;
        qCInfo(lcAccess).noquote()<<m->name<<"is new in the common list of computers."<<(let?let->name:QString())<<"let it in.";
        emit appeared(m->name,let?let->name:QString());
    }
    return true;
}
QList<Saved::Device> Circle::elsewhere() const {
    QList<Saved::Device> found;
    if (!allowed) return found;
    const auto own=computers?computers():Saved::devices(false);
    // This computer is in the lists of those that visit it.
    QList<QByteArray> self;
    for (bool local:{true,false}) if (const auto seed=Saved::seed(Saved::hostRole(local));seed.size()==32) self.append(Saved::publicKey(seed));
    const auto among=[](const QList<Saved::Device> &list,const Saved::Device &d){
        return std::any_of(list.begin(),list.end(),[&](const Saved::Device &o){return o.key==d.key || !o.name.compare(d.name,Qt::CaseInsensitive);});
    };
    for (const auto &m:others()) for (const auto &c:cards.value(m.key).computers) {
        auto d=read(c.toObject());
        if (!d || self.contains(d->key) || among(own,*d) || among(found,*d)) continue;
        d->via=m.name;
        found.append(*d);
    }
    return found;
}
// ------------------------------------------------------------ the transport
void Circle::update(bool on,RelayAccess how) {
    if (Link::directOnly()) how=RelayAccess::Disabled;
    const bool changed=std::exchange(allowed,on)!=on || std::exchange(relays,how)!=how;
    // Another relay, proxy or kind of address counts from now on, too.
    const bool renew=changed || ways!=Relays::changes() || kinds!=Guard::kinds();
    if (!on || (renew && circle)) close();
    open();
    if (circle) share();
    if (changed) emit listChanged();
}
bool Circle::begin() {
    if (leaving) forget();
    if (!me.isEmpty()) return true;
    const auto seed=random(32);
    if (seed.size()!=32 || !Saved::keep(home+"/key",seed)) return false;
    me=Saved::publicKey(seed);secret=seed;
    return !me.isEmpty();
}
void Circle::open() {
    if (circle || !allowed || me.isEmpty() || (!on() && !wantsInvite && token.isEmpty() && !host && !farewell)) return;
    if (secret.size()!=32) return;
    Link::hear();
    ways=Relays::changes();kinds=Guard::kinds();
    ear=new Ear;ear->to=this;
    circle=fx_circle_open(bytes(secret),Saved::port(me),Link::savedOptions(relays),reinterpret_cast<size_t>(ear),&Ear::hear);
    if (!circle) {delete std::exchange(ear,nullptr);return;}
    told.clear();toldTo.clear();
    refresh();tell(true);round.start();
    // The port is known in a moment, and with it where this device can be called.
    auto *wait=new QTimer(this);wait->setInterval(50);
    connect(wait,&QTimer::timeout,this,[this,wait,of=circle,tries=0]() mutable {
        const bool same=circle==of,there=same && fx_circle_port(circle);
        if (same && !there && ++tries<100) return;
        wait->deleteLater();wait->stop();
        if (!same) return;
        if (refresh()) {store();tell(true);}
        if (std::exchange(wantsInvite,false)) invite();
    });
    wait->start();
}
void Circle::close() {
    round.stop();soon.stop();
    if (!circle) return;
    {const QMutexLocker held(&ear->lock);ear->to=nullptr;}
    // Saying goodbye takes up to a second.
    QThreadPool::globalInstance()->start([old=std::exchange(circle,nullptr),ear=std::exchange(ear,nullptr)]{fx_circle_close(old);delete ear;});
}
void Circle::tell(bool now) {
    if (!circle) return;
    if (now) {
        // News come in bursts, but two devices that never agree must not call each other for ever.
        while (!calls.isEmpty() && clock.elapsed()-calls.first()>minute) calls.removeFirst();
        if (calls.size()>=mostCalls) {now=false;owed=true;soon.start(int(minute/2));}
        else calls.append(clock.elapsed());
    }
    auto text=host?QJsonDocument(QJsonObject{{"join",QString::fromLatin1(host->token.toHex())},{"name",Saved::ownName()},{"system",system()}}).toJson(QJsonDocument::Compact):pack();
    if (text.size()>mostText-8) {
        // Who belongs to it and who is out has to go through in any case.
        qCWarning(lcAccess)<<"The list is too long to keep all of it the same on your other devices.";
        text=pack(true);
    }
    QByteArray to;
    const auto add=[&](const QByteArray &key,const QByteArray &routes){to+=key+char(routes.size()/Places::routeSize)+routes;};
    for (const auto &m:others()) add(m.key,m.routes);
    if (host && !member(host->key)) add(host->key,host->routes);
    const bool waits=host || !token.isEmpty();
    if (!now && text==told && to==toldTo && waits==toldOpen) return;
    if (!fx_circle_tell(circle,bytes(to),size_t(to.size()),bytes(text),size_t(text.size()),waits,now)) {qCWarning(lcAccess)<<"The list for your other devices could not be passed on.";return;}
    told=text;toldTo=to;toldOpen=waits;
}
void Circle::share() {if (circle && !leaving && !(calls.size()>=mostCalls && soon.isActive())) soon.start(1500);}
void Circle::callAll() {
    const auto now=QDateTime::currentMSecsSinceEpoch();
    if (!circle || leaving || host || now-called<20000) return;
    called=now;
    refresh();tell(true);
}
void Circle::heard(const QByteArray &from,int what,const QByteArray &text) {
    if (leaving) return;
    if (what==Stranger) {
        const auto o=QJsonDocument::fromJson(text.mid(8)).object();
        const auto said=QByteArray::fromHex(o["join"].toString().toLatin1());
        if (token.isEmpty() || asked || said.size()!=token.size() || CRYPTO_memcmp(said.constData(),token.constData(),size_t(token.size()))!=0) return;
        Member next;
        next.key=from;next.name=Saved::cleaned(o["name"].toString());next.system=qBound(0,o["system"].toInt(),9);
        asked=next;
        emit asks(from,next.name,next.system);
        return;
    }
    // It gave up before anyone here answered.
    if (what==Silent && asked && asked->key==from) {
        endInvite();emit unasked();
        return;
    }
    if (host && from==host->key) {
        if (what!=Known) {endJoin();emit failed(what==TurnedAway);return;}
        const auto let=*std::exchange(host,std::nullopt);
        members.append(Member{from});
        // It has to say who it is itself.
        if (!merge(text,from,true) || !cards.contains(from)) {
            members.removeIf([&](const Member &m){return m.key==from;});
            forget();emit failed(false);
            return;
        }
        member(from)->met=QDateTime::currentMSecsSinceEpoch();
        refresh();store();tell(true);
        qCInfo(lcAccess).noquote()<<"This device now shares its list of computers with"<<member(from)->name+".";
        emit devicesChanged();emit listChanged();emit joined(member(from)->name);
        return;
    }
    auto *m=member(from);
    if (!m) return;
    if (what==Known) {
        denied.remove(from);
        if (!merge(text,from)) return;
        if (auto *still=member(from)) {still->met=QDateTime::currentMSecsSinceEpoch();store();emit devicesChanged();}
    } else if (what==TurnedAway && m->met) {
        // It knew this device before. One that hears of this one from a third device first did not.
        // The list would be gone for good, so ask once more.
        const auto now=QDateTime::currentMSecsSinceEpoch();
        if (!denied.contains(from)) {
            denied[from]=now;
            QTimer::singleShot(certain,this,[this]{if (circle && !denied.isEmpty()) {called=0;callAll();}});
            return;
        }
        if (now-denied[from]<certain/2) return;
        const auto name=m->name;
        qCInfo(lcAccess).noquote()<<name<<"no longer shares its list of computers with this device.";
        // It may have heard something wrong, so only that one goes. If nobody else is left, this device is out.
        cards.remove(from);denied.remove(from);away[from]=now;
        members.removeIf([&](const Member &other){return other.key==from;});
        // One that was never heard here has not said that this device belongs to it.
        const bool out=std::none_of(members.begin(),members.end(),[&](const Member &other){return other.key!=me && other.met;});
        if (out) forget();
        else {refresh();store();tell(false);}
        emit devicesChanged();emit listChanged();
        if (out) emit removed();
        else emit parted(name);
    }
}
// ------------------------------------------------------------- who belongs
void Circle::invite() {
    if (!allowed || !begin()) return;
    if (!circle || !fx_circle_port(circle)) {
        wantsInvite=true;
        if (!circle) open();
        return;
    }
    token=random(16);asked.reset();
    if (refresh()) store();
    tell(false);
    emit invited("fluxdesk-devices:1:"+packed(me)+':'+packed(member(me)->routes)+':'+packed(token));
}
void Circle::endInvite() {
    wantsInvite=false;token.clear();asked.reset();
    if (!on() && !host && !farewell) close();
    else tell(false);
}
bool Circle::admit(const QByteArray &key) {
    if (!asked || asked->key!=key) return false;
    auto next=*asked;
    token.clear();asked.reset();
    const bool fits=!gone.contains(key) && (member(key) || others().size()<mostDevices);
    if (fits && !member(key)) {
        next.met=next.seen=QDateTime::currentMSecsSinceEpoch();
        members.append(next);
        auto &let=cards[me].let;
        if (let.size()>=mostEver) let.removeFirst();
        let.append(hex(key));
        qCInfo(lcAccess).noquote()<<next.name<<"now shares the list of computers of this device.";
    }
    // The others learn of it as well.
    refresh();store();tell(fits);
    emit devicesChanged();
    return fits;
}
void Circle::refuse(const QByteArray &key) {if (asked && asked->key==key) endInvite();}
bool Circle::join(const QString &text) {
    const auto parts=text.trimmed().split(':');
    Host next;
    // It would bring all others along, who did not ask for that.
    if (parts.size()!=5 || !invites(text) || parts[1]!="1" || !allowed || host || on()) return false;
    next.key=unpacked(parts[2],32);next.routes=unpacked(parts[3],Places::routeSize*Places::mostRoutes);next.token=unpacked(parts[4],16);
    if (next.key.size()!=32 || next.token.size()!=16 || !routesFit(next.routes)) return false;
    forget();
    if (!begin() || next.key==me) return false;
    host=next;
    if (circle) tell(true);
    else open();
    if (!circle) {host.reset();return false;}
    return true;
}
void Circle::endJoin() {
    if (!host) return;
    host.reset();
    if (!on() && token.isEmpty() && !farewell) close();
    else tell(false);
}
void Circle::remove(const QByteArray &key) {
    const auto *m=member(key);
    if (!m || key==me) return;
    qCInfo(lcAccess).noquote()<<"Took"<<m->name<<"out of the common list of computers.";
    // Only this one. Someone here was asked about those that came through it.
    note(key,{QDateTime::currentMSecsSinceEpoch(),me,sealOf(secret,isOut,key)});
    cards.remove(key);denied.remove(key);
    members.removeIf([&](const Member &other){return other.key==key;});
    refresh();store();
    // Also without any others now: it hears that it is gone when it calls. What someone here decides goes out at once.
    calls.clear();farewell=true;tell(true);
    emit devicesChanged();emit listChanged();
}
void Circle::leave() {
    if (me.isEmpty() || leaving) return;
    if (!circle || !on()) {forget();emit devicesChanged();emit listChanged();return;}
    gone[me]={QDateTime::currentMSecsSinceEpoch(),me,sealOf(secret,isOut,me)};
    calls.clear();tell(true);leaving=true;
    // Also when the program ends before the others have heard it.
    drop();
    // Those that are on hear it now, and the others from them.
    QTimer::singleShot(6000,this,[this]{if (leaving) {forget();emit devicesChanged();emit listChanged();}});
    emit devicesChanged();emit listChanged();
}
}
