#include "hosting.h"
#include "collaboration.h"
#include "deviceid.h"
#include "language.h"
#include "log.h"
#include "media.h"
#include <QDateTime>
#include <QSettings>
#include <QtEndian>
#include <algorithm>
#include <limits>

namespace flux {
using hosting::KeyAct;
namespace {
// A phone shows one resolution. Viewers follow it when it is turned, and
// version 1.0.1 only does that for a host that may change its modes.
struct OneMode final : Resolutions {
    std::function<QVector<Display>()> look;
    QVector<DisplayMode> modes(const Display &,int &current) override {current=-1;return {};}
    bool set(const Display &,const DisplayMode &) override {return false;}
    QVector<Display> displays() override {return look();}
};
// Where Android shows others what it should hide, they get a black picture for as long as that is on the screen.
std::atomic<CaptureFactory> eyes{nullptr};
std::atomic<qint64> shutUntil{0};
constexpr auto forAsLong=std::numeric_limits<qint64>::max();
class Blinds final : public Capture {
    const std::unique_ptr<Capture> real;
    QImage black;
    bool shut=false,news=false;
public:
    explicit Blinds(std::unique_ptr<Capture> c) : real(std::move(c)) {}
    bool acquire(int ms) override {
        const bool fresh=real->acquire(ms),was=std::exchange(shut,micros()<shutUntil);
        news=news || was!=shut;
        // What is fresh may be the last picture once more, for an encoder that did not finish it. So the other one
        // goes as a new one as soon as there is nothing else.
        return fresh || (news && !real->pixels().isNull() && std::exchange(news,false));
    }
    QImage pixels() override {
        auto image=real->pixels();
        if (!shut || image.isNull()) return image;
        if (black.size()!=image.size()) {black=QImage(image.size(),QImage::Format_RGB32);black.fill(Qt::black);}
        return black;
    }
    void release() override {real->release();}
};
std::unique_ptr<Capture> behindBlinds(const Display &d,int fps,Sound sound) {return std::make_unique<Blinds>(eyes.load()(d,fps,std::move(sound)));}
}
PhoneInput::PhoneInput(HostPhone *phone,int patienceMs) : phone(phone),patienceMs(patienceMs),later(new QTimer(this)),silence(new QTimer(this)),typing(new QTimer(this)),patience(new QTimer(this)) {
    clock.start();
    later->setSingleShot(true);later->setTimerType(Qt::PreciseTimer);connect(later,&QTimer::timeout,this,&PhoneInput::pump);
    // Android says how each piece went. If it ever does not, the finger goes on.
    silence->setSingleShot(true);connect(silence,&QTimer::timeout,this,[this]{finger.done(false,clock.elapsed());pump();});
    typing->setSingleShot(true);typing->setTimerType(Qt::PreciseTimer);connect(typing,&QTimer::timeout,this,&PhoneInput::type);
    patience->setSingleShot(true);connect(patience,&QTimer::timeout,this,[this]{halted(false);});
    // An answer can come from this very thread, in the middle of the call it is for.
    connect(phone,&HostPhone::played,this,[this](bool well){silence->stop();finger.done(well,clock.elapsed());pump();},Qt::QueuedConnection);
    connect(phone,&HostPhone::typed,this,[this]{if (std::exchange(busy,false)) typing->stop();pump();},Qt::QueuedConnection);
    connect(phone,&HostPhone::still,this,[this](int number){if (halting && number==halting) halted(true);},Qt::QueuedConnection);
    thread.setObjectName("Phone input");
    moveToThread(&thread);thread.start();
    QMetaObject::invokeMethod(this,&PhoneInput::halt); // Of an earlier sharing nothing is left.
}
PhoneInput::~PhoneInput() {
    // Its timers belong to its thread.
    QMetaObject::invokeMethod(this,[this]{for (auto *t:{later,silence,typing,patience}) t->stop();moveToThread(nullptr);},Qt::BlockingQueuedConnection);
    thread.quit();thread.wait();
}
void PhoneInput::take(const Display &screen,Input event) {
    if (!paused) QMetaObject::invokeMethod(this,[this,screen,event]{act(screen,event);});
}
void PhoneInput::press(PhoneAct act) {
    if (!paused) QMetaObject::invokeMethod(this,[this,act]{
        if (paused || halting) return;
        add(KeyAct::act(act));pump();
    });
}
void PhoneInput::pause(bool on) {
    if (paused.exchange(on)!=on && on) QMetaObject::invokeMethod(this,&PhoneInput::halt);
}
void PhoneInput::drop() {QMetaObject::invokeMethod(this,&PhoneInput::halt);}
void PhoneInput::halt() {
    static std::atomic<int> count{0};
    waiting.clear();keyboard.letGo();
    for (auto *t:{later,silence,typing}) t->stop();
    halting=++count;patience->start(patienceMs);
    phone->halt(halting);
}
void PhoneInput::halted(bool well) {
    patience->stop();
    halting=0;busy=false;down=0;finger={};
    if (paused) emit rests(well);
}
void PhoneInput::act(const Display &screen,const Input &e) {
    if (paused || halting) return; // Nothing is down that somebody could let go.
    const auto size=phone->held();
    if (e.action==Action::Release || !phone->controllable() || size.isEmpty()) {
        waiting.clear();keyboard.letGo();finger.letGo();down=0;
        return pump();
    }
    finger.setScreen(size,phone->density());
    const bool pointer=e.action<=Action::Scroll || e.action==Action::Pan;
    // The phone was just turned, and this was meant for what it showed before.
    if (pointer && screen.bounds.size()!=size) return pump();
    const auto at=hosting::spotIn(e.x,e.y,screen.pixels,size);
    const auto ms=clock.elapsed();
    switch (e.action) {
    case Action::Move: finger.move(at,ms);break;
    case Action::Down: if (e.code==1) finger.press(at,ms);break;
    case Action::Up:
        if (e.code==1) finger.lift(at,ms);
        else if (e.code==2 || e.code==4) add(KeyAct::act(PhoneAct::Back));
        else if (e.code==3) add(KeyAct::act(PhoneAct::Home));
        break;
    case Action::Scroll:
        // As in a browser, which shows the page larger.
        if (keyboard.controlHeld()) finger.pinch(at,e.code);
        else finger.wheel(at,e.code,false,ms);
        break;
    case Action::Pan: finger.wheel(at,e.code,true,ms);break;
    default: break;
    }
    // A key that is held down repeats. What the phone cannot follow of that is
    // left out, so that it stops when the key does.
    const bool again=e.action==Action::KeyDown && std::exchange(down,e.code)==e.code;
    if (e.action==Action::KeyUp && e.code==down) down=0;
    for (const auto &act:keyboard.take(e))
        if (!again || act.what==KeyAct::What::Text || waiting.isEmpty() || waiting.last().act!=act) add(act);
    pump();
}
// Text that comes together goes together. Nobody types faster than all this,
// and whoever sends more must not keep the phone busy with it.
void PhoneInput::add(KeyAct act) {
    using What=KeyAct::What;
    const int after=finger.latest();
    if (act.what==What::Text && !waiting.isEmpty() && waiting.last().act.what==What::Text && waiting.last().after==after) {
        if (auto &text=waiting.last().act.text;text.size()<20000) text+=act.text;
    } else if (waiting.size()<64) waiting.append({std::move(act),after});
}
void PhoneInput::type() {
    busy=false; // It took too long over the last one, if there was one.
    if (waiting.isEmpty() || waiting.first().after>=finger.first()) return pump();
    busy=true;typing->start(5000);
    phone->type(waiting.takeFirst().act);
}
void PhoneInput::pump() {
    if (halting) return;
    // What was typed after a tap goes to where the tap led, and what was typed
    // before the next one to where that came from.
    const bool keys=!waiting.isEmpty() && waiting.first().after<finger.first();
    int wait=-1;
    if (const auto piece=finger.next(clock.elapsed(),wait,!keys && !busy)) {
        silence->start(2000+piece->ms);
        phone->play(*piece);
    } else if (wait>=0) later->start(wait);
    if (keys && !busy && !typing->isActive()) typing->start(4);
}

Hosting::Terms Hosting::Terms::chosen() {
    const QSettings prefs;
    const auto on=[&](const char *key){return prefs.value(QString("sharing/")+key,false).toBool();};
    return {on("control"),on("sound"),on("files"),on("clipboard")};
}
void Hosting::Terms::keep() const {
    QSettings prefs;
    prefs.setValue("sharing/control",control);prefs.setValue("sharing/sound",sound);
    prefs.setValue("sharing/files",files);prefs.setValue("sharing/clipboard",clipboard);
}
Hosting::Hosting(std::unique_ptr<HostPhone> phone,QObject *parent) : QObject(parent),device(std::move(phone)),halls(new Halls(this)) {
    connect(device.get(),&HostPhone::began,this,[this]{
        if (now!=Stage::Starting) return device->end();
        now=Stage::Open;
        qCInfo(lcSession)<<"This phone is shared from now on.";
        hand=std::make_shared<PhoneInput>(device.get());
        connect(hand.get(),&PhoneInput::rests,this,[this](bool well){
            if (!asking || now!=Stage::Inviting) return;
            if (well) return soon.start(arriveMs);
            // Whoever is in could answer the question, so there is none.
            said=tr("Someone wanted to connect. They were turned away, because Android did not stop what others do on this phone. Try again.");
            withdraw();
        });
        input=std::make_shared<SharedInput>([hand=hand](const Display &screen,Input event){hand->take(screen,event);});
        listen();invite();
    });
    connect(device.get(),&HostPhone::refused,this,[this](HostPhone::No why){
        if (now!=Stage::Starting) return;
        now=Stage::Off;said=why==HostPhone::No::Failed?tr("Android could not share the screen. Try again."):QString();
        emit changed();
        if (why==HostPhone::No::Silent) emit silent();
    });
    connect(device.get(),&HostPhone::ended,this,[this](HostPhone::End why){
        if (now==Stage::Off) return;
        stop(why==HostPhone::End::System?tr("Android ended the sharing. It does that when the phone is locked, or from its own notification."):
             why==HostPhone::End::Silent?tr("The sharing ended, because its notification was turned off. It has to show for as long as this phone is shared."):QString());
    });
    connect(device.get(),&HostPhone::controlChanged,this,[this]{
        // Without the switch nobody controls this phone, and a code that is out
        // no longer gives it. What its owner allowed for later stays.
        const bool can=device->controllable();
        if (!can) terms.control=pending.device.control=false;
        if (pending.link) prepare(pending.link);
        for (auto &g:inside) if (g.link) {
            prepare(g.link);
            if (!can && g.control) revoke(g);
        }
        emit changed();
    });
    soon.setSingleShot(true);connect(&soon,&QTimer::timeout,this,&Hosting::ask);
    connect(halls,&Halls::arrived,this,&Hosting::arrived);
    connect(halls,&Halls::ended,this,[this](int way,const QString &error){
        if (!error.isEmpty()) qCWarning(lcAccess).noquote()<<"Saved devices cannot come in"<<(way?"over the internet:":"on this network:")<<error;
        if (on()) QTimer::singleShot(error.isEmpty()?0:5000,this,&Hosting::listen);
    });
}
Hosting::~Hosting() {
    now=Stage::Off;
    if (hand) hand->pause(true);
    desk.reset();
    drop(pending);
    for (auto &g:inside) drop(g);
    halls->close(true);
    finishTransports(this);finishTransports(halls);
    input.reset();hand.reset();
    device->disconnect(this);device->end();
}
QList<Hosting::Guest> Hosting::guests() const {return inside;}
QString Hosting::asker() const {return pending.device.name;}
int Hosting::secondsLeft() const {return int(qMax<qint64>(0,(until-micros()+999999)/1000000));}
Hosting::Guest *Hosting::find(Link *link) {
    if (link && pending.link==link) return &pending;
    for (auto &g:inside) if (g.link==link) return &g;
    return nullptr;
}
void Hosting::say(const QString &text) {said=text;emit changed();}

void Hosting::start(RelayAccess access) {
    if (on()) return;
    relays=access;terms=Terms::chosen();said.clear();
    now=Stage::Starting;emit changed();
    device->begin(terms.sound && device->hearable());
}
void Hosting::stop(const QString &why) {
    if (!on()) return;
    qCInfo(lcSession)<<"This phone is no longer shared.";
    now=Stage::Off;said=why;
    // What is still on its way from someone goes nowhere.
    if (hand) hand->pause(true);
    desk.reset();question(false);
    drop(pending);pending={};
    for (auto &g:inside) drop(g);
    inside.clear();invitation.clear();compare.clear();until=0;
    halls->close(true);
    busy=false;device->occupied(false);device->end();
    input.reset();hand.reset();
    emit changed();
}
// Ends a connection that nobody here waits for any more.
void Hosting::drop(Guest &g) {
    delete std::exchange(g.tools,nullptr);
    if (auto *l=std::exchange(g.link,nullptr)) {
        l->disconnect(this);
        QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
    }
}
Config Hosting::offer(const Terms &t) const {
    Config cfg;
    cfg.screens=device->displays();
    cfg.mode=Encoder::makesVideo()?Mode::Motion:Mode::Weave;
    cfg.fps=fps;cfg.mbps=mbps;cfg.relays=relays;
    cfg.control=t.control && device->controllable();
    cfg.audio=t.sound && device->hearable();
    // Who may only watch gets nothing that was copied here, as on a computer.
    cfg.options.tools=(t.files?int(Files):0)|(t.clipboard && cfg.control?int(Clipboard):0);
    return cfg;
}
PhoneState Hosting::state() const {
    const bool can=device->controllable();
    return {can?device->buttons():0,!can};
}
// What every connection of this phone needs before it starts, or once control changed.
void Hosting::prepare(Link *l) {
    QMetaObject::invokeMethod(l,[l,state=state(),hand=hand]{l->enablePhone(state,[hand](PhoneAct act){hand->press(act);});});
}
void Hosting::shade(bool on) {
    if (on) shutUntil=forAsLong;
    else if (shutUntil==forAsLong) shutUntil=micros()+fadeMs*1000;
}
Link *Hosting::connection(const QString &name) {
    std::function<QString(const Display &)> others;
    eyes=device->capture();
    auto *l=new Link(device->leaks()?&behindBlinds:device->capture(),[phone=device.get()]{return phone->sound();},input->participant(name,&others));
    l->displayUsers=std::move(others);
    auto modes=std::make_shared<OneMode>();
    modes->look=[phone=device.get()]{return phone->displays();};
    l->setDisplaySource(modes->look);
    l->enableDisplayModes(modes);
    l->allowResume(comeBackSeconds);
    startTransport(l,this);
    prepare(l);
    watch(l);
    return l;
}
void Hosting::watch(Link *l) {
    connect(l,&Link::started,this,[this,l](const Config &cfg,bool){entered(l,cfg);});
    connect(l,&Link::finished,this,[this,l](const QString &why){left(l,why);});
    connect(l,&Link::controlRevoked,this,[this,l]{
        if (auto *g=find(l)) {g->control=false;emit changed();}
    });
    connect(l,&Link::warning,this,[this,l](const QString &text){if (const auto *g=find(l);g && g->live) say(text);});
}
void Hosting::invite() {
    if (!on() || now==Stage::Starting || pending.link) return;
    if (inside.size()>=mostGuests) return say(tr("%1 others are connected. Nobody else can come in before one of them leaves.").arg(inside.size()));
    terms=Terms::chosen();terms.control=terms.control && device->controllable();
    auto cfg=offer(terms);
    if (!cfg.supportedDisplays()) return say(tr("Android gives no picture of this screen."));
    now=Stage::Inviting;said.clear();invitation.clear();compare.clear();addresses.clear();always=false;
    until=micros()+qint64(cfg.options.invitationSeconds)*1000000;
    auto *l=connection({});
    pending={};pending.link=l;pending.tools=new Collaboration(l,true);
    // The code is there at once. The connection behind it follows in a moment.
    desk=std::make_unique<CodeDesk>(relays);
    connect(desk.get(),&CodeDesk::failed,this,[this]{desk.release()->deleteLater();emit changed();});
    connect(l,&Link::invitation,this,[this,l](const QString &text){
        if (pending.link!=l) return;
        invitation=DeviceId::signIfEnabled(text);
        if (invitation.isEmpty()) invitation=text;
        if (desk) desk->offer(invitation);
        emit changed();
    });
    connect(l,&Link::viewerIdentified,this,[this,l](const QByteArray &info,const QByteArray &text,bool local){
        if (pending.link!=l) return;
        pending.device=Saved::fromViewer(info,text,local,offer(terms));
        // It has one screen, which is another one each time it is turned.
        pending.device.everyDisplay=true;pending.device.displays.clear();
        const auto original=Invite::parse(QString::fromUtf8(text));
        for (int at=49;at+6<=original.internet.size();at+=6)
            addresses.append(QHostAddress(qFromBigEndian<quint32>(original.internet.constData()+at)));
    });
    connect(l,&Link::pending,this,[this,l](const QString &digits){
        if (pending.link!=l) return;
        desk.reset(); // Its code let one person ask. Nobody else gets in with it.
        invitation.clear();
        compare=digits;knocked=micros();
        question(true); // ask() follows once nobody else can answer it.
    });
    QMetaObject::invokeMethod(l,[l,cfg]{
        l->allowPairing([](bool local){return Saved::publicKey(Saved::seed(Saved::hostRole(local),true));});
        l->hostInternet(cfg);
    });
    settle();emit changed();
}
void Hosting::withdraw() {
    if (!pending.link) return;
    desk.reset();question(false);
    drop(pending);pending={};
    invitation.clear();compare.clear();until=0;
    if (on()) now=Stage::Open;
    settle();emit changed();
}
void Hosting::allow(bool forGood) {
    if (now!=Stage::Asking || !pending.link) return;
    always=forGood && rememberable();
    QMetaObject::invokeMethod(pending.link,[l=pending.link]{l->approve();});
}
// Remote input waits while only the owner may answer, and for good once this
// phone is no longer shared.
void Hosting::question(bool open) {
    if (std::exchange(asking,open)==open) return;
    soon.stop();
    if (open || on()) {
        if (input) input->pause(open,SharedInput::Pause::Request);
        if (hand) hand->pause(open);
    }
    hostQuestion(open);
    if (!open) device->call({},{});
}
void Hosting::ask() {
    if (!asking || now!=Stage::Inviting || !pending.link) return;
    now=Stage::Asking;until=knocked+60000000;
    const auto who=pending.device.name.isEmpty()?tr("Someone"):pending.device.name;
    device->call(tr("%1 wants to connect").arg(who),tr("Open FluxDesk and compare the digits."));
    emit changed();emit asked();
}
void Hosting::entered(Link *l,const Config &cfg) {
    auto *g=find(l);
    if (!g) return;
    if (g==&pending) {
        // They asked with a code, and the owner said yes.
        said.clear();
        QByteArray info;
        if (always) {
            const auto identity=Saved::publicKey(Saved::seed(Saved::hostRole(pending.device.local)));
            info=Saved::hostInfo(identity,pending.device.local,addresses);
            if (identity.isEmpty() || Saved::fromHost(info).key.isEmpty() || !Saved::save(pending.device,true)) {
                info.clear();said=tr("This visit is allowed once. Its access could not be saved.");
            }
        }
        if (info.isEmpty()) info=Saved::hostInfo();
        QMetaObject::invokeMethod(l,[l,info]{l->confirmPairing(info);});
        pending.name=pending.device.name;
        question(false);
        inside.append(std::exchange(pending,{}));
        g=&inside.last();
        invitation.clear();compare.clear();until=0;now=Stage::Open;
        listen();
    }
    else said.clear();
    if (!g->since) g->since=micros();
    g->live=true;g->returning=false;g->control=cfg.control;g->sound=cfg.audio;
    // The switch went off while they came in, or it was taken back while they were away.
    if (g->control && (g->taken || !device->controllable())) revoke(*g);
    qCInfo(lcSession).noquote()<<(g->control?"Someone uses this phone.":"Someone watches this phone.");
    settle();emit changed();
}
// A visit whose connection was lost may go on, without asking again. Phones
// change their network all the time.
bool Hosting::expect(Guest &g) {
    if (!on() || g.saved || !g.live) return false;
    // There is a way back after a lost connection, and when the other side starts anew, such as for an update.
    auto ticket=g.link->resumption();
    if (!ticket.valid()) return false;
    ticket.cfg.screens=device->displays(); // It may have been turned meanwhile.
    ticket.cfg.control=ticket.cfg.control && g.control && device->controllable();
    if (!ticket.cfg.supportedDisplays()) return false;
    delete g.tools;g.link->deleteLater();
    g.link=connection(g.name);g.tools=new Collaboration(g.link,true);
    g.live=false;g.returning=true;
    QMetaObject::invokeMethod(g.link,[l=g.link,ticket]{l->awaitResume(ticket);});
    return true;
}
void Hosting::left(Link *l,const QString &why) {
    auto *g=find(l);
    if (!g) return;
    if (g==&pending) {
        said=!why.isEmpty()?why:now==Stage::Asking?tr("They left before you answered."):QString();
        return withdraw();
    }
    if (g->control && hand) hand->drop();
    if (expect(*g)) {settle();return void(emit changed());}
    const auto name=g->name;
    const bool lived=g->live || g->returning;
    delete g->tools;
    inside.removeIf([l](const Guest &x){return x.link==l;});
    l->deleteLater();
    if (lived) said=name.isEmpty()?tr("They left."):tr("%1 left.").arg(name);
    settle();emit changed();
}
void Hosting::revoke(Guest &g) {
    g.control=false;g.taken=true;
    // What it wanted a moment ago does not happen any more either. What others do right now starts again.
    QMetaObject::invokeMethod(g.link,[l=g.link,hand=hand]{l->revokeControl();if (hand) hand->drop();});
}
void Hosting::takeBack(Link *l) {
    auto *g=find(l);
    if (!g || !g->control) return;
    // Without this, it would have control again the next time.
    if (!g->device.key.isEmpty()) {
        const auto all=Saved::devices(true);
        if (std::any_of(all.begin(),all.end(),[&](const Saved::Device &d){return d.key==g->device.key && d.control;}) && Saved::remove(g->device,true)) listen();
    }
    revoke(*g);
    emit changed();
}
void Hosting::part(Link *l) {
    const auto *g=find(l);
    if (!g || g==&pending) return;
    QMetaObject::invokeMethod(l,[l,hand=hand]{l->stop();if (hand) hand->drop();});
}
void Hosting::forget(const Saved::Device &d) {
    if (!Saved::remove(d,true)) return say(tr("Could not change this. Stop sharing to keep it out."));
    qCInfo(lcAccess).noquote()<<"Removed the access of"<<Log::fingerprint(d.key)<<"to this phone.";
    // Whoever came in with it leaves.
    for (const auto &g:std::as_const(inside)) if (g.saved && g.device.key==d.key && g.device.local==d.local) part(g.link);
    if (on()) {listen();settle();}
    emit changed();
}
void Hosting::listen() {
    if (!on() || now==Stage::Starting) return;
    const auto all=Saved::devices(true);
    for (int way=0;way<2;++way) {
        QByteArray keys;
        for (const auto &d:all) if (d.local==(way==0)) keys+=d.key;
        if (!halls->use(way,!keys.isEmpty(),keys,way?relays:RelayAccess::Disabled,[way]{return Saved::seed(Saved::hostRole(way==0));}))
            qCWarning(lcAccess)<<"Saved devices cannot come in, because the key of this phone is missing.";
    }
}
void Hosting::arrived(int way,quint64 visitor,const QByteArray &peer) {
    const bool local=way==0;
    const auto all=Saved::devices(true);
    const auto d=std::find_if(all.begin(),all.end(),[&](const Saved::Device &x){return x.key==peer && x.local==local;});
    if (!on() || d==all.end()) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because it is not allowed.";
        return Link::turnAway(visitor);
    }
    // One place is for the person with the code.
    if (inside.size()+(pending.link?1:0)>=mostGuests) return Link::turnAway(visitor,true);
    Guest g;
    g.name=Saved::nameOf(*d);g.device=*d;g.saved=true;
    auto *l=g.link=connection(g.name);
    g.tools=new Collaboration(l,true);
    halls->enter(way,l);
    inside.append(g);
    connect(l,&Link::returning,this,[this,l,local](const QByteArray &key){admit(l,key,local);});
    QMetaObject::invokeMethod(l,[l,visitor,peer]{l->adoptSaved(visitor,peer);});
    emit changed(); // What it must not see has to go before it gets a picture.
}
void Hosting::admit(Link *l,const QByteArray &peer,bool local) {
    auto *g=find(l);
    if (!g) return;
    // Look again. Its access may have ended since it knocked.
    const auto all=Saved::devices(true);
    const auto d=std::find_if(all.begin(),all.end(),[&](const Saved::Device &x){return x.key==peer && x.local==local;});
    Config allowed;
    const auto screens=device->displays();
    if (d==all.end() || !d->restore(allowed,screens)) {
        qCInfo(lcAccess).noquote()<<"Turned away saved device"<<Log::fingerprint(peer)<<(d==all.end()?"because it is no longer allowed.":"because there is no picture of the screen.");
        return void(QMetaObject::invokeMethod(l,[l]{l->stop();}));
    }
    g->device=*d;
    // Only what a phone has. A computer would also lend it a microphone or a camera.
    auto cfg=offer({});
    cfg.relays=local?RelayAccess::Disabled:relays;
    cfg.control=allowed.control && device->controllable();
    cfg.options=allowed.options;
    cfg.options.tools&=Files|(cfg.control?int(Clipboard):0);
    qCInfo(lcAccess).noquote()<<"Visit from"<<g->name<<"("+Log::fingerprint(peer)+")"<<(cfg.control?"with control.":"view only.");
    QMetaObject::invokeMethod(l,[l,cfg]{l->acceptSaved(cfg);});
}
void Hosting::settle() {
    if (!on() || now==Stage::Starting) return;
    QStringList names;
    bool used=false;
    for (const auto &g:std::as_const(inside)) if (g.live) {
        names.append(g.name.isEmpty()?tr("Someone"):g.name);used|=g.control;
    }
    if (std::exchange(busy,!names.isEmpty())==names.isEmpty()) device->occupied(!names.isEmpty());
    const bool expected=std::any_of(inside.begin(),inside.end(),[](const Guest &g){return !g.live;}) || pending.link;
    const auto allowed=Saved::devices(true);
    // Nobody is here, nobody is expected and nobody could come. A picture that
    // goes nowhere is no use, and its owner may have forgotten it.
    if (names.isEmpty() && !expected && allowed.isEmpty()) return stop(said);
    device->tell(names.size()>1?tr("%1 others are connected").arg(names.size()):
                 names.size()==1?(used?tr("%1 is using this phone"):tr("%1 is watching this screen")).arg(names.first()):
                 pending.link?tr("Waiting for someone with the code"):
                 allowed.size()==1?tr("Ready for %1").arg(allowed.first().name):tr("Ready for %1 devices").arg(allowed.size()));
}
}
