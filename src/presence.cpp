#include "presence.h"
#include "knock.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include <QSet>

namespace flux {
Presence::Label Presence::label(State state) {
    switch (state) {
    case Checking: return {tr("Checking…"),tr("Checking whether this computer can be reached.")};
    case Online: return {tr("Online"),tr("Ready to connect.")};
    case Offline: return {tr("Offline"),tr("Not answering. FluxDesk is closed or already in a session there, or the computer is off.")};
    case Removed: return {tr("No access"),tr("This computer no longer allows this device. Ask for a new code.")};
    case Connected: return {tr("Connected"),tr("You have an open session with this computer.")};
    }
    return {};
}
Presence::Presence(QObject *parent):QObject(parent) {
    // Most of the time is spent waiting for an answer.
    pool.setMaxThreadCount(8);
}
Presence::~Presence() {
    cancel();
    pool.waitForDone();
}
Presence::Label Presence::labelOf(const Saved::Device &device,State state) {
    if (!device.via.isEmpty()) return {tr("From %1").arg(device.via),tr("This computer has not let this device in yet. Connect once with a code from it, or with its address and password.")};
    if (!device.key.isEmpty()) return label(state);
    if (device.place.isEmpty()) return {tr("New code needed"),tr("This computer lets you in once for each code.")};
    if (state==Online) return {tr("Online"),tr("Ready to connect. It asks for its password unless it knows you.")};
    if (state==Offline) return {tr("Offline"),tr("FluxDesk does not answer there. It is closed, or connecting by address is off.")};
    return label(state);
}
void Presence::cancel() {
    // A check uses the same identity as a connection. It must be over, or at
    // least on its way out, before the same computer is dialed for real.
    if (stopped) stopped->store(1);
    stopped.reset();
    pool.clear();
    for (auto &entry:entries) entry.busy=false;
}
void Presence::check(const QList<Saved::Device> &devices,RelayAccess relays) {
    if (relays!=access) {cancel();entries.clear();access=relays;}
    QSet<QByteArray> known;
    for (const auto &device:devices) known.insert(id(device));
    entries.removeIf([&](auto it){return !known.contains(it.key());});
    if (!stopped) stopped=std::make_shared<std::atomic<quint8>>(quint8(0));
    QByteArray root;
    bool news=false;
    auto settle=[&](Entry &entry,State state) {
        news=news || entry.state!=state;
        entry.state=state;entry.busy=false;entry.age.start();
    };
    for (const auto &device:devices) {
        const bool stranger=device.key.isEmpty() && !device.place.isEmpty();
        if (device.key.size()!=32 && !stranger) continue;
        auto &entry=entries[id(device)];
        // Moving between pages or windows should not dial again each time.
        if (entry.busy || (entry.age.isValid() && entry.age.elapsed()<5000)) continue;
        // An answer from long ago, such as before sleep, says nothing now.
        if (entry.age.isValid() && entry.age.elapsed()>qMax<qint64>(360000,devices.size()*3000) && entry.state!=Checking) {
            entry.state=Checking;news=true;
        }
        QByteArray secret;
        if (!stranger) {
            if (root.isEmpty()) root=Saved::seed(Saved::Identity::Viewer);
            secret=Saved::viewerSecret(root,device.key);
            if (secret.isEmpty()) {settle(entry,Removed);continue;}
        }
        entry.busy=true;
        pool.start([this,key=id(device),peers=device.key+device.routes,place=device.place,secret,stranger,stop=stopped,
                    relays=device.local?RelayAccess::Disabled:relays]{
            const auto answer=!stranger?Link::askSaved(secret,peers,relays,*stop,place):
                Knock::there(place,*stop)?Link::Answer::Ready:Link::Answer::None;
            QMetaObject::invokeMethod(this,[this,key,answer,stop]{
                auto it=entries.find(key);
                if (stop->load() || it==entries.end()) return;
                const auto state=answer==Link::Answer::Ready?Online:answer==Link::Answer::Revoked?Removed:Offline;
                const bool different=it->state!=state;
                it->state=state;it->busy=false;it->age.start();
                // A change of what a computer answers is noted, never each check, and a first answer only if it is no.
                static QHash<QByteArray,int> told;
                if (const int before=std::exchange(told[key],int(state));before!=state && (before!=Checking || state==Removed))
                    qCInfo(lcSession).noquote()<<"Saved computer"<<(key.startsWith('@')?QString::fromUtf8(key.mid(1)):Log::fingerprint(key))<<(state==Online?"answers again.":
                        state==Removed?"no longer allows this computer.":"stopped answering.");
                if (different) emit changed();
            },Qt::QueuedConnection);
        });
    }
    if (news) emit changed();
}
}
