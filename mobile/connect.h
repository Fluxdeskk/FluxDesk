#pragma once
#include "hostcontrol.h"
#include "knock.h"
#include "marks.h"
#include "saveddevices.h"
#include "stats.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QLabel;
class QPushButton;
class QStackedWidget;
class QUrl;

namespace flux {
class About;
class Circle;
class CodeSearch;
class ComputerList;
class DevicesPage;
class Group;
#ifdef FLUX_PHONE_HOST
class Hosting;
class HostPhone;
class SharePage;
#endif
class JoinPage;
class Link;
class NavBar;
class NearbySearch;
class Presence;
class ProgressPage;
class Row;
class Settings;
class Teams;
class ViewingSession;
class Welcome;
// The phone app outside a session: the saved computers, Teams and Settings,
// and the pages on the way to a computer. The session shows in the same viewer windows as on a
// desktop. On Android the phone can also be the host, see hosting.h.
class Connect final : public QWidget {
    Q_OBJECT
public:
    explicit Connect(Stats::Service statistics=Stats::Service::built());
    ~Connect() override;
#ifdef FLUX_PHONE_HOST
    void allowSharing(std::unique_ptr<HostPhone> phone); // Tests bring a made-up one.
    Hosting *shared() const {return hosting;}
#endif
    void join(const QString &text);
    void connectTo(const Saved::Device &device);
    Circle *devicesOfMine() const {return circle;}
    NearbySearch *lookout() const {return nearby;}
    // Another app is in front, or this one again.
    void away(bool on);
public slots:
    // A flux:// link that the system opened with this app.
    void open(const QUrl &url);
protected:
    bool eventFilter(QObject *object,QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    // The first three have a place at the bottom. The others are behind them.
    enum class Page { Computers, Teams, Settings, About, Join, Progress, Devices, Share };
    // A session that was lost, and may open again without anyone's help: with
    // the ticket of a visit, or with the saved access to a computer. Or the
    // first one with a computer that sleeps and is called until it answers.
    struct Comeback {
        Saved::Device device;
        Resume resume;
        qint64 until=0;
        int hasty=0;
        int team=0;               // A computer of the team, which the workspace leads to.
        bool control=false;
        bool announced=false,privacy=false;
        bool waking=false,silent=false; // Silent once it did not answer.
        qint64 called=0;                // When it was called for the last time.
        std::shared_ptr<std::atomic<quint8>> given=std::make_shared<std::atomic<quint8>>(quint8(0)); // Set once this try is over.
    };
    void setup(bool internet,const QByteArray &computer={});
    void begin(const QString &link,bool personal);
    void joinCode(const QString &digits,const QList<QHostAddress> &also={});
    // By the address or name of a computer, see byaddress.cpp.
    void joinAddress(const Places::Typed &place,const QString &name={});
    void addressAnswered();
    void askToEnter();
    void askThere();     // The person at that computer.
    void askPassword(const QString &why);
    void addressFailed(Knock::Problem problem);
    void dropKnock();
    void dropSearch();
    // A connection is on its way.
    void status(const QString &title,const QString &text,const QString &digits={});
    static RelayAccess relays(); // As chosen in Settings.
    bool askAboutRelays(std::function<void()> then);
    // It is over, and `next` is what the button for `again` does.
    void fail(const QString &title,const QString &text,const QString &again={},std::function<void()> next={});
    // Nothing started, because the invitation cannot work.
    void refuse(const QString &title,const QString &text);
    void finish(const QString &message);
    void busy(bool on);
    void present();
    void stop();
    void back();
    void showComputers();
    void arrange();
    void dress();
    void showPresence();
    void checkPresence();
    // Those that let this device in, and those that only another one of this person can reach.
    QList<Saved::Device> computers() const;
    Saved::Device current(const Saved::Device &device) const;
    void reach(const Saved::Device &device);
    void needCode(const Saved::Device &device);
    // What someone notes about a computer, in computernotes.cpp.
    void offer(const Saved::Device &device);
    void note(const Saved::Device &device,const Mark &mark);
    void rename(const Saved::Device &device);
    void chooseGroup(const Saved::Device &device);
    void chooseTags(const Saved::Device &device);
    void forget(const Saved::Device &device);
    // Computers that can be found on this network, in around.cpp.
    void showAround();
    QString placeOf(const Saved::Device &device) const;
    // The other devices of this person. See circle.h.
    void settleCircle();
    void showDevices();
    void openDevices(Page from);
    void keepNews(const QString &text);
    void showNews();
    void askLanguage();
    void turn(Page page);
    void remember();
    void takePicture();
    std::optional<Comeback> expectReturn() const;
    void tellReturn();
    void lookForReturn(int wait);
    void tryReturn();
    static void wake(const Saved::Device &device);
    void wakeAndOpen(const Saved::Device &device,bool silent);
    void settleScreen(); // It stays on while something here waits for another device.
#ifdef FLUX_PHONE_HOST
    void share();
    void answerDoor();   // Someone wants to see this phone.
    void showSharing();
    void conceal();      // Codes and passwords, from those who see it.
    Hosting *hosting=nullptr;
    SharePage *sharing=nullptr;
    Row *shareRow=nullptr;
    bool interrupted=false; // The question came while a session was on the screen.
#endif
    QStackedWidget *pages;
    NavBar *nav;
    QWidget *news;      // Above every page, until someone closes it.
    QLabel *newsText;
    QWidget *home;
    QLabel *logo=nullptr;
    QPushButton *add;
    QWidget *teamPart,*aroundPart,*morePart;
    ComputerList *list;
    Welcome *welcome;
    Group *around,*more;
    Row *devicesRow;
    QStringList aroundNow;
    QElapsedTimer appeared; // Those on this network, below a finger that was meant for something else.
    Teams *teams;
    Settings *settings;
    About *about;
    JoinPage *joining;
    ProgressPage *progress;
    DevicesPage *devices;
    Page devicesFrom=Page::Computers; // What their page goes back to.
    std::function<void()> retry;
    int teamComputer=0;        // The one of the team that this visit is with, if it answers by itself.
    bool teamControl=false;
    QString visiting;          // The name of the other side, if this one knows it.
    KeyboardHost system{};
    QTimer portrait;
    Presence *presence;
    Circle *circle;
    NearbySearch *nearby;
    CodeSearch *search=nullptr; // For the computer that shows a code.
    Knock *knock=nullptr;       // At the door of the computer whose address was typed.
    QString knockName;
    QTimer presenceTimer;
    Link *link=nullptr;
    ViewingSession *session=nullptr;
    std::optional<Comeback> comeback;
    bool online=false;
    bool agreed=false;          // The person there said yes to this one, after both compared the digits.
    bool behind=false;          // Another app is in front.
    bool lit=false;
};
}
