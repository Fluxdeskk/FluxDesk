// What someone notes about their computers, and the list that their devices
// keep the same: three of them in one program, with real connections on this
// computer, taking one in, passing news on, taking one out, and damaged input.
#include "circle.h"
#include "code.h"
#include "computers.h"
#include "guard.h"
#include "home.h"
#include "marks.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QtEndian>
#include <memory>
#include <openssl/evp.h>
#include <stdexcept>
using namespace flux;
namespace {
void check(bool ok,const QByteArray &why) {if (!ok) throw std::runtime_error(why.toStdString());}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return true;
}
QByteArray keyOf(char c) {return Saved::publicKey(QByteArray(32,c));}
Saved::Device computer(char c,const char *name) {
    Saved::Device d;d.key=keyOf(c);d.name=name;d.local=false;d.control=true;d.place="192.168.1.20";d.system=1;
    return d;
}
void marks() {
    const auto key=keyOf('m');
    check(Mark::of(key).empty() && !Mark::of(key).at(),"something is known about a new computer");
    Mark m;m.group=" Office ";m.tags={"linux","Linux","  build, machine ","","x\ny"};m.favorite=true;m.name="Front desk";
    check(Mark::set(key,m) && !Mark::set(key,m),"what was noted counts twice");
    const auto now=Mark::of(key);
    check(now.group=="Office" && now.tags==QStringList({"linux","build machine","xy"}) && now.favorite && now.name=="Front desk" && now.at()>0,"the notes read back differently");
    check(Mark::tagsIn("a, b,,a , c")==QStringList({"a","b","c"}) && Mark::tagsIn(QString::fromUtf8("办公室，服务器、备份،x"))==QString::fromUtf8("办公室 服务器 备份 x").split(' ') && Mark::tidy(QString("tag%1").arg(1).repeated(1).split(' ')+QStringList(40,"y")).size()==2,"tags someone typed");
    check(Mark::clean(QString::fromUtf8("🏠 ")+QString(60,'a')).toUcs4().size()==Mark::longest && Mark::clean(QString::fromUtf8("\u202eabc\u0000"))=="abc","a line that can't be shown");
    // The same name as before, in the place where older versions look.
    check(QSettings().value("computerNames/"+QString::fromLatin1(key.left(12).toHex())).toString()=="Front desk","older versions do not see the name");
    // From another device: only what is later, and the same choice on both when it is not.
    const auto id=Mark::id(key);
    const auto from=[](Mark m,qint64 at){m.when.fill(at);return m;};
    auto later=from(now,now.at()+5),sooner=from(now,now.at()-5);
    later.group="Home";sooner.group="Old";
    check(!Mark::take(id,sooner) && Mark::take(id,later) && !Mark::take(id,later) && Mark::of(key).group=="Home","an older note wins");
    auto a=later,b=later;a.group="A";b.group="B";
    const auto after=[&](const Mark &one,const Mark &two){Mark::forget(key);Mark::take(id,one);Mark::take(id,two);return Mark::of(key).group;};
    check(after(a,b)==after(b,a),"two devices keep different notes");
    check(!Mark::take("../../x",later) && !Mark::take(id.left(23)+"G",later),"notes for something that is no computer");
    // Each part counts by itself: a star here and a group there are both kept.
    Mark::forget(key);
    Mark star,name;star.favorite=true;star.when[Mark::Favorite]=1000;name.name="Desk";name.group="Attic";name.when[Mark::Name]=name.when[Mark::Group]=900;
    check(Mark::take(id,star) && Mark::take(id,name) && Mark::of(key).favorite && Mark::of(key).name=="Desk" && Mark::of(key).group=="Attic","one change discards another");
    auto next=Mark::of(key);next.group="Cellar";
    check(Mark::set(key,next) && Mark::of(key).when[Mark::Name]==900 && Mark::of(key).when[Mark::Group]>900,"a change counts for all of it");
    // What was taken away is news as well.
    check(Mark::set(key,{}) && Mark::of(key).empty() && Mark::of(key).at()>0 && !Mark::take(id,name),"an old note comes back");
    // Noted while the clock was years ahead.
    const auto today=QDateTime::currentMSecsSinceEpoch();
    Mark::take(id,from(later,today+qint64(9e11)));
    check(Mark::of(key).at()>today+1000 && Mark::settle(today) && Mark::of(key).at()==today && Mark::of(key).group=="Home" && !Mark::settle(today),"a note from the future");
    Mark::forget(key);
    check(!Mark::of(key).at() && !Mark::all().contains(id),"it is still known");
}
struct Device {
    QList<Saved::Device> own;
    std::unique_ptr<Circle> circle;
    QString invitation,asksName,joined;
    QByteArray asks;
    int changes=0,failed=0,removed=0;
    QStringList appeared,vanished,letIn,brought;
    explicit Device(const char *place,QList<Saved::Device> list):own(std::move(list)) {
        Circle::place=QString("circle-")+place;
        circle=std::make_unique<Circle>();
        circle->computers=[this]{return own;};
        circle->keyFor=[place=QByteArray(place)](const QByteArray &host){return Saved::publicKey(QCryptographicHash::hash(host+place,QCryptographicHash::Sha256));};
        circle->keep=[this](const Saved::Device &d){own.append(d);return true;};
        QObject::connect(circle.get(),&Circle::invited,circle.get(),[this](const QString &t){invitation=t;});
        QObject::connect(circle.get(),&Circle::asks,circle.get(),[this](const QByteArray &k,const QString &n){asks=k;asksName=n;});
        QObject::connect(circle.get(),&Circle::joined,circle.get(),[this](const QString &n){joined=n;});
        QObject::connect(circle.get(),&Circle::failed,circle.get(),[this]{++failed;});
        QObject::connect(circle.get(),&Circle::removed,circle.get(),[this]{++removed;});
        QObject::connect(circle.get(),&Circle::listChanged,circle.get(),[this]{++changes;});
        QObject::connect(circle.get(),&Circle::appeared,circle.get(),[this](const QString &n,const QString &by){appeared.append(n);letIn.append(n+'<'+by);});
        QObject::connect(circle.get(),&Circle::broughtTo,circle.get(),[this](const QString &n,const QString &by){brought.append(n+'<'+by);});
        QObject::connect(circle.get(),&Circle::vanished,circle.get(),[this](const QString &n,const QString &by){vanished.append(n+'<'+by);});
        circle->update(true,RelayAccess::Disabled);
    }
    QStringList sees() const {QStringList l;for (const auto &d:circle->elsewhere()) l.append(d.name);l.sort();return l;}
};
// Someone who looks after many computers keeps them all, up to a limit, and the latest first.
void many() {
    for (int i=0;i<205;++i) {
        auto d=computer('n',"Unit");d.name=QString("Unit %1").arg(i);d.key=d.key.left(28)+QByteArray::number(1000+i);d.place.clear();
        check(Saved::save(d,false),"could not save one of many");
    }
    const auto all=Saved::devices(false);
    check(all.size()==200 && all.first().name=="Unit 204" && all.last().name=="Unit 5","a long list is not kept");
    for (const auto &d:all) Saved::remove(d,false);
    check(Saved::devices(false).isEmpty(),"a long list is not removed");
}
void takeIn(Device &host,Device &guest) {
    host.invitation.clear();host.asks.clear();guest.joined.clear();
    host.circle->invite();
    check(until(8000,[&]{return !host.invitation.isEmpty();}) && Circle::invites(host.invitation) && host.invitation.size()<500,"no invitation");
    check(guest.circle->join(host.invitation) && guest.circle->joining(),"the invitation is not taken");
    check(until(15000,[&]{return !host.asks.isEmpty();}) && !host.asksName.isEmpty(),"nobody is asked");
    check(guest.joined.isEmpty() && guest.circle->others().isEmpty() && guest.sees().isEmpty(),"it gets the list before anyone agreed");
    host.circle->admit(host.asks);
    check(until(10000,[&]{return !guest.joined.isEmpty();}),"it was not let in");
}
void three() {
    Device a("a",{computer('1',"Office PC"),computer('2',"Studio")}),b("b",{computer('3',"Attic")}),c("c",{});
    check(!a.circle->on() && a.sees().isEmpty(),"it belongs to others from the start");
    takeIn(a,b);
    check(until(10000,[&]{return a.sees()==QStringList({"Attic"}) && b.sees()==QStringList({"Office PC","Studio"});}),"the lists are not the same");
    check(a.circle->others().size()==1 && b.circle->others().size()==1 && !a.circle->others()[0].name.isEmpty() && a.circle->others()[0].met>0,"who belongs to it");
    const auto there=b.circle->elsewhere()[0];
    check(!there.via.isEmpty() && there.place=="192.168.1.20" && there.system==1 && there.key==keyOf('1'),"what is known about a computer of the other device");
    // The first one is at that computer, which lets it bring the other. That one then has access of its own.
    check(until(10000,[&]{return a.circle->wanting(keyOf('1')).size()==1;}),"nobody asks to be brought along");
    const auto [key,who]=a.circle->wanting(keyOf('1'))[0];
    check(key==b.circle->keyFor(keyOf('1')) && !who.isEmpty() && a.circle->wanting(keyOf('9')).isEmpty(),"who asks to be brought along");
    a.circle->letIn(keyOf('1'),keyOf('x'));
    check(!until(2500,[&]{return b.own.size()>1;}),"someone else counts as brought");
    a.circle->letIn(keyOf('1'),key);
    check(until(10000,[&]{return b.own.size()==2 && b.sees()==QStringList({"Studio"});}) && b.own[1].key==keyOf('1') && b.own[1].control && b.own[1].via.isEmpty(),"the one that was brought does not know");
    check(until(10000,[&]{return a.circle->wanting(keyOf('1')).isEmpty();}),"it asks again although it has access");
    // Once someone removes it there, it stays away.
    b.own.removeLast();b.circle->share();a.own[1].routes=QByteArray::fromHex("c0a80114d000");a.circle->share();
    check(until(10000,[&]{return b.sees()==QStringList({"Office PC","Studio"});}) && !until(2500,[&]{return b.own.size()>1;}),"a computer that was removed comes back");
    // What changes on one shows up on the other, and what both have is listed once.
    b.own.append(computer('1',"Office PC"));b.own.append(computer('4',"Garage"));b.circle->share();
    check(until(10000,[&]{return a.sees()==QStringList({"Attic","Garage"}) && b.sees()==QStringList({"Studio"});}),"news do not arrive");
    // A third one through the second. The first hears of it without having met it.
    takeIn(b,c);
    c.own.append(computer('5',"Cabin"));c.circle->share();
    check(until(15000,[&]{return a.sees()==QStringList({"Attic","Cabin","Garage"}) && c.sees()==QStringList({"Attic","Garage","Office PC","Studio"}) && a.circle->others().size()==2;}),
          "a third device does not reach the first");
    // A declined device gets nothing. The code was for one try.
    {
        Device d("d",{computer('6',"Boat")});
        a.invitation.clear();a.asks.clear();a.circle->invite();
        check(until(8000,[&]{return !a.invitation.isEmpty();}) && d.circle->join(a.invitation) && until(15000,[&]{return !a.asks.isEmpty();}),"nobody is asked about the fourth");
        a.circle->refuse(a.asks);
        check(until(10000,[&]{return d.failed==1;}) && d.sees().isEmpty() && !d.circle->on() && !a.circle->inviting(),"a declined device got in");
        check(d.circle->join(a.invitation) && until(30000,[&]{return d.failed==2;}) && a.circle->others().size()==2,"the same code works twice");
    }
    // After a new start all of it is still known.
    a.circle.reset();
    Device again("a",a.own);
    check(again.circle->others().size()==2 && again.sees()==QStringList({"Attic","Cabin","Garage"}),"it forgot the others");
    check(until(15000,[&]{return again.circle->others()[0].met>0;}),"it does not call them");
    // One is taken out. It notices, and starts from nothing.
    b.circle->remove(c.circle->self());
    check(until(15000,[&]{return again.circle->others().size()==1 && !again.sees().contains("Cabin") && !b.sees().contains("Cabin");}),"the first still has the one that was taken out");
    c.circle->callAll();
    check(until(30000,[&]{return c.removed==1;}) && !c.circle->on() && c.sees().isEmpty(),"it does not notice that it was taken out");
    // It can come back, as a new device.
    takeIn(b,c);
    check(until(15000,[&]{return c.sees().contains("Office PC") || c.sees().contains("Studio");}) && b.circle->others().size()==2,"it can never come back");
    // One leaves by itself. The others keep theirs.
    b.circle->leave();
    check(until(20000,[&]{return !b.circle->on() && again.circle->others().size()<=1 && b.sees().isEmpty();}),"it did not leave");
    // In a workspace nothing of this happens.
    c.circle->update(false,RelayAccess::Disabled);
    check(c.sees().isEmpty(),"the list of others in a workspace");
}
QString hex(const QByteArray &b) {return QString::fromLatin1(b.toHex());}
QByteArray dated(const QByteArray &text,qint64 at=0) {
    QByteArray date(8,0);qToBigEndian(quint64(at?at:QDateTime::currentMSecsSinceEpoch()),date.data());
    return date+text;
}
QByteArray packed(QJsonObject o,qint64 at=0) {
    if (!o.contains("v")) o["v"]=1;
    return dated("FXC1"+QJsonDocument(o).toJson(QJsonDocument::Compact),at);
}
QByteArray keyFrom(const QByteArray &seed) {return Saved::publicKey(seed);}
QString sealed(const QByteArray &seed,const char *what,const QByteArray &text) {
    const std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,reinterpret_cast<const uchar *>(seed.constData()),32),EVP_PKEY_free);
    const std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    QByteArray seal(64,0);size_t size=64;const auto all=QByteArray(what,qsizetype(qstrlen(what))+1)+text;
    check(EVP_DigestSignInit(digest.get(),nullptr,nullptr,nullptr,key.get())==1 && EVP_DigestSign(digest.get(),reinterpret_cast<uchar *>(seal.data()),&size,reinterpret_cast<const uchar *>(all.constData()),size_t(all.size()))==1,"could not sign");
    return QString::fromLatin1(seal.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
}
// Someone with a device and its secret can sign anything about that one, and about no other.
QJsonObject card(const QByteArray &seed,QJsonObject says,qint64 number=5,const QByteArrayList &trail={},QByteArray who={}) {
    if (who.isEmpty()) who=keyFrom(seed);
    says["key"]=hex(who);says["number"]=double(number);
    const auto text=QJsonDocument(says).toJson(QJsonDocument::Compact);
    QJsonArray through;for (const auto &t:trail) through.append(hex(t));
    return {{"key",hex(who)},{"card",QString::fromUtf8(text)},{"seal",sealed(seed,"fluxdesk-devices: what I say about myself, 1",text)},{"trail",through}};
}
// The device with this secret took `who` out.
QJsonObject out(double at,const QByteArray &seed,const QByteArray &who) {return {{"at",at},{"by",hex(keyFrom(seed))},{"seal",sealed(seed,"fluxdesk-devices: this one is out, 1",who)}};}
QJsonObject says(const QString &name,const QJsonArray &computers={}) {return {{"name",name},{"system",2},{"computers",computers}};}
QJsonObject pc(char c,const QString &name) {return {{"key",hex(keyOf(c))},{"name",name}};}
void damaged() {
    Device a("x",{computer('1',"Office PC")});
    a.circle->invite();
    check(until(8000,[&]{return !a.invitation.isEmpty();}),"no invitation");
    const QByteArray good(32,'g'),other(32,'q'),phoneSeed(32,'p'),from=keyFrom(other);
    const QJsonArray odd{QJsonObject{{"key",hex(keyOf('7'))},{"name","Barn"},{"local",true},{"routes","!!"},{"place","http://x y/"},{"system",99},{"cards","AAAA"}},
        QJsonObject{{"key","short"},{"name","No key"}},QJsonObject{{"key",hex(keyOf('8'))}},QJsonValue(5)};
    // None of these is taken, or breaks anything.
    for (const auto &bad:{QByteArray(),QByteArray("FXC1"),dated("FXC1"),dated("FXC2{\"v\":1}"),packed({{"v",2}}),packed({}).chopped(3),packed({}).mid(8),QByteArray("{\"join\":\"00\"}"),QByteArray(3000,'x'),dated(QByteArray(5<<20,'x'))})
        check(!a.circle->merge(bad,from),"a damaged list was taken");
    auto broken=card(good,says("Broken")),stolen=card(other,says("Not me"),5,{},keyFrom(good)),old=card(good,says("No number"),0);
    broken["card"]=broken["card"].toString().replace("Broken","Forged");
    auto without=card(good,says("Unsigned"));without.remove("seal");
    check(a.circle->merge(packed({{"devices",QJsonArray{broken,stolen,without,old,QJsonObject{{"key",hex(keyFrom(good))}},5,"x",card(good,says(" "))}},{"gone",5},{"marks","x"}}),from) && a.circle->others().isEmpty() && a.sees().isEmpty(),
          "someone else speaks for a device");
    check(a.circle->merge(packed({{"devices",QJsonArray{card(good,says("Laptop",odd))}}}),from) && a.circle->others().size()==1 && a.sees()==QStringList({"Barn"}),"a list with odd entries");
    const auto barn=a.circle->elsewhere()[0];
    check(barn.place.isEmpty() && barn.routes.isEmpty() && barn.cards.isEmpty() && barn.system==3,"odd details were taken");
    check(a.appeared==QStringList({"Laptop"}),"a new device appears without a word");
    // An older one does not come back, and a newer one counts.
    check(a.circle->merge(packed({{"devices",QJsonArray{card(good,says("Laptop"),4)}}}),from) && a.sees()==QStringList({"Barn"}),"an older list wins");
    check(a.circle->merge(packed({{"devices",QJsonArray{card(good,says("Book",{pc('7',"Barn")}),6)}}}),from) && a.circle->others()[0].name=="Book" && a.appeared.size()==1,"a newer list does not count");
    // More devices than anyone has.
    QJsonArray many;for (int i=0;i<40;++i) many.append(card(QByteArray(28,'z')+QByteArray::number(1000+i),says(QString("D%1").arg(i))));
    a.circle->merge(packed({{"devices",many}}),from);
    check(a.circle->others().size()==16,"any number of devices");
    // Notes only about computers that one of them has.
    const QJsonObject note{{"group","Farm"},{"when",QJsonArray{0,9,0,0}}};
    a.circle->merge(packed({{"marks",QJsonObject{{QString::fromLatin1(Mark::id(keyOf('7'))),note},{QString::fromLatin1(Mark::id(keyOf('y'))),note},{"../x",note}}}}),from);
    check(Mark::of(keyOf('7')).group=="Farm" && !Mark::of(keyOf('y')).at(),"notes about anything");
    Mark::forget(keyOf('7'));
    // Nobody is out because someone says so without signing it, for another one, or about another one.
    for (const auto &bad:{QJsonObject{{"at",5},{"by",hex(from)}},QJsonObject{{"at",5}},QJsonObject{{"by",hex(from)},{"seal","AAAA"}},out(5,other,keyFrom(phoneSeed)),
                          QJsonObject{{"at",5},{"by",hex(keyFrom(good))},{"seal",out(5,other,keyFrom(good))["seal"]}}})
        a.circle->merge(packed({{"gone",QJsonObject{{hex(keyFrom(good)),bad},{hex(a.circle->self()),bad}}}}),from);
    check(a.circle->others().size()==16 && !a.removed && a.vanished.isEmpty(),"someone is out without a signature");
    // Once taken out it stays out, whatever others say.
    a.circle->merge(packed({{"gone",QJsonObject{{hex(keyFrom(good)),out(QDateTime::currentMSecsSinceEpoch(),other,keyFrom(good))},{"nonsense",5}}}}),from);
    a.circle->merge(packed({{"devices",QJsonArray{card(good,says("Laptop",{pc('7',"Barn")}),9)}}}),from);
    const auto left=a.circle->others();
    check(left.size()==15 && std::none_of(left.begin(),left.end(),[&](const Circle::Member &m){return m.key==keyFrom(good);}) && !a.sees().contains("Barn"),"it came back after it was taken out");
    // Damaged invitations.
    Device b("y",{});
    const auto parts=a.invitation.split(':');
    for (const auto &bad:{QString(),QString("fluxdesk-devices:"),a.invitation+":x",a.invitation.chopped(4),QString("fluxdesk-devices:2:")+parts.mid(2).join(':'),
                          QString("fluxdesk-devices:1:%1:%2:%3").arg(parts[2].left(20),parts[3],parts[4]),QString("fluxdesk-devices:1:%1:AAAA:%2").arg(parts[2],parts[4])})
        check(!b.circle->join(bad),"a damaged invitation was taken");
    // One that has a list already would bring all others along.
    check(!a.circle->join(QString(a.invitation).replace(parts[2],QString::fromLatin1(keyOf('h').toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals)))) && a.circle->others().size()==15,"a device with a list joins another one");
}
// A device is lost, and whoever has it now changed its program. It must not come back under another name.
void lost() {
    const QByteArray phone(32,'p'),laptop(32,'l'),fresh(32,'f'),second(32,'s'),tablet(32,'t');
    const auto P=keyFrom(phone),L=keyFrom(laptop),F=keyFrom(fresh),S=keyFrom(second),T=keyFrom(tablet);
    const auto now=QDateTime::currentMSecsSinceEpoch();
    const auto has=[](Device &d,const QByteArray &key){const auto o=d.circle->others();return std::any_of(o.begin(),o.end(),[&](const Circle::Member &m){return m.key==key;});};
    const auto everyone=[&](const QJsonArray &more={},const QJsonObject &gone={}){
        QJsonArray all{card(phone,says("Phone")),card(laptop,says("Laptop"))};
        for (const auto &m:more) all.append(m);
        return packed({{"devices",all},{"gone",gone}});
    };
    const QJsonObject without{{hex(P),out(double(now),laptop,P)}};
    const auto later=[]{QThread::msleep(5);return double(QDateTime::currentMSecsSinceEpoch());};
    {
        // It tells one that has not heard yet, and says that someone else let it in. Then that one hears that it is gone.
        Device b("lost-b",{});
        b.circle->merge(everyone(),L);
        b.circle->merge(everyone({card(fresh,says("Tablet"),5,{L})}),P);
        check(has(b,F) && b.appeared.contains("Tablet"),"it does not even get in");
        b.circle->merge(everyone({card(second,says("Another"))}),F);
        check(has(b,S),"what the new one brings");
        b.circle->merge(everyone({},without),L);
        check(!has(b,P) && !has(b,F) && !has(b,S) && has(b,L),"it is back under another name");
        b.vanished.sort();check(b.vanished==QStringList({"Another<Laptop","Phone<Laptop","Tablet<Laptop"}),"they go without a word");
        b.circle->merge(everyone({card(fresh,says("Tablet"),6)},{}),L);
        check(has(b,F),"a device that someone lets in properly");
    }
    {
        // One that knows does not believe those that don't.
        Device a("lost-a",{});
        a.circle->merge(everyone(),L);a.circle->remove(P);
        a.circle->merge(everyone({card(fresh,says("Tablet"),5,{P})}),L);
        check(!has(a,P) && !has(a,F),"it comes in through a third one");
        // One that knows as well and kept it had it from before.
        a.circle->merge(everyone({card(tablet,says("Old tablet"),5,{P})},without),L);
        check(has(a,T) && a.vanished.isEmpty(),"a device that was there before");
    }
    {
        // What came through it long ago stays, and it is gone after a new start as well.
        auto c=std::make_unique<Device>("lost-c",QList<Saved::Device>{});
        c->circle->invite();check(until(8000,[&]{return !c->invitation.isEmpty();}),"no identity");
        c->circle->merge(everyone({card(tablet,says("Old tablet"),5,{P})}),L);
        c->circle->merge(everyone({},{{hex(P),out(now+3600000.0*5,laptop,P)}}),L);
        check(!has(*c,P) && !has(*c,T),"it was let in minutes ago"); // By a clock that is ahead, so it counts as now.
        c->circle->merge(everyone({card(tablet,says("Old tablet"),5,{P})},without),L);
        c.reset();
        Device again("lost-c",{});
        check(has(again,T) && has(again,L) && !has(again,P),"a new start forgets who is gone");
        again.circle->merge(everyone(),L);
        check(!has(again,P),"it is back after a new start");
    }
    {
        // One that just left says nothing more, and nobody can take back the number of a card.
        Device d("lost-d",{});
        d.circle->merge(everyone(),L);
        d.circle->merge(everyone({card(fresh,says("Tablet"))},{{hex(L),out(later(),laptop,L)}}),L);
        check(!has(d,L) && !has(d,F) && has(d,P) && d.vanished==QStringList({"Laptop<"}),"a device that left brings another one, or takes one along");
        // A lost one that takes the others out does not go unnoticed.
        Device e("lost-e",{});
        e.circle->merge(everyone(),L);
        auto forged=out(later(),phone,L);forged["by"]=hex(L);
        e.circle->merge(everyone({},{{hex(L),forged}}),P);
        check(has(e,L) && e.vanished.isEmpty(),"one says that another left by itself");
        e.circle->merge(everyone({},{{hex(L),out(later(),phone,L)}}),P);
        check(!has(e,L) && has(e,P) && e.vanished==QStringList({"Laptop<Phone"}),"the other one goes without a word");
    }
    {
        // It brings another one and leaves by itself, so that nobody looks for what came through it.
        Device f("lost-f",{});
        f.circle->merge(everyone(),L);
        f.circle->merge(everyone({card(fresh,says("Tablet"))}),P);
        f.circle->merge(everyone({},{{hex(P),out(later(),phone,P)}}),L);
        check(!has(f,P) && has(f,F),"one that left by itself takes another one along");
        f.circle->merge(everyone({},{{hex(P),out(now-5*60000.0,laptop,P)}}),L);
        check(!has(f,F) && has(f,L) && f.vanished==QStringList({"Phone<","Tablet<Laptop"}),"it hides that it was taken out before");
    }
    {
        // It fills the list of those that are out, so that nothing more fits. It has to go all the same, and what it made up goes with it.
        Device g("lost-g",{});
        g.circle->merge(everyone(),L);
        QJsonObject junk;
        for (int i=0;i<100;++i) {const auto who=keyFrom(QByteArray(28,'j')+QByteArray::number(1000+i));junk[hex(who)]=out(double(now),phone,who);}
        g.circle->merge(everyone({},junk),P);
        check(has(g,P) && has(g,L) && g.vanished.isEmpty(),"devices that nobody knows are news");
        g.circle->merge(everyone({},without),L);
        check(!has(g,P) && has(g,L) && g.vanished==QStringList({"Phone<Laptop"}),"it made room for nobody and stays");
        g.circle->merge(everyone({},{{hex(T),out(double(now),laptop,T)}}),L);
        g.circle->merge(everyone({card(tablet,says("Old tablet"))}),L);
        check(!has(g,T),"what it made up still takes the room");
    }
    {
        // It says who let a new one in. Only that one can say so.
        Device h("lost-h",{});
        h.circle->merge(everyone(),L);
        h.circle->merge(everyone({card(fresh,says("Tablet"),5,{L})}),P);
        auto let=says("Laptop");let["let"]=QJsonArray{hex(S)};
        h.circle->merge(packed({{"devices",QJsonArray{card(second,says("New phone"),5,{P,L}),card(laptop,let,6)}}}),P);
        check(h.letIn==QStringList({"Phone<Laptop","Laptop<Laptop","Tablet<Phone","New phone<Laptop"}) || h.letIn==QStringList({"Phone<","Laptop<","Tablet<Phone","New phone<Laptop"}),
              "who let it in: "+h.letIn.join(" | ").toUtf8());
    }
}
// What another device brings this one to, and what it may bring that one to.
void bringing() {
    const QByteArray laptop(32,'l'),phone(32,'p');
    const auto L=keyFrom(laptop),P=keyFrom(phone);
    Device a("bring",{computer('1',"Office PC"),computer('2',"Studio")});
    a.circle->invite();check(until(8000,[&]{return !a.invitation.isEmpty();}),"no identity");
    const auto me=hex(a.circle->self());
    const auto said=[&](qint64 number,const QJsonArray &list,const QJsonArray &there){auto o=says("Laptop",list);if (!there.isEmpty()) o["brought"]=QJsonObject{{me,there}};return packed({{"devices",QJsonArray{card(laptop,o,number)}}});};
    const QJsonArray list{pc('x',"office pc"),pc('y',"Den")};
    a.circle->merge(said(5,list,{}),L);
    check(a.sees()==QStringList({"Den"}),"what the other one has: "+a.sees().join(',').toUtf8()); // The other one looks like a computer that is here.
    // One with the name of a computer here would take its place, and one that this device never asked for is none of its business.
    a.circle->merge(said(6,{pc('x',"office pc"),pc('y',"Den"),pc('z',"Shed")},{hex(keyOf('x')),hex(keyOf('y')),hex(keyOf('z'))}),L);
    check(a.own.size()==3 && a.own.last().name=="Den" && a.brought==QStringList({"Den<Laptop"}),"it is brought to another computer than it wanted: "+a.brought.join(',').toUtf8());
    // The phone asks to be brought along. After a no or a yes it is not brought again, whatever key it has now.
    const auto wants=[&](qint64 number,char office,char studio){
        auto o=says("Phone");o["wants"]=QJsonObject{{hex(keyOf('1')),hex(keyOf(office))},{hex(keyOf('2')),hex(keyOf(studio))}};
        a.circle->merge(packed({{"devices",QJsonArray{card(phone,o,number)}}}),L);
    };
    const auto asks=[&](char where){QByteArrayList keys;for (const auto &[key,name]:a.circle->wanting(keyOf(where))) keys.append(key);return keys;};
    wants(5,'k','m');
    check(asks('1')==QByteArrayList{keyOf('k')} && asks('2')==QByteArrayList{keyOf('m')},"who wants to come along");
    a.circle->letIn(keyOf('1'),keyOf('k'),false);a.circle->letIn(keyOf('2'),keyOf('m'),true);
    check(asks('1').isEmpty() && asks('2').isEmpty(),"it is brought again");
    wants(6,'n','o');
    check(asks('1').isEmpty() && asks('2').isEmpty(),"it comes back with another key");
    a.circle.reset();
    Device again("bring",a.own);
    check(again.circle->others().size()==2 && again.circle->wanting(keyOf('1')).isEmpty() && again.circle->wanting(keyOf('2')).isEmpty(),"a new start forgets that");
}
// The old device lets in the new one, which then takes its place. Three real ones.
void replaced() {
    Device old("old",{computer('1',"Office PC")}),desk("desk",{computer('3',"Attic")}),fresh("fresh",{});
    takeIn(old,desk);takeIn(old,fresh);
    const auto knows=[](const Device &d,const Device &who){const auto o=d.circle->others();return std::any_of(o.begin(),o.end(),[&](const Circle::Member &m){return m.key==who.circle->self();});};
    const auto O=old.circle->self();
    check(until(20000,[&]{return knows(desk,fresh) && knows(fresh,desk);}),"they do not hear of each other");
    check(fresh.circle->through(O).isEmpty() && desk.circle->through(O).size()==1,"who came through the old one");
    fresh.circle->remove(O);
    check(fresh.circle->others().size()==1 && knows(fresh,desk),"the others go with the old one");
    check(until(15000,[&]{return desk.circle->others().size()==1;}) && knows(desk,fresh) && desk.vanished.size()==1,"the old one stays with the others, or the new one goes with it");
    old.circle->callAll();
    check(until(30000,[&]{return old.removed==1;}) && old.sees().isEmpty(),"the old one does not hear of it");
    check(!until(3000,[&]{return !knows(fresh,desk) || !knows(desk,fresh);}) && !fresh.removed && !desk.removed && fresh.sees()==QStringList({"Attic"}),"they lose each other");
    // One alone takes out another one, which hears of it although nobody is left.
    desk.circle->remove(fresh.circle->self());fresh.circle->callAll();
    check(!desk.circle->on() && until(30000,[&]{return fresh.removed==1;}),"the last one does not hear that it is out");
}
// One device does not know this one any more, and another one still does.
void doubted() {
    Device a("doubt-a",{computer('1',"Office PC")}),b("doubt-b",{}),c("doubt-c",{computer('2',"Studio")});
    takeIn(a,b);takeIn(a,c);
    check(until(20000,[&]{return b.circle->others().size()==2 && c.circle->others().size()==2;}),"they do not hear of each other");
    c.circle->update(false,RelayAccess::Disabled);
    b.circle->remove(a.circle->self());a.circle->callAll();
    check(until(30000,[&]{return a.circle->others().size()==1;}) && a.circle->others()[0].key==c.circle->self() && !a.removed && a.sees()==QStringList({"Studio"}),"one refusal takes all others away");
    c.circle->update(true,RelayAccess::Disabled);
    check(until(20000,[&]{return c.circle->others().size()==1;}),"the third one does not hear of it");
    a.own.append(computer('3',"Attic"));a.circle->share();
    check(until(30000,[&]{return a.removed==1;}) && !a.circle->on(),"it does not hear that everyone took it out");
}
// The list keeps to the rules for addresses.
void rules() {
    Device a("rule-a",{}),b("rule-b",{});
    takeIn(a,b);
    Guard::Rules rules;rules.who=Guard::Rules::Only;rules.places={"203.0.113.7"};
    // To bar 127.0.0.1 would not do, as they also find each other by the other addresses of this computer.
    check(Guard::keep(rules),"no rule");
    a.own.append(computer('1',"Office PC"));a.circle->share();
    check(!until(6000,[&]{return !b.sees().isEmpty();}),"the list goes to an address that may not connect");
    Guard::keep({});
    a.own.append(computer('2',"Studio"));a.circle->share();
    check(until(40000,[&]{return b.sees()==QStringList({"Office PC","Studio"});}),"nothing goes there any more");
}
// Clocks that are wrong.
void clocks() {
    const QByteArray laptop(32,'l');
    const auto L=keyFrom(laptop);
    Device a("clock",{computer('1',"Office PC")});
    const auto now=QDateTime::currentMSecsSinceEpoch();
    const auto id=QString::fromLatin1(Mark::id(keyOf('1')));
    const auto told=[&](const QString &name,qint64 at,qint64 there){
        return packed({{"devices",QJsonArray{card(laptop,says("Laptop"))}},{"marks",QJsonObject{{id,QJsonObject{{"name",name},{"when",QJsonArray{double(at),0,0,0}}}}}}},there);
    };
    const auto name=[&]{return Mark::of(keyOf('1')).name;};
    const qint64 year=365*24*3600000ll;
    // There it is a year later. Its note is an hour old, whatever it says.
    auto note=Mark::of(keyOf('1'));note.name="New name";Mark::set(keyOf('1'),note);
    for (int i=0;i<3;++i) a.circle->merge(told("Old name",now+year-3600000,now+year),L);
    check(name()=="New name","a note from a clock that is ahead wins");
    a.circle->merge(told("Newer name",now+year+600000,now+year+600000),L);
    check(name()=="Newer name","a new note from a clock that is ahead does not count");
    // The clock there is right again, and the note says next year.
    a.circle->merge(told("Then",now+year,0),L);
    note=Mark::of(keyOf('1'));note.name="After that";
    check(Mark::set(keyOf('1'),note) && Mark::of(keyOf('1')).at()<now+600000,"a note stays ahead");
    // Notes made here while this clock was ahead count from now on.
    Mark ahead;ahead.name="Ahead";ahead.when.fill(now+year);Mark::take(id.toLatin1(),ahead);
    check(name()=="Ahead" && a.circle->merge(told("x",1,0),L) && name()=="Ahead" && Mark::of(keyOf('1')).at()<now+600000,"notes from the future stay there");
    // The clock of one was a year ahead when it said something, or its files are from a backup. It goes on from there.
    Device b("clock-b",{});
    takeIn(a,b);
    b.own.append(computer('2',"Studio"));b.circle->share();
    check(until(10000,[&]{return a.sees()==QStringList({"Studio"});}),"news do not arrive");
    auto later=says("From later");
    const auto theirs=Saved::kept("circle-clock-b/key");
    for (const auto &m:a.circle->others()) if (m.key==Saved::publicKey(theirs)) later["routes"]=QString::fromLatin1(m.routes.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
    check(!later["routes"].toString().isEmpty(),"nobody knows where it is");
    a.circle->merge(packed({{"devices",QJsonArray{card(theirs,later,now+year)}}}),L);
    check(a.sees().isEmpty(),"what it said later does not count");
    b.circle->share();a.circle->callAll();
    check(until(15000,[&]{return a.sees()==QStringList({"Studio"});}),"a device whose clock went back is not heard any more");
    // And they do not go on telling each other for ever.
    until(3000,[]{return false;});
    const auto one=a.circle->pack(),two=b.circle->pack();
    until(4000,[]{return false;});
    check(one==a.circle->pack() && two==b.circle->pack(),"they never agree");
    Mark::forget(keyOf('1'));
}
}
namespace flux { struct CircleTest {
    // The list in the window: groups, favorites first, search and tags, and a computer that only another device can reach.
    static void window() {
        Circle::place="circle-window";
        for (const auto &[c,name]:QList<std::pair<char,const char *>>{{'1',"Office PC"},{'2',"Studio"},{'3',"Attic"},{'4',"Garage"},{'5',"Cabin"}}) check(Saved::save(computer(c,name),false),"could not save");
        Mark m;m.group="Work";m.tags={"windows"};Mark::set(keyOf('1'),m);
        m.group="Work";m.tags={"windows","video"};m.favorite=true;Mark::set(keyOf('2'),m);
        m.group={};m.tags={"video"};m.favorite=false;Mark::set(keyOf('4'),m);
        Home home;home.show();home.openLibrary(0);
        auto *list=home.allComputers;
        const auto shown=[&]{QStringList l;for (auto *b:list->findChildren<QPushButton *>("soft")) if (!b->isHidden() && b->parentWidget()->isVisible()) l.append(b->property("title").toString());return l;};
        const auto titles=[&]{QStringList l;for (auto *t:list->findChildren<QLabel *>("heading")) if (!t->isHidden()) l.append(t->text());return l;};
        check(until(3000,[&]{return shown().size()==5;}) && titles()==QStringList({"Work","Without a group"}),"the groups");
        check(shown().first()=="Studio","a favorite is not the first of its group");
        auto *search=list->findChild<QLineEdit *>("computerSearch");
        check(search && !search->isHidden(),"no search");
        search->setText("work off");check(shown()==QStringList({"Office PC"}),"search by group and name");
        search->setText("nothing like that");check(shown().isEmpty(),"a search without a result");
        search->clear();
        QPushButton *video=nullptr,*favorites=nullptr;
        for (auto *b:list->findChildren<QPushButton *>("segment")) {if (b->text()=="video") video=b;if (b->text()=="Favorites") favorites=b;}
        check(video && favorites,"no tags to choose from");
        video->click();check(shown().size()==2,"computers with a tag");
        favorites->click();check(shown()==QStringList({"Studio"}),"favorites with a tag");
        check(list->focusOn(keyOf('3')) && shown().size()==5,"one that the choice hides can't be shown");
        // Its menu.
        QMenu menu;home.computerMenu(Saved::devices(false)[0],&menu);
        for (const char *name:{"favoriteComputer","noteComputer","removeComputer","desktopShortcut"}) check(menu.findChild<QAction *>(name),"the menu of a computer");
        const auto first=Saved::devices(false)[0];
        const bool before=Mark::of(first.key).favorite;
        menu.findChild<QAction *>("favoriteComputer")->trigger();
        check(Mark::of(first.key).favorite!=before,"it does not become a favorite");
        // What only another device reaches: no shortcut, not removed from here, and it needs a code.
        auto far=computer('9',"Far away");far.place.clear();far.via="Laptop";
        QMenu other;home.computerMenu(far,&other);
        check(!other.findChild<QAction *>("removeComputer") && !other.findChild<QAction *>("desktopShortcut") && other.findChild<QAction *>("noteComputer"),"the menu of one that another device knows");
        check(home.presenceOf(far)==Presence::Removed && Presence::labelOf(far,Presence::Removed).text.contains("Laptop"),"what its card says");
        for (const auto &d:Saved::devices(false)) Saved::remove(d,false);
    }
    // Two people's hands: the dialog on this device, and another device that types the code.
    static void dialog() {
        Circle::place="circle-host";
        Home home;home.internetAccess->setChecked(false);home.show();
        home.openCircle();
        auto *sheet=home.circleDialog.data();
        check(sheet && sheet->findChild<QPushButton *>("inviteDevice") && sheet->findChild<QLineEdit *>("deviceCode"),"the dialog");
        sheet->findChild<QLineEdit *>("deviceCode")->setText("123");sheet->findChild<QPushButton *>("joinDevices")->click();
        const auto errors=sheet->findChildren<QLabel *>("error");
        check(std::any_of(errors.begin(),errors.end(),[](QLabel *l){return !l->isHidden() && !l->text().isEmpty();}),"half a code is no trouble");
        sheet->findChild<QPushButton *>("inviteDevice")->click();
        auto *digits=sheet->findChild<QLabel *>("code");
        check(digits && Code::valid(Code::digits(digits->text())),"no code");
        const auto code=Code::digits(digits->text());
        Device guest("guest",{computer('3',"Attic")});
        CodeSearch search;QString led;bool nothing=false;
        QObject::connect(&search,&CodeSearch::found,&search,[&](const QString &t){led=t;});
        QObject::connect(&search,&CodeSearch::failed,&search,[&]{nothing=true;});
        search.start(code,RelayAccess::Disabled);
        check(until(30000,[&]{return !led.isEmpty() || nothing;}),"the search has no end");
        if (nothing) {qInfo()<<"This computer has no network where a code can be found.";return;}
        check(guest.circle->join(led),"what the code leads to");
        QPushButton *share=nullptr;
        check(until(15000,[&]{share=sheet->findChild<QPushButton *>("shareList");return share!=nullptr;}) && !share->isEnabled(),"nobody is asked, or someone who types agrees by accident");
        check(until(3000,[&]{return share->isEnabled();}),"it can't be answered");
        share->click();
        check(until(15000,[&]{return !guest.joined.isEmpty() && home.circle->on();}) && until(10000,[&]{return sheet->findChild<QPushButton *>("removeDevice")!=nullptr;}),"the new device is not in the list");
        check(until(10000,[&]{return home.allComputers->count()==1 && home.computers->count()==1;}),"its computer does not show up here");
        sheet->close();
    }
}; }
// What happens when someone gives up, leaves at the wrong moment, or was not there.
namespace {
QByteArray idOf(Device &d) {return d.circle->self();}
bool knows(Device &d,const QByteArray &key) {const auto o=d.circle->others();return std::any_of(o.begin(),o.end(),[&](const Circle::Member &m){return m.key==key;});}
void begin(Device &d) { // It gets an identity.
    d.invitation.clear();d.circle->invite();check(until(8000,[&]{return !d.invitation.isEmpty();}),"no identity");d.circle->endInvite();
}
// The phone is lost, and whoever has it brings a second one along. The new phone joins at the laptop, and takes the lost one out.
void brought() {
    const QByteArray lost(32,'p'),second(32,'s');
    const auto P=keyFrom(lost),S=keyFrom(second);
    Device laptop("brought-laptop",{computer('1',"Office PC")}),fresh("brought-fresh",{});
    begin(laptop);
    laptop.circle->merge(packed({{"devices",QJsonArray{card(lost,says("Lost phone"))}}}),P);
    laptop.circle->merge(packed({{"devices",QJsonArray{card(lost,says("Lost phone")),card(second,says("Tablet"))}}}),P);
    check(laptop.circle->through(P).size()==1,"the laptop does not know who came through the lost one");
    takeIn(laptop,fresh);
    check(knows(fresh,P) && knows(fresh,S) && fresh.circle->through(P).size()==1 && fresh.circle->through(idOf(laptop)).isEmpty(),"the new one can't tell who came through whom");
    for (const auto &m:fresh.circle->through(P)) fresh.circle->remove(m.key);
    fresh.circle->remove(P);
    check(until(12000,[&]{return !knows(laptop,P) && !knows(laptop,S);}) && !knows(fresh,S) && knows(fresh,idOf(laptop)) && knows(laptop,idOf(fresh)),"what the lost one brought is still there");
}
// One is taken out while the third one, which never met it, is off. It is out all the same.
void unmet() {
    Device desk("unmet-desk",{computer('1',"Office PC")}),phone("unmet-phone",{computer('3',"Attic")}),laptop("unmet-laptop",{});
    takeIn(desk,phone);
    phone.circle->update(false,RelayAccess::Disabled);
    takeIn(desk,laptop);
    check(until(10000,[&]{return laptop.circle->others().size()==2;}),"it does not hear of the third one");
    desk.circle->remove(idOf(laptop));laptop.circle->callAll();
    check(until(20000,[&]{return laptop.removed==1;}) && !laptop.circle->on() && laptop.sees().isEmpty() && laptop.vanished.isEmpty(),"it does not say that it was taken out");
}
void gaveUp() {
    Device a("gave-a",{computer('1',"Office PC")}),b("gave-b",{});
    int over=0;QObject::connect(a.circle.get(),&Circle::unasked,a.circle.get(),[&]{++over;});
    a.circle->invite();check(until(8000,[&]{return !a.invitation.isEmpty();}),"no invitation");
    check(b.circle->join(a.invitation) && until(15000,[&]{return !a.asks.isEmpty();}),"nobody is asked");
    b.circle->endJoin();
    check(until(10000,[&]{return over==1;}) && !a.circle->admit(a.asks) && !a.circle->on() && !a.circle->inviting(),"one that gave up is let in");
    // Someone who says no is not told about it again.
    a.invitation.clear();a.asks.clear();a.circle->invite();check(until(8000,[&]{return !a.invitation.isEmpty();}),"no second invitation");
    check(b.circle->join(a.invitation) && until(15000,[&]{return !a.asks.isEmpty();}),"nobody is asked the second time");
    a.circle->refuse(a.asks);
    check(until(10000,[&]{return b.failed==1;}) && !until(500,[&]{return over>1;}),"a no counts as giving up");
}
// Whoever stops sharing and quits right after does not share after a new start.
void quits() {
    auto a=std::make_unique<Device>("quit-a",QList<Saved::Device>{computer('1',"Office PC")});
    Device b("quit-b",{computer('3',"Attic")});
    takeIn(b,*a);
    b.circle->update(false,RelayAccess::Disabled);
    a->circle->leave();a->circle->share();until(300,[]{return false;});
    a.reset();
    Device back("quit-a",{computer('1',"Office PC")});
    check(!back.circle->on() && back.sees().isEmpty(),"it shares again after a new start");
    // It can show a code again at once.
    Device c("quit-c",{});
    takeIn(back,c);
}
// The key changes between the question and the answer. The answer still counts.
void swapped() {
    const QByteArray laptop(32,'l'),phone(32,'p');
    for (const bool yes:{true,false}) {
        Device a(yes?"swap-yes":"swap-no",{computer('1',"Office PC")});
        begin(a);
        const auto wants=[&](qint64 number,char key){auto o=says("Phone");o["wants"]=QJsonObject{{hex(keyOf('1')),hex(keyOf(key))}};a.circle->merge(packed({{"devices",QJsonArray{card(phone,o,number)}}}),keyFrom(laptop));};
        wants(5,'k');
        const auto asked=a.circle->wanting(keyOf('1'));
        wants(6,'n');
        check(asked.size()==1,"nobody asks to be brought along");
        a.circle->letIn(keyOf('1'),asked[0].first,yes);
        check(a.circle->wanting(keyOf('1')).isEmpty(),"it asks again with another key");
    }
}
// Someone brought this device to a computer. In the same message, another one gives its own computer that name.
void namesake() {
    const QByteArray laptop(32,'l'),phone(32,'p');
    Device c("namesake",{});
    begin(c);
    const auto me=hex(idOf(c));
    const auto place=[](char k,const QString &name){return QJsonObject{{"key",hex(keyOf(k))},{"name",name},{"local",true},{"place","192.168.1.20"}};};
    const auto tell=[&](const QByteArray &seed,const char *who,qint64 number,const QJsonArray &list,const QJsonArray &there={}){auto o=says(who,list);if (!there.isEmpty()) o["brought"]=QJsonObject{{me,there}};return card(seed,o,number);};
    c.circle->merge(packed({{"devices",QJsonArray{tell(laptop,"Laptop",5,{place('d',"Den")}),tell(phone,"Phone",5,{place('k',"Kitchen")})}}}),keyFrom(laptop));
    check(c.sees()==QStringList({"Den","Kitchen"}),"what the others have");
    c.circle->merge(packed({{"devices",QJsonArray{tell(laptop,"Laptop",6,{place('d',"Den")},{hex(keyOf('d'))}),tell(phone,"Phone",6,{place('k',"Den")},{hex(keyOf('k'))})}}}),keyFrom(phone));
    check(c.own.size()==1 && c.own[0].name=="Den" && c.own[0].key==keyOf(c.brought.value(0).endsWith("Laptop")?'d':'k') && c.brought.size()==1,"two computers with one name take each other's place");
}
// A lost device brings others and lets them go again without an end. Everyone can still be told that it is out.
void flooded() {
    const QByteArray phone(32,'p'),laptop(32,'l'),old(32,'o');
    const auto P=keyFrom(phone),L=keyFrom(laptop),O=keyFrom(old);
    Device a("flooded",{computer('1',"Office PC")});
    begin(a);
    const auto now=[]{return double(QDateTime::currentMSecsSinceEpoch());};
    a.circle->merge(packed({{"devices",QJsonArray{card(laptop,says("Laptop")),card(phone,says("Phone")),card(old,says("Old one"))}}}),L);
    a.circle->merge(packed({{"gone",QJsonObject{{hex(O),out(now(),laptop,O)}}}}),L);
    const auto seedOf=[](int i){return QByteArray(24,'j')+QByteArray::number(10000000+i);};
    QList<int> before;
    for (int n=0;n<90*13;) {
        QJsonArray cards;QJsonObject gone;
        for (int i:before) {const auto s=seedOf(i),k=keyFrom(s);gone[hex(k)]=out(now(),s,k);}
        before.clear();
        for (int i=0;i<13;++i) {before.append(n);cards.append(card(seedOf(n++),says("x")));}
        a.circle->merge(packed({{"devices",cards},{"gone",gone}}),P);
    }
    check(a.circle->pack(true).size()<(256<<10),"what has to go through in any case is too long for that");
    a.circle->merge(packed({{"devices",QJsonArray{card(old,says("Old one"),6)}}}),P);
    check(!knows(a,O),"one that was taken out before comes back");
    a.circle->remove(P);
    check(!knows(a,P) && knows(a,L),"the lost one can't be taken out");
}
}
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName(QString("FluxCircleCheck-%1").arg(app.applicationPid()));
    const auto clean=qScopeGuard([]{QSettings().clear();QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();});
    Circle::loopback=true;Circle::certain=2000;Circle::mostCalls=100;
    int result=0;
    try {
        if (app.arguments().contains("--window")) {CircleTest::window();CircleTest::dialog();}
        // In parts, so that they can run at the same time.
        else if (app.arguments().contains("--three")) three();
        else if (app.arguments().contains("--others")) {replaced();doubted();rules();}
        else if (app.arguments().contains("--gone")) {swapped();namesake();flooded();brought();}
        else if (app.arguments().contains("--away")) {unmet();gaveUp();quits();}
        else {marks();many();damaged();lost();bringing();clocks();}
        qInfo()<<"Notes on computers, and a list that several devices keep the same";
    } catch (const std::exception &e) {qCritical().noquote()<<"Failed:"<<e.what();result=1;}
    return result;
}
