// Opening at sign-in on macOS and Linux. HOME, XDG_CONFIG_HOME and the
// settings point to a temporary folder, and this check refuses to run from an
// app bundle, so it never registers a login item, LaunchAgent or autostart
// entry for the account.
#include "startup.h"
#include "brandinfo.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cstdio>
#include <stdexcept>

namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
}
bool write(const QString &path,const QByteArray &data) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly|QIODevice::Truncate) && file.write(data)==data.size();
}
}

int main(int argc,char **argv) {
#ifdef Q_OS_WIN
    // Windows writes under the account's real Run key, so this check stays off there.
    Q_UNUSED(argc);Q_UNUSED(argv);
    std::puts("Skipped on Windows.");
    return 0;
#else
    QTemporaryDir root;
    if (!root.isValid()) return 2;
    // Before Qt or the system read any location.
    qputenv("HOME",root.path().toUtf8());
    qputenv("XDG_CONFIG_HOME",(root.path()+"/config").toUtf8());
    // A development build's library paths keep the default off. This check has its libraries already.
    qunsetenv("DYLD_LIBRARY_PATH");qunsetenv("DYLD_FALLBACK_LIBRARY_PATH");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,root.path()+"/settings");
    QCoreApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("StartupCheck");
    try {
        const auto program=QCoreApplication::applicationFilePath();
        // An app bundle would remove a real login item through SMAppService.
        check(!program.contains(".app/Contents/MacOS/") && QDir::homePath()==root.path(),"not isolated");
#ifdef Q_OS_MACOS
#ifdef FLUX_LITE
        const auto label=QString::fromUtf8(flux::brand::id)+"Lite";
#else
        const auto label=QString::fromUtf8(flux::brand::id);
#endif
        const auto path=root.path()+"/Library/LaunchAgents/"+label+".plist";
#else
        const auto path=root.path()+"/config/autostart/StartupCheck.desktop";
#endif
        using namespace flux::Startup;
        check(!enabled() && !QFile::exists(path),"enabled before");
        check(setEnabled(true) && enabled() && QFile::exists(path),"turn on");
        const auto entry=read(path);
        check(setEnabled(true) && read(path)==entry,"turn on again");
#ifdef Q_OS_MACOS
        check(entry.contains("<key>Label</key><string>"+label.toUtf8()+"</string>") && entry.contains("<key>RunAtLoad</key><true/>")
              && entry.contains("<string>Aqua</string>"),"agent keys");
        // The system's own parser has to agree, when it is there.
        if (QFile::exists("/usr/bin/plutil")) {
            QProcess lint;
            lint.start("/usr/bin/plutil",{"-lint",path});
            check(lint.waitForFinished(10000) && lint.exitCode()==0,"plist syntax");
            auto extract=[&](const QString &key){
                QProcess read;
                read.start("/usr/bin/plutil",{"-extract",key,"raw","-o","-",path});
                return read.waitForFinished(10000) && read.exitCode()==0?QString::fromUtf8(read.readAllStandardOutput()).trimmed():QString();
            };
            check(extract("ProgramArguments.0")==program,"program path");
            check(extract("ProgramArguments.1")==background && extract("ProgramArguments").toInt()==2,"started in the background");
            check(extract("KeepAlive.Crashed")=="true" && extract("KeepAlive")=="Crashed","restarted after a crash only");
        }
        // What versions before --background wrote. It is ours to replace and remove.
        const QByteArray tail="<string>"+QByteArray(background)+"</string></array>";
        auto earlier=entry;
        earlier.replace("</string>"+tail,"</string></array>");
        earlier.replace("  <key>KeepAlive</key><dict><key>Crashed</key><true/></dict>\n","");
#else
        const auto lines=QString::fromUtf8(entry).split('\n');
        check(lines.value(0)=="[Desktop Entry]" && lines.contains("Type=Application") && lines.contains("Terminal=false")
              && lines.contains("Exec=\""+program+"\" "+background),"autostart entry");
        auto earlier=entry;
        earlier.replace("\" "+QByteArray(background)+"\n","\"\n");
#endif
        check(earlier!=entry && write(path,earlier) && !enabled(),"earlier entry");
        check(setEnabled(true) && read(path)==entry,"replace earlier entry");
        check(write(path,earlier) && setEnabled(false) && !QFile::exists(path),"remove earlier entry");
        check(setEnabled(true) && read(path)==entry,"turn on after earlier entry");
        check(setEnabled(false) && !enabled() && !QFile::exists(path),"turn off");
        // A file someone else put there is neither replaced nor removed.
        const QByteArray foreign="not ours\n";
        check(write(path,foreign) && !enabled(),"foreign file");
        check(!setEnabled(true) && !setEnabled(false) && read(path)==foreign,"foreign file kept");
        QFile::remove(path);
        // An entry of an earlier copy in another place is ours to replace and remove.
        auto moved=entry;
#ifdef Q_OS_MACOS
        moved.replace(program.toHtmlEscaped().toUtf8(),"/Applications/Old copy.app/Contents/MacOS/FluxDesk");
#else
        moved.replace(program.toUtf8(),"/home/someone/FluxDesk-1.0.1-lite-linux-aarch64/bin/FluxDesk");
#endif
        check(moved!=entry && write(path,moved) && !enabled(),"moved copy");
        check(setEnabled(true) && read(path)==entry,"replace moved copy");
        check(write(path,moved) && setEnabled(false) && !QFile::exists(path),"remove moved copy");
#ifdef Q_OS_LINUX
        // One that a person changed stays as it is.
        for (const auto &changed:{moved+"X-GNOME-Autostart-enabled=false\n",QByteArray(moved).replace(" "+QByteArray(background)," --quiet"),
                                  QByteArray(moved).replace("Terminal=false","Terminal=true"),QByteArray(moved).replace("Exec=\"","Exec=nice \"")})
            check(changed!=moved && write(path,changed) && !setEnabled(true) && !setEnabled(false) && read(path)==changed,"changed by a person");
        QFile::remove(path);
#endif
        // On by default: a launch adds the entry once, for this copy.
        QSettings settings;
        check(setEnabled(false) && wanted() && !settings.contains("openAtSignIn"),"wanted by default");
#ifdef Q_OS_MACOS
        // Not for a development build that needs the shell's library paths.
        qputenv("DYLD_FALLBACK_LIBRARY_PATH","/opt/example/lib");
        applyDefault();
        qunsetenv("DYLD_FALLBACK_LIBRARY_PATH");
        check(!QFile::exists(path) && !QSettings().contains("openAtSignInFor"),"development build");
#endif
        applyDefault();
        check(enabled() && read(path)==entry && QSettings().value("openAtSignInFor").toString()==program,"added by default");
        applyDefault();
        check(read(path)==entry,"added again");
        // Removed in the desktop's or system's own settings, it stays removed.
        check(QFile::remove(path) && (applyDefault(),!QFile::exists(path)),"removed by the person");
#ifdef Q_OS_MACOS
        // An entry for another copy, which the person opened last, follows this one.
        check(write(path,moved) && (QSettings().setValue("openAtSignInFor","/Applications/Old copy.app/Contents/MacOS/FluxDesk"),true)
              && (applyDefault(),read(path)==entry),"follows a moved copy");
#endif
        // An entry of an earlier version moves to the current form.
        QSettings().remove("openAtSignInFor");
        check(write(path,earlier) && (applyDefault(),read(path)==entry),"earlier entry by default");
        // Turned off here, it is neither added nor kept.
        setWanted(false);
        QSettings().remove("openAtSignInFor");
        check(setEnabled(false) && (applyDefault(),!QFile::exists(path)) && !wanted(),"turned off");
        // A file someone else put there stays as it is.
        setWanted(true);
        check(write(path,foreign) && (applyDefault(),read(path)==foreign),"foreign file kept by default");
        QFile::remove(path);
        check(QDir(root.path()).entryList(QDir::NoDotAndDotDot|QDir::AllEntries|QDir::Hidden).size()<=2,"unexpected files");
    } catch (const std::exception &e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
    std::puts("Opening at sign-in passed");
    return 0;
#endif
}
