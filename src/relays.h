#pragma once
#include "model.h"
#include <QJsonObject>
#include <QList>
#include <QString>
#include <atomic>
#include <optional>
class QObject;
class QSettings;

// How this computer reaches others over the internet where no direct way
// leads: the relays it uses, and a proxy on the way to them. FluxDesk has none
// of its own. People choose between their own ones and the public test relays
// of the iroh project, which nobody uses without having chosen them. The
// transport hears of the choice before it starts and after each change. See
// net/src/ways.rs.
namespace flux::Relays {
constexpr int most=8;
struct Relay {
    QString url,token;                    // https://name[:port], and what it wants to hear from its people.
    QByteArray line() const;              // As the transport reads it.
    QString name() const;                 // For people: without the scheme.
    bool operator==(const Relay &) const=default;
    // From what someone typed. Nothing if it is no address of a relay, with the reason.
    static std::optional<Relay> typed(const QString &address,const QString &token,QString *why=nullptr);
};
struct Proxy {
    enum Kind {Direct,System,Http,Socks};
    Kind kind=Direct;
    QString host;
    quint16 port=0;
    QString user,password;
    bool named() const {return kind==Http || kind==Socks;}
    QByteArray line() const;              // As the transport reads it. Empty without one.
    QString problem() const;              // Why it cannot be used, or nothing.
    QString summary() const;
    bool operator==(const Proxy &) const=default;
};
enum class Source {Unset,Public,Own};
struct Settings {
    Source source=Source::Unset;
    QList<Relay> own;
    Proxy proxy;
    // Of a file: whether it says anything about the list and about the proxy.
    // What it leaves out stays as it is.
    bool listed=true,proxied=true;
    bool operator==(const Settings &) const=default;
};
Settings settings();
bool save(const Settings &settings);      // For the connections from now on.
QString summary(const Settings &settings);
// Before anything else reads them: whoever used the public relays with an
// earlier version goes on with them, as this computer may be out of reach
// otherwise. Everyone else gets asked once. `before`: the app was here already.
void settle(bool before);
void apply();                             // Tells the transport, and what else asks the internet.
int changes();                            // Counts what apply() told anew. What is open already has to start again then.
// The proxy of the system can take a while to find. `changed` runs when it is
// another one than the last time.
void lookAtSystem(QObject *context,std::function<void()> changed);
Proxy systemProxy();                       // Off the main thread.
bool fixed();                             // This computer or a workspace names the relays.
bool proxyFixed();
bool bundled();                           // This build brings relays of its own.
bool undecided();                         // Nobody has chosen, so connections over the internet have to wait.
RelayAccess access(bool internet);        // `internet`: the switch in Settings.
QByteArray proxyLine();                   // The one in use, as the transport reads it.
// For the process that answers before sign-in, which has no settings of its own.
struct Carried {
    QByteArray relays,proxy;
    QByteArray pack() const;              // Empty without either. Both are secrets.
    static Carried unpack(const QByteArray &data);
    void use() const;                     // From here on, in this process.
};
Carried carried();

// The same relays on another computer. Files come from anywhere.
QJsonObject toJson(const QList<Relay> &relays,bool tokens);
std::optional<QList<Relay>> fromJson(const QJsonObject &object,QString *why);
QByteArray exported(const QList<Relay> &relays,bool tokens);
std::optional<QList<Relay>> imported(const QByteArray &data,QString *why);

// All of it for a setup file, see commands.h. Without `secrets` there are no
// tokens and no login for the proxy.
QJsonObject toFile(const Settings &settings,bool secrets);
std::optional<Settings> fromFile(const QJsonObject &object,QString *why);
// With the tokens and the login that this computer knows already, for those a file leaves out.
Settings completed(Settings settings);
// For everyone at this computer who has not chosen. They can all read it there.
void share(QSettings &everyone,Settings settings);

// Whether one of them works. Blocks for up to 20 seconds.
struct Trial {
    enum Result {Canceled=-1,Works,Silent,Token,ProxyAbsent,ProxyLogin,ProxyDenies,Strange};
    Result result=Canceled;
    int ms=0;
    QString text() const;
};
Trial attempt(const Relay &relay,const QByteArray &proxy,const std::atomic<quint8> &cancel); // An empty relay is the first public one.
}
