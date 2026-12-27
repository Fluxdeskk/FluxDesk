#pragma once
#include "relays.h"
#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariant>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
class QLocalServer;
class QLocalSocket;

// What people and deployment tools can do without the window, such as
// --set-password and --silent-setup. `FluxDesk --help` lists it, and
// guides/distribution.md describes the setup file.
//
// While no FluxDesk of this person runs, a command changes the settings
// itself. Otherwise the one that runs changes them, so that it does not go on
// with what it had, and its window stays as it is.
//
// Access before sign-in belongs to someone, and an installer is nobody. So:
// - On Windows, a command that the system itself runs is for the computer. Its
//   service serves whoever is at the screen anyway, and FluxDesk shows them who
//   connects. Nobody has to sign in first, and nobody but an administrator can
//   take the place of that owner, as whoever signs in first could if FluxDesk
//   waited for them.
// - On macOS and Linux root says for whom it is, with "person" in the setup file
//   or through sudo, and this program does it as that person at once. Their list
//   stays the last word about who comes in, and their desktop the only one that
//   others see, as if they had set it up in the app.
// Settings alone may also be for everyone who has not chosen their own.
namespace flux::Commands {
enum Code { Done=0, Failed=1, Wrong=2, Administrator=3, Denied=4, NoAnswer=5 };
// Does what the command line asks for. -1 if it asks for none of this.
int run(int argc,char **argv);

// What a setup file, an export or an option changes, once all of it was checked.
struct Change {
    QList<std::pair<QString,QVariant>> settings; // By their keys in QSettings.
    std::optional<QByteArray> password;          // As Pake::Record packs it. Empty takes it away.
    std::optional<Relays::Settings> relays;      // With the proxy.
    std::optional<bool> unattended;
    QString person;                              // Only for root on macOS and Linux.
    bool empty() const {return settings.isEmpty() && !password && !relays && !unattended;}
    QVariant setting(const char *key) const;     // Invalid if it is not in there.
    // The same as text that parse() reads, with the password as its record.
    QByteArray pack() const;
};
constexpr qint64 longest=256*1024; // No setup file is larger.
enum class Source { Export, Setup, App };
// Nothing if anything in it is wrong. `why` then says what, for people.
std::optional<Change> parse(const QByteArray &text,Source source,QString *why);
// The settings that a file can have, as they are now.
QJsonObject exported(bool secrets);
// What a workspace or this computer's policy does not allow of it, or nothing.
QString denied(const Change &change);
// Changes the settings here. The caller makes sure that no FluxDesk of this
// person runs. `note` is what someone should know although it worked.
bool keep(const Change &change,bool everyone,QString *why,QString *note=nullptr);

// Where the first FluxDesk of this person takes launches from the later ones,
// and commands. macOS has no room for a longer name.
QString instance(bool quiet=false);
// Connects to a program of this person that takes others at `place`. False if
// there is none, or if somebody else made that place.
bool reach(QLocalSocket &socket,const QString &place);
// Whether the other end is this person as well. `asks`: it came here, and
// something of what it said was read already.
bool mine(const QLocalSocket &socket,bool asks);
// The side of a FluxDesk that runs. It has a place of its own, because an
// earlier version shows its window for whatever comes to the other one.
class Door final : public QObject {
public:
    using Answer=std::function<QJsonObject(const QJsonObject &question)>;
    explicit Door(Answer answer,QObject *parent=nullptr);
    ~Door() override;
    bool listen();
private:
    void greet(QLocalSocket *client);
    Answer answer;
    std::unique_ptr<QLocalServer> server;
};
// Asks the FluxDesk of this person that runs. Nothing if none answers.
std::optional<QJsonObject> ask(const QJsonObject &question,int patience=20000);
}
