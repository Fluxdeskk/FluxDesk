#pragma once
#include <QByteArray>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
class QFile;
class QNetworkReply;
class QProcess;
// New versions from this project's GitHub releases. The app looks for one now
// and then. Once someone chooses Update, everything up to the last step happens
// while FluxDesk keeps working: the download, its checksum, unpacking, and a
// trial start of the new version. Then the files change places and FluxDesk
// restarts, as soon as nobody is connected or when the person says so.
//
// Settings, saved devices and keys are never in the program's folder, so an
// update does not touch them. The old version stays until the new one has
// started, and comes back by itself when that fails. See Handover.
namespace flux {
class Update final : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Checking, Current, Available, Downloading, Verifying, Preparing, Ready, Installing, Restarting, Failed };
    // How this copy can be replaced: a folder of files (Windows and Linux), a
    // Mac app, an AppImage, which is one file, a Flatpak bundle that the software
    // center installs, the next Windows installer, a deb or rpm for the package
    // manager, or only by hand. Files that belong to an installer or a package are
    // never changed one by one. Setup puts the official version beside a copy that
    // Windows people built themselves.
    enum class Way { Files, App, Image, Flatpak, Installer, Setup, Package, ByHand };
    struct Place {
        Way way=Way::ByHand;
        QString root;        // The folder, or the .app, where the new version goes.
        QString program;     // The executable below root.
        QString origin;      // The .app or program that runs now, if the new one goes elsewhere.
        QString why;         // For ByHand, for people.
        bool writable=true;  // Without it, the system asks for an administrator.
        bool held=false;     // The new version failed, and this one runs from where it was put aside.
        bool foreign=false;  // Not from a release, so the official version goes to its usual place.
        QString package;     // deb or rpm. For ByHand: what else looks after this copy, in one word.
        QString path() const {return program.isEmpty()?root:root+"/"+program;}
        bool whole() const {return way==Way::App || way==Way::Image;} // One thing that changes places as it is.
        QString kind() const; // One word for tools, see commands.h.
        QString stage() const; // Where the new version waits, on the same volume if possible.
        Place owned() const {auto p=*this;p.writable=true;return p;} // As the administrator's step sees it.
        static Place find();
    };
    struct Build {
        QString program,system,arch; // windows, mac, linux, flatpak, installer, setup, appimage, deb or rpm.
        bool lite=false,rdp=false;
        static Build current(Way way,const QString &package={});
        // Names of this build's package in a release, the best first.
        QStringList packages(const QString &version) const;
    };
    struct Release {
        QString version,notes,package;
        qint64 size=0;       // 0 when the release list could not say.
        QByteArray digest;   // SHA-256 as GitHub reports it, or empty.
    };
    struct Source {
        QString api,web;     // Empty: this build has no updates.
        static Source built(); // From FLUX_UPDATE_REPO. Empty in a branded build.
    };
    explicit Update(QObject *parent=nullptr,Source source=Source::built(),Place place=Place::find());
    ~Update() override;
    bool available() const {return !source.api.isEmpty();}
    // Looks for new versions from now on while `permitted`. The restart waits for `idle`.
    void start(std::function<bool()> permitted,std::function<bool()> idle);
    static bool automatic();
    static void setAutomatic(bool on);

    void check(bool asked=true);
    void install();          // The person chose Update.
    void cancel();
    void restartNow();       // Without waiting for the end of a session.
    void putBack();          // For a held copy: an administrator puts it back in its place.

    State state() const {return now;}
    bool working() const {return now>=State::Downloading && now<=State::Restarting;}
    const Release &release() const {return latest;}
    const Place &where() const {return place;}
    QString problem() const {return trouble;}
    qint64 received() const {return got;}
    qint64 total() const {return latest.size;}
    double speed() const {return rate;} // Bytes per second.
    bool waiting() const {return retry.isActive();} // For the connection to come back.
    int percent() const;     // Of the download, or -1 when unknown.
    QString page() const;    // The release on the web.
    QString packageFile() const; // The verified package, for a Flatpak.

    // What the last start was, once: the version before an update, or the one that did not start.
    struct Outcome {QString updatedFrom,failed;};
    Outcome outcome() const {return last;}

    // For tests.
    static bool newer(const QString &candidate,const QString &current);
    static QByteArray listed(const QByteArray &sums,const QString &name);
    static QString folder(); // Downloads and notes between two starts.
    void setPause(int ms) {pause=ms;} // Between tries, instead of growing pauses.
    void setTrial(std::function<bool(const QString &program,const QStringList &arguments,QString *output)> trial) {tryOut=std::move(trial);}
