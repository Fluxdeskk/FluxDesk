#include "startup.h"
#include "desktopasks.h"
#include "teamunattended.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include "managed.h"
#include "model.h"
#include "virtualscreen.h"
#include <QSettings>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHostInfo>
#include <QFileInfo>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QFile>
#include <QFutureWatcher>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QtConcurrentRun>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <optional>
#include <string>
#ifdef Q_OS_WIN
#include <windows.h>
#include <appmodel.h>
#include <shlobj.h>
#endif
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#ifdef Q_OS_LINUX
#include "linuxseat.h"
#endif
#endif
#ifndef Q_OS_WIN
#include <sys/statvfs.h>
#endif

namespace flux::Startup {
namespace {
// The person's choice, and the copy that last added its entry by itself.
const char wantedKey[]="openAtSignIn",addedKey[]="openAtSignInFor";
}
#ifdef Q_OS_WIN
namespace {
// An entry under Run, which can pass --background. Task Manager and
// Settings, Apps, Startup keep the person's on or off under StartupApproved.
const wchar_t runKey[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t approvedRun[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
const wchar_t approvedFolder[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
std::wstring valueName() {return QCoreApplication::applicationName().toStdWString();}
QString command(const QString &program) {return "\""+QDir::toNativeSeparators(program)+"\" "+QString::fromLatin1(background);}
// The value under Run: nothing when there is none, an empty string when it is not plain text.
std::optional<QString> runValue() {
    const auto name=valueName();
    DWORD size=0;
    auto status=RegGetValueW(HKEY_CURRENT_USER,runKey,name.c_str(),RRF_RT_REG_SZ,nullptr,nullptr,&size);
    if (status==ERROR_FILE_NOT_FOUND) return std::nullopt;
    if (status!=ERROR_SUCCESS || size<sizeof(wchar_t) || size>65536) return QString();
    std::wstring text(size/sizeof(wchar_t),L'\0');
    status=RegGetValueW(HKEY_CURRENT_USER,runKey,name.c_str(),RRF_RT_REG_SZ,nullptr,text.data(),&size);
    return status==ERROR_SUCCESS?QString::fromWCharArray(text.c_str()):QString();
}
// Ours when it has this shape, whichever copy of this program it names.
bool ours(const QString &value) {
    const QString end="\" "+QString::fromLatin1(background);
    if (!value.startsWith('"') || !value.endsWith(end)) return false;
    const auto program=value.mid(1,value.size()-1-end.size());
    return !program.isEmpty() && !program.contains('"') &&
        !QFileInfo(program).fileName().compare(QFileInfo(QCoreApplication::applicationFilePath()).fileName(),Qt::CaseInsensitive);
}
// The first byte is odd while the person has the entry turned off.
bool off(const wchar_t *key,const std::wstring &name) {
    BYTE data[32]{};DWORD size=sizeof data;
    return RegGetValueW(HKEY_CURRENT_USER,key,name.c_str(),RRF_RT_REG_BINARY,nullptr,data,&size)==ERROR_SUCCESS && size>0 && (data[0]&1);
}
// Earlier versions put a shortcut in the Startup folder, which could not pass an argument.
QString shortcut() {
    PWSTR dir=nullptr;
    if (const auto found=SHGetKnownFolderPath(FOLDERID_Startup,0,nullptr,&dir);FAILED(found)) {
        qCWarning(lcAccess).noquote()<<"Could not find the Startup folder:"<<Log::systemError(found);
        return {};
    }
    const auto path=QDir(QString::fromWCharArray(dir)).filePath(QCoreApplication::applicationName()+".lnk");
    CoTaskMemFree(dir);
    return path;
}
bool oldShortcut(const QString &path) {
    return !path.isEmpty() && QFileInfo(path).isShortcut() &&
        QFileInfo(QFile::symLinkTarget(path))==QFileInfo(QCoreApplication::applicationFilePath());
}
void retire() {
    const auto path=shortcut();
    if (!oldShortcut(path)) return;
    QFile link(path);
    if (link.remove()) qCInfo(lcAccess)<<"The Startup folder shortcut of an earlier version gave way to an entry under Run.";
    else qCWarning(lcAccess).noquote()<<"Could not remove the startup shortcut"<<QDir::toNativeSeparators(path)+":"<<link.errorString();
}
}
bool turnedOffInSystem() {
    const auto name=valueName();
    if (off(approvedRun,name)) return true;
    // Also the shortcut of an earlier version, while it is still there.
    return oldShortcut(shortcut()) && off(approvedFolder,name+L".lnk");
}
bool enabled() {
    const auto now=runValue();
    return ((now && *now==command(QCoreApplication::applicationFilePath())) || (wanted() && forEveryone())) && !turnedOffInSystem();
}
bool forEveryone() {
    // The 64-bit view, as installers write it.
    wchar_t text[2048]{};
    DWORD size=sizeof(text);
    return RegGetValueW(HKEY_LOCAL_MACHINE,runKey,valueName().c_str(),RRF_RT_REG_SZ|RRF_SUBKEY_WOW6464KEY,nullptr,text,&size)==ERROR_SUCCESS &&
        QString::fromWCharArray(text)==command(QCoreApplication::applicationFilePath())+" "+QString::fromLatin1(everyone);
}
bool setForEveryone(bool on) {
    HKEY key=nullptr;
    auto status=RegOpenKeyExW(HKEY_LOCAL_MACHINE,runKey,0,KEY_SET_VALUE|KEY_WOW64_64KEY,&key);
    if (status==ERROR_SUCCESS) {
        const auto name=valueName();
        const auto text=(command(QCoreApplication::applicationFilePath())+" "+QString::fromLatin1(everyone)).toStdWString();
        status=on?RegSetValueExW(key,name.c_str(),0,REG_SZ,reinterpret_cast<const BYTE *>(text.c_str()),DWORD((text.size()+1)*sizeof(wchar_t))):RegDeleteValueW(key,name.c_str());
        RegCloseKey(key);
    }
    if (status==ERROR_SUCCESS || (!on && status==ERROR_FILE_NOT_FOUND)) return true;
    qCWarning(lcAccess).noquote()<<"Could not change the startup entry for everyone:"<<Log::systemError(status);
    return false;
}
bool setEnabled(bool on) {
    retire();
    const auto name=valueName();
    const auto now=runValue();
    const bool mine=now && ours(*now);
    if (now && !mine) qCWarning(lcAccess).noquote()<<"A startup entry that"<<QString::fromUtf8(brand::name)<<"did not write is named"
                                                  <<QString::fromStdWString(name)+","<<"so it stays as it is.";
    if (!on) {
        if (!now) return true;
        if (!mine) return false;
        const auto status=RegDeleteKeyValueW(HKEY_CURRENT_USER,runKey,name.c_str());
        if (status==ERROR_SUCCESS || status==ERROR_FILE_NOT_FOUND) return true;
        qCWarning(lcAccess).noquote()<<"Could not remove the startup entry:"<<Log::systemError(status);
        return false;
    }
    if (now && !mine) return false;
    const auto text=command(QCoreApplication::applicationFilePath());
    if (now!=text && !forEveryone()) {
        const auto data=text.toStdWString();
        const auto status=RegSetKeyValueW(HKEY_CURRENT_USER,runKey,name.c_str(),REG_SZ,data.c_str(),DWORD((data.size()+1)*sizeof(wchar_t)));
        if (status!=ERROR_SUCCESS) {
            qCWarning(lcAccess).noquote()<<"Could not add the startup entry:"<<Log::systemError(status);
            return false;
        }
    }
    // Windows settings ask the person when they turned it off there.
    if (turnedOffInSystem()) {
        qCInfo(lcAccess).noquote()<<"Windows startup settings have"<<QString::fromUtf8(brand::name)<<"turned off.";
        QDesktopServices::openUrl(QUrl("ms-settings:startupapps"));
        return false;
    }
    return enabled();
}
#elif defined(Q_OS_LINUX)
static QString shortcut() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation))
        .filePath("autostart/"+QCoreApplication::applicationName()+".desktop");
}
// `earlier` is what versions before --background wrote, which is ours to replace.
static QByteArray entry(bool earlier=false) {
    auto exe=program(); // An AppImage is somewhere else inside each time it runs.
    if (exe.contains('\n') || exe.contains('\r')) return {};
    exe.replace("%","%%").replace("\\","\\\\").replace("\"","\\\"").replace("$","\\$").replace("\x60","\\\x60");
    exe.replace("\\","\\\\");
    return ("[Desktop Entry]\nType=Application\nName="+QCoreApplication::applicationName()+
            "\nExec=\""+exe+"\""+(earlier?QString():" "+QString::fromLatin1(background))+"\nTerminal=false\n").toUtf8();
}
// Ours when it has this shape, whichever copy of this program it names. The folder of
// an unpacked archive has the version in its name, and a package is somewhere else.
static bool written(const QByteArray &data) {
    const auto head=("[Desktop Entry]\nType=Application\nName="+QCoreApplication::applicationName()+"\nExec=\"/").toUtf8();
    const QByteArray end("\nTerminal=false\n"),now=" "+QByteArray(background);
    if (!data.startsWith(head) || !data.endsWith(end)) return false;
    auto command=data.mid(head.size(),data.size()-head.size()-end.size());
    if (command.endsWith(now)) command.chop(now.size());
    return command.indexOf('"')==command.size()-1 && !command.contains('\n');
}
static QByteArray existing() {
    QFile file(shortcut());
    return file.open(QIODevice::ReadOnly) && file.size()>0 && file.size()<8192?file.readAll():QByteArray();
}
// Desktops turn an entry off by removing it, which the default respects.
bool turnedOffInSystem() {return false;}
bool enabled() {
    const auto data=entry();
    return !data.isEmpty() && existing()==data;
}
bool setEnabled(bool on) {
    const auto path=shortcut();
    const auto now=existing();
    const auto data=entry();
    const bool present=QFileInfo::exists(path) || QFileInfo(path).isSymLink();
    const bool ours=!data.isEmpty() && (now==data || now==entry(true) || written(now));
    if (present && !ours) qCWarning(lcAccess).noquote()<<"An autostart entry that"<<QString::fromUtf8(brand::name)<<"did not write is at"
                                                       <<path+","<<"so it stays as it is.";
    if (!on) {
        if (!present) return true;
        if (!ours) return false;
        QFile old(path);
        if (old.remove()) return true;
        qCWarning(lcAccess).noquote()<<"Could not remove the autostart entry"<<path+":"<<old.errorString();
        return false;
    }
    if (data.isEmpty() || (present && !ours)) return false;
    if (now==data) return true;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        qCWarning(lcAccess).noquote()<<"Could not create the folder"<<QFileInfo(path).absolutePath();
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size() || !file.commit()) {
        qCWarning(lcAccess).noquote()<<"Could not write the autostart entry"<<path+":"<<file.errorString();
        return false;
    }
    return enabled();
}
#endif
bool wanted() {return QSettings().value(wantedKey,true).toBool();}
void setWanted(bool on) {QSettings().setValue(wantedKey,on);}
bool choose(bool on) {
    setWanted(on);
    const bool ok=setEnabled(on);
    if (on && ok) QSettings().setValue(addedKey,program());
    return ok;
}
namespace {
// A copy in a temporary or read-only place, such as a disk image, a copy that
// macOS runs from a random place until it is moved, or an unpacked archive,
// would be gone or elsewhere at the next sign-in.
bool lasting() {
    const QFileInfo program(Startup::program());
    if (!program.isAbsolute()) return false;
    const auto temp=QFileInfo(QDir::tempPath()).canonicalFilePath();
    const auto here=program.canonicalFilePath();
    if (here.isEmpty() || (!temp.isEmpty() && here.startsWith(temp+"/"))) return false;
#ifndef Q_OS_WIN
    // The kernel's answer. QStorageInfo takes a Mac's sealed system volume for
    // the folder of any path that a firmlink leads to the data volume, as /Users.
    struct statvfs volume{};
    if (statvfs(QFile::encodeName(program.absolutePath()).constData(),&volume)==0 && (volume.f_flag & ST_RDONLY)) return false;
#endif
#ifdef Q_OS_MACOS
    // A copy that finds its libraries only through the shell's DYLD paths, as a
    // development build does, would not start from launchd. It also leaves the
    // entry of an installed copy alone.
    if (qEnvironmentVariableIsSet("DYLD_LIBRARY_PATH") || qEnvironmentVariableIsSet("DYLD_FALLBACK_LIBRARY_PATH")) return false;
#elif defined(Q_OS_WIN)
    // The MSIX package keeps its registry entries to itself.
    UINT32 length=0;
    if (GetCurrentPackageFullName(&length,nullptr)!=APPMODEL_ERROR_NO_PACKAGE) return false;
#elif defined(Q_OS_LINUX)
    if (QFile::exists("/.flatpak-info")) return false;
#endif
    return true;
}
}
QString program() {
    const auto self=QCoreApplication::applicationFilePath(),image=qEnvironmentVariable("APPIMAGE"),inside=qEnvironmentVariable("APPDIR");
    // A terminal that is an AppImage itself hands its own name on to all it starts.
    return image.isEmpty() || inside.isEmpty() || !self.startsWith(inside+"/")?self:image;
}
void reopen() {
    const auto program=Startup::program();
    bool ok;
#ifdef Q_OS_MACOS
    // As from the Finder, so that macOS counts the new one as itself and not as a part of this one.
    QDir bundle(QFileInfo(program).path());bundle.cdUp();bundle.cdUp();
    ok=bundle.dirName().endsWith(".app")?QProcess::startDetached("/usr/bin/open",{"-n",bundle.path()}):QProcess::startDetached(program,{});
#else
    ok=QProcess::startDetached(program,{});
#endif
    if (!ok) qCWarning(lcApp).noquote()<<"Could not open"<<program<<"again.";
}
void applyDefault() {
    if (!wanted() || !lasting() || enabled() || turnedOffInSystem()) return;
    const auto program=Startup::program();
    QSettings settings;
    // This copy added it before, so the person removed it since.
    if (settings.value(addedKey).toString()==program) return;
    if (!setEnabled(true)) return;
    settings.setValue(addedKey,program);
    qCInfo(lcAccess).noquote()<<QString::fromUtf8(brand::name)<<"now opens in the background when you sign in."
                              <<"Settings, Startup and sign-in turns that off.";
}

