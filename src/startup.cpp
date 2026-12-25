#include "startup.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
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
#ifdef Q_OS_MACOS
#include "loginwindow.h"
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
    return now && *now==command(QCoreApplication::applicationFilePath()) && !turnedOffInSystem();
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
    if (now!=text) {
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
    auto exe=QCoreApplication::applicationFilePath();
    if (exe.contains('\n') || exe.contains('\r')) return {};
    exe.replace("%","%%").replace("\\","\\\\").replace("\"","\\\"").replace("$","\\$").replace("\x60","\\\x60");
    exe.replace("\\","\\\\");
    return ("[Desktop Entry]\nType=Application\nName="+QCoreApplication::applicationName()+
            "\nExec=\""+exe+"\""+(earlier?QString():" "+QString::fromLatin1(background))+"\nTerminal=false\n").toUtf8();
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
    const bool ours=!data.isEmpty() && (now==data || now==entry(true));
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
namespace {
// A copy in a temporary or read-only place, such as a disk image, a copy that
// macOS runs from a random place until it is moved, an unpacked archive or an
// AppImage, would be gone or elsewhere at the next sign-in.
bool lasting() {
    const QFileInfo program(QCoreApplication::applicationFilePath());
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
    const auto image=qEnvironmentVariable("APPIMAGE");
    return image.isEmpty()?QCoreApplication::applicationFilePath():image;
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
    const auto program=QCoreApplication::applicationFilePath();
    QSettings settings;
    // This copy added it before, so the person removed it since.
    if (settings.value(addedKey).toString()==program) return;
    if (!setEnabled(true)) return;
    settings.setValue(addedKey,program);
    qCInfo(lcAccess).noquote()<<QString::fromUtf8(brand::name)<<"now opens in the background when you sign in."
                              <<"Settings, Startup and sign-in turns that off.";
}

#ifdef Q_OS_WIN
namespace {
// Devices that may connect before anyone signs in. Windows asks for an
// administrator, and FluxDesk copies itself to where only those can change it.
class BeforeSignIn final : public QWidget {
public:
    BeforeSignIn(const Unattended::Settings &stream,std::function<void(bool)> service):stream(stream),service(std::move(service)) {
        auto *v=new QVBoxLayout(this);
        v->setContentsMargins(0,0,0,0);v->setSpacing(8);
        for (auto **l:{&about,&error}) {
            *l=new QLabel;(*l)->setWordWrap(true);(*l)->setFixedWidth(390);v->addWidget(*l);
        }
        auto *row=new QHBoxLayout;v->addLayout(row);
        set=new QPushButton;off=new QPushButton(tr("Turn off"));
        set->setObjectName("beforeSignIn");off->setObjectName("beforeSignInOff");
        for (auto *b:{set,off}) row->addWidget(b);
        QObject::connect(set,&QPushButton::clicked,this,[this]{
            change([stream=this->stream,allowed=Saved::devices(true)]{return Unattended::setUp(stream,allowed);},
                   tr("Could not set it up. Use the complete FluxDesk folder and approve the Windows prompt as an administrator."));
        });
        QObject::connect(off,&QPushButton::clicked,this,[this]{
            change([]{return Unattended::turnOff();},tr("Could not turn it off. Approve the Windows prompt as an administrator."));
        });
        describe();
    }
private:
    void describe() {
        const auto now=Unattended::status();
        const auto allowed=Saved::devices(true);
        const bool all=std::all_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return now.devices.contains(d.key);});
        error->hide();off->setVisible(now.running);set->show();
        for (auto *b:{set,off}) b->setEnabled(true);
        if (now.ours && now.current && all && !allowed.isEmpty()) {
            about->setText(tr("Access before sign-in is on. %1 can reach this PC after a restart, at the sign-in screen and while it is locked. "
                                   "Windows still asks for a password there.").arg(allowed.size()==1?tr("Your allowed device"):tr("All %1 allowed devices").arg(allowed.size())));
            set->hide();
        } else if (now.serving() && !allowed.isEmpty()) {
            about->setText(!now.current?tr("Access before sign-in uses another version of FluxDesk. Update it to match this one."):
                           tr("A device you allowed is not part of access before sign-in yet. Update it to include every allowed device."));
            set->setText(tr("Update access before sign-in"));
        } else if (now.running && !now.ours) {
            about->setText(tr("Another account or edition of FluxDesk on this PC is set up for access before sign-in. Only one can be."));
            set->setText(tr("Use this account instead"));set->setEnabled(!allowed.isEmpty());
        } else if (allowed.isEmpty()) {
            about->setText(QString(now.ours?tr("Privacy mode is set up. "):"")+
                           tr("To reach this PC before anyone signs in, first allow a device. Connect from it once and check Always allow."));
            set->setText(tr("Set up access before sign-in"));set->setEnabled(false);
        } else {
            about->setText(QString(now.ours?tr("Privacy mode is set up. "):"")+tr("Allowed devices can also reach this PC after a restart, at the sign-in screen and while it is locked. "
                           "They see every display. Windows asks for an administrator once."));
            set->setText(tr("Set up access before sign-in"));
        }
    }
    void change(std::function<Unattended::Outcome()> work,const QString &failure) {
        for (auto *b:{set,off}) b->setEnabled(false);
        error->hide();about->setText(tr("Working. Windows may ask for an administrator."));
        service(true);
        // The window may close before Windows has its answer.
        auto *watcher=new QFutureWatcher<Unattended::Outcome>(qApp);
        QObject::connect(watcher,&QFutureWatcherBase::finished,watcher,[this,watcher,failure,here=QPointer(this),done=service]{
            const auto result=watcher->result();
            watcher->deleteLater();
            done(false);
            if (!here) return;
            describe();
            if (result==Unattended::Outcome::Done) return;
            error->setText(result==Unattended::Outcome::Cancelled?tr("Nothing changed. The Windows prompt was cancelled."):failure);
            error->show();
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }
    Unattended::Settings stream;
    std::function<void(bool)> service;
    QLabel *about,*error;
    QPushButton *set,*off;
};
}
#endif
#ifdef Q_OS_MACOS
namespace {
// Allowed devices at the login window. macOS asks for an administrator, who
// lets a copy of this app answer them there. See loginwindow.h.
class AtLoginWindow final : public QWidget {
public:
    explicit AtLoginWindow(const Unattended::Settings &stream):stream(stream) {
        auto *v=new QVBoxLayout(this);
        v->setContentsMargins(0,0,0,0);v->setSpacing(8);
        for (auto **l:{&about,&error}) {
            *l=new QLabel;(*l)->setWordWrap(true);(*l)->setFixedWidth(390);v->addWidget(*l);
        }
        error->setObjectName("loginWindowError");about->setObjectName("loginWindowAbout");
        auto *row=new QHBoxLayout;v->addLayout(row);
        set=new QPushButton;off=new QPushButton(tr("Turn off"));
        set->setObjectName("loginWindow");off->setObjectName("loginWindowOff");
        for (auto *b:{set,off}) row->addWidget(b);
        row->addStretch();
        QObject::connect(set,&QPushButton::clicked,this,[this]{
            change([stream=this->stream,allowed=Saved::devices(true)]{return LoginWindow::setUp(stream,allowed);},
                   tr("Could not set it up. Use the app from its folder, not the disk image, and enter an administrator's password."));
        });
        QObject::connect(off,&QPushButton::clicked,this,[this]{
            change([]{return LoginWindow::turnOff();},tr("Could not turn it off. Enter an administrator's password."));
        });
        describe();
    }
private:
    void describe() {
        const auto now=LoginWindow::status();
        const auto allowed=Saved::devices(true);
        const bool all=std::all_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return now.devices.contains(d.key);});
        error->hide();off->setVisible(now.installed);set->show();
        for (auto *b:{set,off}) b->setEnabled(true);
        const QString product=QString::fromUtf8(brand::name);
        if (now.ours && now.current && all && !allowed.isEmpty()) {
            about->setText(tr("Access at the login window is on. %1 can reach this Mac while the login window shows, "
                                   "for example after you log out. macOS still asks for a password there.")
                           .arg(allowed.size()==1?tr("Your allowed device"):tr("All %1 allowed devices").arg(allowed.size())));
            set->hide();
        } else if (now.installed && now.ours && !allowed.isEmpty()) {
            about->setText(!now.current?tr("Access at the login window uses another version of %1. Update it to match this one.").arg(product):
                           tr("A device you allowed is not part of access at the login window yet. Update it to include every allowed device."));
            set->setText(tr("Update access at the login window"));
        } else if (now.installed && !now.ours) {
            about->setText(tr("Another account or edition of %1 on this Mac is set up for access at the login window. Only one can be.").arg(product));
            set->setText(tr("Use this account instead"));set->setEnabled(!allowed.isEmpty());
        } else if (allowed.isEmpty()) {
            about->setText(tr("To reach this Mac at the login window, first allow a device. Connect from it once and check Always allow."));
            set->setText(tr("Set up access at the login window"));set->setEnabled(false);
        } else {
            about->setText(tr("Allowed devices can also reach this Mac while the login window shows, for example after you log out "
                           "or after a restart without FileVault. They see every display. macOS asks for an administrator once."));
            set->setText(tr("Set up access at the login window"));
        }
    }
    void change(std::function<LoginWindow::Outcome()> work,const QString &failure) {
        for (auto *b:{set,off}) b->setEnabled(false);
        error->hide();about->setText(tr("Working. macOS may ask for an administrator."));
        auto *watcher=new QFutureWatcher<LoginWindow::Outcome>(qApp);
        QObject::connect(watcher,&QFutureWatcherBase::finished,watcher,[this,watcher,failure,here=QPointer(this)]{
            const auto result=watcher->result();
            watcher->deleteLater();
            if (!here) return;
            describe();
            if (result==LoginWindow::Outcome::Done) return;
            error->setText(result==LoginWindow::Outcome::Cancelled?tr("Nothing changed. The administrator prompt was cancelled."):failure);
            error->show();
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }
    Unattended::Settings stream;
    QLabel *about,*error;
    QPushButton *set,*off;
};
}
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
        setWanted(on);
        const bool ok=setEnabled(on);
        if (on && ok) QSettings().setValue(addedKey,QCoreApplication::applicationFilePath());
        login->setChecked(enabled());
        error->setText(on && turnedOffInSystem()?system:failed);
        error->setVisible(!ok || login->isChecked()!=on);
    });
#ifdef Q_OS_WIN
    if (personal) {
        if (service && QFile::exists(QCoreApplication::applicationDirPath()+"/FluxService.exe"))
            layout->addWidget(new BeforeSignIn(stream,service));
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
    Q_UNUSED(service);
#ifdef Q_OS_MACOS
    if (personal) layout->addWidget(new AtLoginWindow(stream));
    note(QString(personal?"":tr("Only a signed-in account can be shared. "))+tr("The FileVault unlock screen after a restart is out of reach. "
         "Screen Sharing in System Settings, with Computers → Open VNC on the other computer, is another way to the login window. "
         "Use a trusted network or VPN."));
#else
    Q_UNUSED(personal);Q_UNUSED(stream);
    // Before sign-in only a privileged service could capture the screen, and this build has none here.
    note(tr("Only a signed-in session can be shared. The sign-in screen is out of reach. "
         "To reach it, use the remote login of your desktop environment over a trusted network or VPN."));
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