signals:
    void changed();          // State or progress.
    void found();            // A new version, once for each.
    // Everything is in place. The receiver ends the event loop. Handover does the rest.
    void restarting();
private:
    void set(State state,const QString &problem={});
    void fail(const QString &problem);
    QNetworkReply *get(const QString &url,bool follow=true,qint64 from=0);
    // A small answer. `done` runs after a try through the system's proxy, if the first did not connect.
    void ask(const QString &url,bool follow,std::function<void(QNetworkReply *,QByteArray)> done);
    void throughProxy(const QUrl &url,std::function<void(bool)> then);
    void askWeb(bool asked);
    void answer(Release next,bool asked);
    void fetchSums();
    void fetchPackage();
    void later(const QString &problem);
    void verify();
    void unpack();
    void tryNew();
    void ready();
    void apply();
    void leave();
    QString partial() const;
    const Source source;
    const Place place;
    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    std::unique_ptr<QFile> file;
    QPointer<QProcess> process;
    std::function<bool()> permitted,idle;
    std::function<bool(const QString &,const QStringList &,QString *)> tryOut;
    QTimer ticks,settle,retry;
    QElapsedTimer clock;
    State now=State::Idle;
    Release latest;
    QByteArray expected;
    QString trouble,noticed;
    Outcome last;
    qint64 got=0,mark=0;
    double rate=0;
    qint64 due=0;            // Wall clock of the next look, so that sleep counts.
    int attempts=0,restarts=0,calm=0,pause=0;
    bool proxied=false,forced=false,placed=false;
    quint64 job=0; // Late answers of a cancelled job don't count.
};

// Ends an update when main() returns. Declared before everything that must let
// go of the profile, the ports and the windows, so that it runs after them: it
// starts the new version and waits until that has settled. If it does not, the
// earlier version goes back in place and starts again.
class Handover {
public:
    Handover()=default;
    ~Handover();
    Handover(const Handover &)=delete;
    Handover &operator=(const Handover &)=delete;
    // `hidden` starts it in the background, as at sign-in. Without `watch` it is not a new version.
    static void arm(const Update::Place &place,const QString &version,bool hidden,bool watch=true);
    static bool armed();
    // The new version: it is here, early in main(), and it runs well. False if
    // it comes so late that the earlier version is already on its way back.
    static bool arriving(int argc,char **argv);
    static bool arrived();
    static void settled();
    // Secrets that macOS would keep from the next version. See Secrets::carry().
    static void giveSecrets();
    static void takeSecrets();
    // Puts files back that an interrupted change left half done. True if it did.
    static bool recover();
    // The administrator's steps: --update-apply <package> <version> and --update-restore. -1 for anything else.
    static int run(int argc,char **argv);
    static void setPatience(int ms); // For tests. How long the new version may take to appear.
};
#ifdef Q_OS_MACOS
namespace MacUpdate {
// The place of an app that macOS runs from a random read-only folder, or the same path.
QString original(const QString &bundle);
// Whether the new app is intact and macOS will take it for the same app as the
// one that runs, so that it keeps its permissions and Keychain items.
bool sameIdentity(const QString &bundle,QString *why);
// Takes the ending app out of the Dock.
void leaveDock();
// Asks another process of this person to quit, as the Dock does. False when macOS knows no such app.
bool askToQuit(qint64 process);
}
#endif
}
