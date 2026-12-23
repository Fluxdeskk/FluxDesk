#pragma once
#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <functional>
#include <memory>
#include <optional>

// Administrator access for one attended session. Windows keeps the input that
// FluxDesk injects away from programs that run as administrator, unless access
// before sign-in serves the session. The viewer may ask. The person at the host
// answers, then Windows asks for an administrator itself. A helper then injects
// the viewer's input at high integrity until either side ends it, control or
// the session ends, or FluxDesk quits. See src/winadmin.cpp and
// packaging/screeninput.cpp.
namespace flux {
class Elevation {
public:
    enum Event { Up, Cancelled, Failed, Lost };
    // Ends it. Input goes the ordinary way again.
    virtual ~Elevation()=default;
};
// `tell` is called from another thread, until the object is gone.
using ElevationFactory=std::function<std::unique_ptr<Elevation>(std::function<void(Elevation::Event)> tell)>;
#ifdef Q_OS_WIN
// Windows shows its prompt for `owner`, a window of this app, which should be in front.
std::unique_ptr<Elevation> elevateInput(quintptr owner,std::function<void(Elevation::Event)> tell);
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
// ElevatedInput first, so earlier versions never see one.
namespace ElevationWire {
constexpr QByteArrayView mark("FXEI",4);
enum Op : quint8 { Ask=1, End=2, State=16 };
// Declined means the person at the host said no or did not answer, Cancelled
// that the Windows prompt was. Ended is the host's doing, Released the viewer's.
enum Answer : quint8 { Off, Asking, Starting, On, Declined, Busy, Unavailable, Cancelled, Failed, Ended, Released, Lost };
QByteArray ask();
QByteArray end();
QByteArray state(Answer answer);
struct Message {Op op;Answer answer=Off;};
// Only exactly these forms.
std::optional<Message> read(const QByteArray &b);
inline bool waiting(Answer answer) {return answer==Asking || answer==Starting;}
// What the viewer is told.
QString viewerText(Answer answer);
}
// What a Link keeps about it. See elevationlink.cpp.
struct ElevationState {
    ElevationFactory factory;
    std::unique_ptr<Elevation> helper;
    std::shared_ptr<void> bars; // Ends it when a bar comes.
    ElevationWire::Answer state=ElevationWire::Off; // The viewer keeps what the host said.
    quint32 serial=0;  // Events of an earlier helper and timers of an earlier question are ignored.
    qint64 declinedAt=0,patience=30000000; // Nobody answering means no.
};
}