#if defined(Q_OS_WIN) || defined(FLUX_LOGIN_AGENT)
namespace {
#ifdef Q_OS_WIN
namespace Guard=Unattended;
bool installed(const Unattended::Status &now) {return now.running || now.silent || now.asleep;}
#else
namespace Guard=LoginWindow;
bool installed(const LoginWindow::Status &now) {return now.installed;}
#endif
// Whom it is for. Access for one visit is not something to ask an administrator about.
QList<Saved::Device> known() {
    auto result=Managed::personalAccess()?Saved::devices(true):QList<Saved::Device>();
    result.removeIf([](const Saved::Device &d){return d.until>0;});
    return result;
}
// Whether it is set up for this person, and for those who may connect now.
struct Compared {bool on=false,same=false;};
Compared compare(const decltype(Guard::status()) &now,const QList<Saved::Device> &allowed) {
    const auto entrance=Entrance::settings();
    const auto computer=TeamUnattended::enrollment();
#ifdef Q_OS_WIN
    const bool lessened=now.lessened; // Nobody may be left in it.
#else
    const bool lessened=false;
#endif
    return {installed(now) && now.ours && (lessened || !now.devices.isEmpty() || !now.entrance.isEmpty() || !now.team.isEmpty()),
            now.entrance==Unattended::mark(entrance) && now.team==(computer?computer->mark():QByteArray()) &&
            std::all_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return now.knows(d);})};
}
// Whoever may connect without asking can also reach this computer before
// anyone signs in. An administrator lets a copy of this app answer there,
// where only administrators can change it. See unattended.h and loginwindow.h.
class BeforeSignIn final : public QWidget {
public:
    BeforeSignIn(const Unattended::Settings &stream,std::function<void(bool)> service):stream(stream),service(std::move(service)) {
        auto *v=new QVBoxLayout(this);
        v->setContentsMargins(0,0,0,0);v->setSpacing(8);
        for (auto **l:{&about,&error}) {
            *l=new QLabel;(*l)->setWordWrap(true);(*l)->setFixedWidth(390);v->addWidget(*l);
        }
        about->setObjectName("beforeSignInAbout");error->setObjectName("beforeSignInError");
        auto *row=new QHBoxLayout;v->addLayout(row);
        set=new QPushButton;off=new QPushButton(tr("Turn off"));
        set->setObjectName("beforeSignIn");off->setObjectName("beforeSignInOff");
        for (auto *b:{set,off}) row->addWidget(b);
        row->addStretch();
#ifdef Q_OS_WIN
        const auto failed=tr("Could not set it up. Use the complete FluxDesk folder and approve the Windows prompt as an administrator.");
#elif defined(Q_OS_MACOS)
        const auto failed=tr("Could not set it up. Use the app from its folder, not the disk image, and enter an administrator's password.");
#else
        const auto failed=tr("Could not set it up. Use the complete FluxDesk folder and enter an administrator's password.");
#endif
        QObject::connect(set,&QPushButton::clicked,this,[this,failed]{
            change([stream=this->stream,allowed=known()]{return Guard::setUp(stream,allowed);},failed);
        });
        QObject::connect(off,&QPushButton::clicked,this,[this]{
            change([]{return Guard::turnOff();},tr("Could not turn it off. An administrator has to approve it."));
        });
        describe();
    }
private:
    void describe() {
        const auto now=Guard::status();
        const auto allowed=known();
        const auto entrance=Entrance::settings();
        const auto computer=TeamUnattended::enrollment();
        QStringList who;
        if (allowed.size()==1) who<<tr("your allowed device");
        else if (!allowed.isEmpty()) who<<tr("your %1 allowed devices").arg(allowed.size());
        if (entrance.open()) who<<tr("whoever may connect by address");
        if (computer) who<<tr("the people you chose in %1").arg(computer->title);
        const auto [on,same]=compare(now,allowed);
        error->hide();off->setVisible(installed(now));set->show();
        for (auto *b:{set,off}) b->setEnabled(true);
        set->setText(tr("Set up access before sign-in"));
#ifdef FLUX_LOGIN_AGENT
        const bool works=now.runs;
#else
        const bool works=true;
#endif
#ifdef Q_OS_WIN
        // Nobody knows whom it lets in. Both buttons go through an administrator and do not need its answer.
        if (now.silent || now.asleep) {
            about->setText(now.silent?tr("Access before sign-in is set up on this PC, but its service does not answer. It may still let in devices and passwords that were taken away. Turn it off or set it up again."):
                                      tr("Access before sign-in is set up on this PC, but its service does not run. Once it does, it goes by its last list. Turn it off or set it up again."));
            set->setText(tr("Set it up again"));set->setEnabled(!who.isEmpty());
            return;
        }
#endif
        if (on && works && now.current && same && !who.isEmpty()) {
#ifdef Q_OS_WIN
            const auto text=tr("Access before sign-in is on for %1. This PC can be reached after a restart, at the sign-in screen and while it is locked. "
                               "Windows still asks for a password there.");
#elif defined(Q_OS_MACOS)
            const auto text=tr("Access before sign-in is on for %1. This Mac can be reached while the login window shows, for example after you log out. "
                               "macOS still asks for a password there.");
#else
            const auto text=tr("Access before sign-in is on for %1. This computer can be reached after a restart and at the sign-in screen, "
                               "which still asks for a password.");
#endif
            about->setText(text.arg(who.join(", ")));
            set->hide();
        } else if (installed(now) && !now.ours) {
#ifdef Q_OS_WIN
            const bool computer=now.computer;
#else
            const bool computer=false;
#endif
            about->setText(computer?tr("An administrator set up access before sign-in for this whole computer. Whoever has the password they chose can connect at any time, and you see when someone does."):
                                    tr("Another account or edition of FluxDesk on this computer is set up for access before sign-in. Only one can be."));
            set->setText(tr("Use this account instead"));set->setEnabled(!who.isEmpty());
        } else if (who.isEmpty()) {
            about->setText(ready(now)+tr("To reach this computer before anyone signs in, first let someone connect without asking: allow a device, set a permanent "
                                         "password under Settings, Access, or turn on unattended support in Teams."));
            set->setEnabled(false);
#ifdef FLUX_LOGIN_AGENT
        } else if (on && !now.runs) {
            about->setText(tr("Access before sign-in is set up, but its service does not run. Update it to start it again."));
            set->setText(tr("Update access before sign-in"));
#endif
        } else if (on) {
            about->setText(!now.current?tr("Access before sign-in uses another version of FluxDesk. Update it to match this one."):
                           tr("Who may connect without asking changed. Update access before sign-in to match."));
            set->setText(tr("Update access before sign-in"));
        } else {
#ifdef Q_OS_WIN
            const auto text=tr("Whoever may connect without asking can also reach this PC after a restart, at the sign-in screen and while it is locked. "
                               "They see every display. Windows asks for an administrator once.");
#elif defined(Q_OS_MACOS)
            const auto text=tr("Whoever may connect without asking can also reach this Mac while the login window shows, for example after you log out "
                               "or after a restart without FileVault. They see every display. macOS asks for an administrator once.");
#else
            const auto text=tr("Whoever may connect without asking can also reach this computer after a restart and at the sign-in screen. "
                               "They see every display. This asks for an administrator once.");
#endif
            about->setText(ready(now)+text);
        }
#ifdef Q_OS_LINUX
        if (!who.isEmpty() && (installed(now)?now.ours:true) && (qgetenv("XDG_SESSION_TYPE")=="wayland" || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")))
            about->setText(about->text()+" "+tr("On this Wayland desktop it also answers while you are signed in, without asking anyone to pick a screen. "
                                              "It has the screens, the mouse and the keyboard, but no clipboard and no files."));
#endif
    }
    // The service of Windows also covers the displays for privacy mode, and the
    // one of Linux holds back the keyboard and mouse for it on Wayland.
    static QString ready(const decltype(Guard::status()) &now) {
#ifdef Q_OS_WIN
        return now.running && now.ours?tr("Privacy mode is set up. "):QString();
#elif defined(Q_OS_LINUX)
        return now.installed && now.ours && now.runs && DesktopAsks::here()?tr("Privacy mode is set up. "):QString();
#else
        Q_UNUSED(now);return {};
#endif
    }
    void change(std::function<Guard::Outcome()> work,const QString &failure) {
        for (auto *b:{set,off}) b->setEnabled(false);
        error->hide();about->setText(tr("Working. The system may ask for an administrator."));
        if (service) service(true);
        // The window may close before the system has its answer.
        auto *watcher=new QFutureWatcher<Guard::Outcome>(qApp);
        QObject::connect(watcher,&QFutureWatcherBase::finished,watcher,[this,watcher,failure,here=QPointer(this),done=service]{
            const auto result=watcher->result();
            watcher->deleteLater();
            if (done) done(false);
            if (!here) return;
            describe();
            if (result==Guard::Outcome::Done) return;
            error->setText(result==Guard::Outcome::Cancelled?tr("Nothing changed. The administrator prompt was cancelled."):failure);
            error->show();
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }
    Unattended::Settings stream;
    std::function<void(bool)> service;
    QLabel *about,*error;
    QPushButton *set,*off;
};
// Someone signed in to a workspace sees it too, once this computer answers it
// or while access from before goes on, which only this turns off.
bool offers(bool personal) {
    return (personal && Managed::personalAccess()) || TeamUnattended::enrollment() || installed(Guard::status());
}
}
#ifdef Q_OS_LINUX
bool atScreen() {return Seat::atScreen();}
#elif !defined(Q_OS_MACOS)
bool atScreen() {return true;} // One service of Windows answers for all of them.
#endif
bool accessDiffers() {
    const auto [on,same]=compare(Guard::status(),known());
    return on && !same;
}
#else
bool accessDiffers() {return false;}
#ifndef Q_OS_MACOS
bool atScreen() {return true;}
#endif
#endif
void settings(QWidget *parent,bool personal,const Unattended::Settings &stream,std::function<void(bool)> service) {
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Startup and sign-in"));
    auto *layout=new QVBoxLayout(&dialog);
    layout->setContentsMargins(22,22,22,22);layout->setSpacing(12);
    const auto product=QString::fromUtf8(brand::name);
    auto *login=new QCheckBox(tr("Open %1 when I sign in").arg(product));
    login->setObjectName("startOnLogin");
    login->setChecked(enabled());layout->addWidget(login);
    auto note=[&](const QString &text){
        auto *label=new QLabel(text);
        label->setWordWrap(true);label->setFixedWidth(390);layout->addWidget(label);
        return label;
    };
    note(tr("On unless you turn it off. %1 opens in the background in your signed-in account, "
         "so allowed devices can connect again after a restart.").arg(product)+
         (personal && Unattended::status().serving()?QString():" "+tr("Quitting the app stops saved connections.")));
    const QString failed=tr("Could not change startup. Check your computer’s startup or login items.");
#ifdef Q_OS_MACOS
    const QString system=tr("Turn %1 on in System Settings, General, Login Items.").arg(product);
#elif defined(Q_OS_WIN)
    const QString system=tr("Turn %1 on in Windows Settings, Apps, Startup.").arg(product);
#else
    const QString system=failed;
#endif
    auto *error=note(failed);
    error->setObjectName("startOnLoginError");
    error->hide();
    if (wanted() && !login->isChecked() && turnedOffInSystem()) {error->setText(system);error->show();}
    QObject::connect(login,&QCheckBox::clicked,&dialog,[=](bool on){
        const bool ok=choose(on);
        login->setChecked(enabled());
        error->setText(on && turnedOffInSystem()?system:failed);
        error->setVisible(!ok || login->isChecked()!=on);
    });
#ifdef Q_OS_WIN
    if (offers(personal) && QFile::exists(QCoreApplication::applicationDirPath()+"/FluxService.exe"))
        layout->addWidget(new BeforeSignIn(stream,service));
    if (personal) {
        if (windowsSecurityAvailable()) {
            auto *sas=new QCheckBox(tr("Allow Ctrl+Alt+Del with keyboard control"));
            sas->setChecked(QSettings().value("allowWindowsSecurity",false).toBool());
            layout->addWidget(sas);
            QObject::connect(sas,&QCheckBox::clicked,&dialog,[](bool on){
                QSettings().setValue("allowWindowsSecurity",on);
            });
        }
        if (const auto state=screenApproval();state!=ScreenApproval::NotNeeded) {
            auto *about=note({});
            auto *change=new QPushButton;
            change->setObjectName("virtualScreenApproval");
            layout->addWidget(change);
            auto show=[=](ScreenApproval now){
                const bool ready=now==ScreenApproval::Remembered;
                about->setText(ready?tr("Virtual screens open on this PC without asking for an administrator."):
                    tr("Adding a virtual screen needs an administrator on this PC. Approve it now to use virtual screens when nobody is here."));
                change->setText(ready?tr("Ask for an administrator each time"):tr("Set up virtual screens"));
                change->setProperty("ready",ready);change->setEnabled(true);
            };
            show(state);
            QObject::connect(change,&QPushButton::clicked,&dialog,[=]{
                const bool remember=!change->property("ready").toBool();
                change->setEnabled(false);error->hide();
                auto *work=new QFutureWatcher<bool>(change);
                QObject::connect(work,&QFutureWatcherBase::finished,change,[=]{
                    if (!work->result()) {
                        error->setText(remember?tr("Virtual screens were not set up. Approve the Windows prompt as an administrator."):
                            tr("Could not change the virtual screen setup."));
                        error->show();
                    }
                    show(screenApproval());work->deleteLater();
                });
                work->setFuture(QtConcurrent::run([remember]{return setScreenApproval(remember);}));
            });
        }
        QSettings desktop("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Terminal Server",QSettings::Registry64Format);
        const bool accepts=desktop.value("fDenyTSConnections",1).toInt()==0;
        note(accepts?tr("Windows Remote Desktop is enabled on this PC. It is another way to sign in from afar."):
            tr("Windows Remote Desktop is another way to sign in from afar, if your edition of Windows supports it."));
        auto *name=note(tr("PC name · %1").arg(QHostInfo::localHostName()));
        name->setTextFormat(Qt::PlainText);name->setTextInteractionFlags(Qt::TextSelectableByMouse);
        note(tr("On the other computer, save this name in Computers and choose Windows sign-in. Use a trusted network or VPN."));
        auto *open=new QPushButton(tr("Open Windows Remote Desktop settings"));
        layout->addWidget(open);
        QObject::connect(open,&QPushButton::clicked,&dialog,[=]{
            if (!QDesktopServices::openUrl(QUrl("ms-settings:remotedesktop"))) {
                error->setText(tr("Open Windows Settings → System → Remote Desktop."));error->show();
            }
        });
    }
#else
#ifdef Q_OS_MACOS
    if (offers(personal)) layout->addWidget(new BeforeSignIn(stream,service));
    note(QString(personal?"":tr("Only a signed-in account can be shared. "))+tr("The FileVault unlock screen after a restart is out of reach. "
         "Screen Sharing in System Settings, with Computers → Open VNC on the other computer, is another way to the login window. "
         "Use a trusted network or VPN."));
#else
    if (LoginWindow::available()) {
        if (offers(personal)) layout->addWidget(new BeforeSignIn(stream,service));
    } else note(tr("Only a signed-in session can be shared, as this copy of FluxDesk cannot install a system service here. "
                   "To reach the sign-in screen, use the remote login of your desktop environment over a trusted network or VPN."));
#endif
#ifdef Q_OS_LINUX
    if (QFile::exists("/.flatpak-info")) {
        login->setEnabled(false);
        note(tr("Use your desktop’s Startup Applications settings to start the Flatpak when you sign in."));
    }
#endif
#endif
    auto *done=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(done);
    QObject::connect(done,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    dialog.exec();
}
}
