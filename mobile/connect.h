#pragma once
#include "hostcontrol.h"
#include "knock.h"
#include "saveddevices.h"
#include "stats.h"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QBoxLayout;
class QLabel;
class QPushButton;
class QStackedWidget;
class QUrl;

namespace flux {
class About;
class CodeSearch;
class ComputerCard;
class JoinPage;
class Link;
class NavBar;
class Presence;
class ProgressPage;
class Teams;
class ViewingSession;
// The phone app outside a session: the saved computers, Teams and Settings,
// and the pages on the way to a computer. The session shows in the same viewer windows as on a
// desktop. This app only views and controls. It never shares its own screen.
class Connect final : public QWidget {
    Q_OBJECT
public:
    explicit Connect(Stats::Service statistics=Stats::Service::built());
    ~Connect() override;
    void join(const QString &text);
    void connectTo(const Saved::Device &device);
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
    enum class Page { Computers, Teams, Settings, About, Join, Progress };
    // A session that was lost, and may open again without anyone's help: with
    // the ticket of a visit, or with the saved access to a computer.
    struct Comeback {
        Saved::Device device;
        Resume resume;
        qint64 until=0;
        int hasty=0;
        int team=0;               // A computer of the team, which the workspace leads to.
        bool control=false;
        bool announced=false,privacy=false;
        std::shared_ptr<std::atomic<quint8>> given=std::make_shared<std::atomic<quint8>>(quint8(0)); // Set once this try is over.
    };
    void setup(bool internet,const QByteArray &computer={});
    void begin(const QString &link,bool personal);
    void joinCode(const QString &digits,const QList<QHostAddress> &also={});
    // By the address or name of a computer, see byaddress.cpp.
    void joinAddress(const Places::Typed &place,const QString &name={});
    void addressAnswered();
    void askToEnter();
    void askPassword(const QString &why);
    void addressFailed(Knock::Problem problem);
    void dropKnock();
    void dropSearch();
    // A connection is on its way.
    void status(const QString &title,const QString &text,const QString &digits={});
    static RelayAccess relays(); // As chosen in Settings.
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
    void offer(const Saved::Device &device);
    void reach(const Saved::Device &device);
    void forget(const Saved::Device &device);
    void askLanguage();
    void turn(Page page);
    void remember();
    void takePicture();
    std::optional<Comeback> expectReturn() const;
    void lookForReturn(int wait);
    void tryReturn();
    void away(bool on);
    QStackedWidget *pages;
    NavBar *nav;
    QWidget *home;
    QLabel *logo=nullptr;
    QPushButton *add;
    QBoxLayout *split;
    QPointer<ComputerCard> front; // The large one, that was used last.
    Teams *teams;
    About *about;
    JoinPage *joining;
    ProgressPage *progress;
    std::function<void()> retry;
    int teamComputer=0;        // The one of the team that this visit is with, if it answers by itself.
    bool teamControl=false;
    QString visiting;          // The name of the other side, if this one knows it.
    KeyboardHost system{};
    QTimer portrait;
    Presence *presence;
    CodeSearch *search=nullptr; // For the computer that shows a code.
    Knock *knock=nullptr;       // At the door of the computer whose address was typed.
    QString knockName;
    QTimer presenceTimer;
    Link *link=nullptr;
    ViewingSession *session=nullptr;
    std::optional<Comeback> comeback;
    bool online=false;
};
}
