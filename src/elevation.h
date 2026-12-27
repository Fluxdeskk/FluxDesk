#pragma once
#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include "../packaging/signin.h"

// Administrator access for one attended session. Windows keeps the input that
// FluxDesk injects away from programs that run as administrator, unless access
// before sign-in serves the session. The viewer may ask. The person at the host
// answers, then Windows asks for an administrator itself. A helper then injects
// the viewer's input at high integrity until either side ends it, control or
// the session ends, or FluxDesk quits. See src/winadmin.cpp and
// packaging/screeninput.cpp.
//
// Where nobody at the host has the password of an administrator, the viewer may
// type an account. The person there decides as before, and then Windows checks
// it and asks them at most to say yes.
namespace flux {
// Such an account. The password is overwritten once nobody holds this anymore,
// and nothing writes it down.
struct AdminAccount {
    static constexpr int longest=256; // Characters of each, as Windows has it.
    QString name,password;
    AdminAccount(QString name,QString password):name(std::move(name)),password(std::move(password)) {}
    ~AdminAccount();
    AdminAccount(const AdminAccount &)=delete;
    AdminAccount &operator=(const AdminAccount &)=delete;
    // The two parts of NAME, DOMAIN\NAME or NAME@DOMAIN, as Windows wants them.
    // Without a domain it is an account of this computer. False if it is none of these.
    static bool split(const QString &name,QString &user,QString &domain);
    bool valid() const;
};
using AdminAccountPtr=std::shared_ptr<const AdminAccount>;
void wipe(QString &text);
void wipe(QByteArray &text);
class Elevation {
public:
    // The last ones are about the account that the viewer typed: its name or
    // password is wrong, it is no administrator, it may not sign in here, or the
    // service of Windows for that is off.
    enum Event { Up, Cancelled, Failed, Lost, Wrong, NoAdministrator, Refused, ServiceOff };
    // Ends it. Input goes the ordinary way again.
    virtual ~Elevation()=default;
};
// `tell` is called from another thread, until the object is gone. Without an
// account, Windows asks here for an administrator.
using ElevationFactory=std::function<std::unique_ptr<Elevation>(std::function<void(Elevation::Event)> tell,AdminAccountPtr account)>;
// What an answer of Windows about such an account means.
Elevation::Event refusal(signin::No why);
#ifdef Q_OS_WIN
// Windows shows its prompt for `owner`, a window of this app, which should be in front.
std::unique_ptr<Elevation> elevateInput(quintptr owner,std::function<void(Elevation::Event)> tell,AdminAccountPtr account={});
// FluxDesk runs without administrator rights, and its helper is beside it.
bool elevationSupported();
#else
inline bool elevationSupported() {return false;}
#endif
// Input that others inject here, such as a browser guest's with control, goes the same way as the viewer's, so the
// helper would carry it to programs that run as administrator too. While a bar lives administrator access is
// refused, and the first one ends it at once. Any thread.
class ElevationBar {
public:
    ElevationBar();
    ~ElevationBar();
    ElevationBar(const ElevationBar &)=delete;
    ElevationBar &operator=(const ElevationBar &)=delete;
    static bool held();
    // `end` runs on the thread that creates a bar, until the watch is gone.
    static std::shared_ptr<void> watch(std::function<void()> end);
};

// Session messages about it travel as Collaboration messages that start with
// `mark`, then an op and, from the host, where it stands. Both sides state
// ElevatedInput first, so earlier versions never see one. AskAs comes with an
// account, after both stated AdminSignIn as well: the length of its name in two
// bytes, the name and the password, both in UTF-8.
namespace ElevationWire {
constexpr QByteArrayView mark("FXEI",4);
constexpr int longest=4+1+2+2*3*AdminAccount::longest;
enum Op : quint8 { Ask=1, End=2, AskAs=3, State=16 };
// Declined means the person at the host said no or did not answer, Cancelled
// that the Windows prompt was. Ended is the host's doing, Released the viewer's.
// Those after Lost only answer AskAs.
enum Answer : quint8 { Off, Asking, Starting, On, Declined, Busy, Unavailable, Cancelled, Failed, Ended, Released, Lost,
                       Checking, Wrong, NoAdministrator, Refused, ServiceOff, Later };
QByteArray ask();
QByteArray askAs(const AdminAccount &account); // Empty if it can't be one.
QByteArray end();
QByteArray state(Answer answer);
struct Message {Op op;Answer answer=Off;AdminAccountPtr account={};};
// Only exactly these forms.
std::optional<Message> read(const QByteArray &b);
inline bool waiting(Answer answer) {return answer==Asking || answer==Starting || answer==Checking;}
// What the viewer is told.
QString viewerText(Answer answer);
}
// What a Link keeps about it. See elevationlink.cpp.
struct ElevationState {
    ElevationFactory factory;
    bool accounts=false;     // The viewer may type one.
    AdminAccountPtr account; // The one it typed, until the person here answered.
    signin::Tries tries;     // After a wrong one it waits longer each time.
    std::unique_ptr<Elevation> helper;
    std::shared_ptr<void> bars; // Ends it when a bar comes.
    ElevationWire::Answer state=ElevationWire::Off; // The viewer keeps what the host said.
    quint32 serial=0;  // Events of an earlier helper and timers of an earlier question are ignored.
    qint64 declinedAt=0,patience=30000000; // Nobody answering means no.
};
}
