// The Windows side of the session printer: the built-in Microsoft Print to
// PDF driver writes each job to a file in a folder of this user, and FluxDesk
// takes the file from there. No driver of our own is installed. Only Qt is
// used here, so the tests run it on every system, but only Windows uses it.
#include "printqueue.h"
#include "log.h"
#include "printing.h"
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QRegularExpression>
#include <QStringEncoder>
#ifdef _WIN32
#include <windows.h>
#endif

namespace flux {
namespace {
constexpr int pollMs=500;
constexpr int patience=20; // Looks at an unchanged file that is not a whole PDF yet.
// A PowerShell string literal. Doubling is how such a string holds a quote,
// and PowerShell takes typographic single quotes for quotes as well.
QString quoted(QString text) {
    text.removeIf([](QChar c){return c.category()==QChar::Other_Control;});
    // PowerShell takes typographic quotes for plain ones. Those go by number.
    text.replace('\'',"''");
    // What the input reads depends on the code page beyond ASCII, so those
    // characters go by their number: ('FluxDesk '+[char]8211+' Office').
    QString safe;
    bool plain=true;
    for (const QChar c:std::as_const(text)) {
        if (c.unicode()<128) safe+=c;
        else {plain=false;safe+="'+[char]"+QString::number(c.unicode())+"+'";}
    }
    return plain?"'"+safe+"'":"('"+safe+"')";
}
// From the system rather than the environment, which another program of this
// account could change before an elevated start. Other systems only test it.
QString systemFolder() {
#ifdef _WIN32
    wchar_t path[MAX_PATH];
    const UINT length=GetSystemDirectoryW(path,MAX_PATH);
    if (length && length<MAX_PATH) return QString::fromWCharArray(path,int(length));
    qCWarning(lcPrint).noquote()<<"Could not find the system folder for PowerShell:"<<Log::systemError(qint64(GetLastError()));
    return {};
#else
    return QStringLiteral("C:\\Windows\\System32");
#endif
}
// The script goes in through standard input, so it needs no quoting on the
// command line, and security software can read what runs. A command needs no
// exception from the rules for script files either. PowerShell takes this input
// line by line, so it is one line. See quoted() for what is not ASCII.
QueueCommand powershell(QString script) {
    const auto folder=systemFolder();
    script.replace('\n',";  ");
    return {folder.isEmpty()?QString():folder+"\\WindowsPowerShell\\v1.0\\powershell.exe",
            {"-NoLogo","-NoProfile","-NonInteractive","-Command","-"},script.toLatin1()+"\n\n"};
}
}
QueueSpec windowsQueue(const QString &viewer,const QString &folder,const QString &tag) {
    QueueSpec spec;
    spec.kind=QueueSpec::Windows;spec.tag=tag;
    spec.name=QString::fromUtf8("FluxDesk – ")+viewerLabel(viewer);
    spec.description=spec.name;
    spec.location="FluxDesk session";
    spec.port=QDir::toNativeSeparators(QDir(folder).filePath("fluxdesk-"+tag+".pdf"));
    if (tag.size()!=8 || folder.isEmpty()) spec.name.clear();
    return spec;
}
QList<QueueCommand> windowsCommands(const QueueSpec &spec,bool add) {
    // Get-Printer and Remove-Printer take -Name as a pattern, so printers
    // and ports are found by exact name instead.
    const auto names=QString("$name=%1\n$port=%2\n"
                             "function Find-Printer { Get-Printer | Where-Object { $_.Name -ceq $name } }\n"
                             "function Find-Port { Get-PrinterPort | Where-Object { $_.Name -ceq $port } }\n").arg(quoted(spec.name),quoted(spec.port));
    if (add) return {powershell(
        "$ErrorActionPreference='Stop'\n"+names+
        // Never take over a printer that someone else added, in any case.
        QString("if (Get-Printer | Where-Object { $_.Name -eq $name }) { exit %1 }\n"
                "try {\n"
                "  Add-PrinterPort -Name $port\n"
                "  Add-Printer -Name $name -DriverName 'Microsoft Print To PDF' -PortName $port -Comment %2 -Location %3\n"
                "} catch {\n"
                "  Find-Printer | Remove-Printer -ErrorAction SilentlyContinue\n"
                "  Find-Port | Remove-PrinterPort -ErrorAction SilentlyContinue\n"
                "  if (\"$($_.FullyQualifiedErrorId) $($_.Exception.HResult)\" -match '0x80070005|-2147024891') { exit %4 }\n"
                "  [Console]::Error.WriteLine($_.Exception.Message)\n"
                "  exit 1\n"
                "}\n").arg(QString::number(QueueExists),quoted(spec.description),quoted(spec.location),QString::number(QueueForbidden)))};
    // Jobs still in the queue go first, then the printer, then its port,
    // which the spooler can hold for a moment after the printer is gone.
    return {powershell(
        "$ErrorActionPreference='SilentlyContinue'\n"+names+
        QString("foreach ($printer in @(Find-Printer)) { Get-PrintJob -PrinterObject $printer | Remove-PrintJob; $printer | Remove-Printer }\n"
                "for ($i=0; $i -lt 20; $i++) { Find-Port | Remove-PrinterPort; if (-not (Find-Port)) { break }; Start-Sleep -Milliseconds 250 }\n"
                "if (Find-Printer) { exit %1 }\n"
                "if (Find-Port) { exit %2 }\n"
                "exit 0\n").arg(QString::number(QueueRemains),QString::number(PortRemains)))};
}
QString spoolFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("Printing");
}
bool spoolPort(const QString &port,const QString &tag,const QString &folder) {
    static const QRegularExpression hex("^[0-9a-f]{8}$");
    const QFileInfo file(QDir::fromNativeSeparators(port)),parent(file.path()),expected(QDir::fromNativeSeparators(folder));
    if (port.isEmpty() || folder.isEmpty() || !hex.match(tag).hasMatch() || file.fileName()!="fluxdesk-"+tag+".pdf") return false;
#ifdef _WIN32
    constexpr auto sensitivity=Qt::CaseInsensitive;
#else
    constexpr auto sensitivity=Qt::CaseSensitive;
#endif
    if (QDir::cleanPath(parent.absoluteFilePath()).compare(QDir::cleanPath(expected.absoluteFilePath()),sensitivity)) return false;
    return !expected.exists() || parent.canonicalFilePath().compare(expected.canonicalFilePath(),sensitivity)==0;
}
void purgeSpool(const QString &port) {
    // Only the files of a session printer in the spool folder, whatever a
    // record in the settings says.
    static const QRegularExpression own("^fluxdesk-([0-9a-f]{8})\\.pdf$"),part("^fluxdesk-[0-9a-f]{8}\\.pdf\\.[0-9]{1,9}\\.part$");
    const QFileInfo file(QDir::fromNativeSeparators(port));
    const auto match=own.match(file.fileName());
    if (!match.hasMatch() || !spoolPort(port,match.captured(1),spoolFolder())) return;
    QFile::remove(file.filePath());
    QDir folder(file.path());
    for (const auto &name:folder.entryList({file.fileName()+".*.part"},QDir::Files|QDir::Hidden))
        if (part.match(name).hasMatch()) folder.remove(name);
}

SpoolFolder::SpoolFolder(const QString &port,QObject *parent) : QObject(parent),port(QDir::fromNativeSeparators(port)),limit(printLimit) {
    timer.setInterval(pollMs);
    connect(&timer,&QTimer::timeout,this,&SpoolFolder::scan);
    connect(&watcher,&QFileSystemWatcher::directoryChanged,this,&SpoolFolder::scan);
}
SpoolFolder::~SpoolFolder() {purgeSpool(port);}
void SpoolFolder::start() {
    // Whatever is there was never meant for this session.
    purgeSpool(port);
    watcher.addPath(QFileInfo(port).path());
    timer.start();
}
bool SpoolFolder::take(QByteArray &pdf) {
    if (done.empty()) return false;
    pdf=std::move(done.front());done.pop_front();
    return true;
}
void SpoolFolder::scan() {
    // The spooler keeps the file open while the driver writes, and the
    // rename fails until it lets go. A new file then starts the next job.
    if (QFileInfo::exists(port)) {
        const auto part=port+QString(".%1.part").arg(++serial);
        if (QFile::rename(port,part)) parts.push_back({part});
    }
    QStringList problems;
    const auto before=done.size();
    for (auto it=parts.begin();it!=parts.end();) {
        const QFileInfo info(it->path);
        const auto size=info.exists()?info.size():-1;
        if (size<0) {it=parts.erase(it);continue;}
        if (size>limit) {
            qCWarning(lcPrint).noquote()<<QString("Dropped a printed document of %1, larger than the limit of %2.")
                .arg(Log::size(size),Log::size(limit));
            QFile::remove(it->path);it=parts.erase(it);
            problems.append(QStringLiteral("A document printed here is larger than 20 MiB and was not sent."));
            continue;
        }
        // Read only what has stopped growing. A rename can also succeed while
        // the spooler still writes, so the file must end like a whole PDF.
        if (size!=it->size) {it->size=size;it->still=0;++it;continue;}
        QFile file(it->path);
        auto data=file.open(QIODevice::ReadOnly)?file.read(limit+1):QByteArray();
        const auto unreadable=file.isOpen()?QString():file.errorString();
        file.close();
        const bool whole=data.size()==size && data.startsWith("%PDF-") && data.right(1024).contains("%%EOF");
        if (!whole && ++it->still<patience) {++it;continue;}
        QFile::remove(it->path);it=parts.erase(it);
        if (whole) done.push_back(std::move(data));
        else {
            qCWarning(lcPrint).noquote()<<QString("Dropped a printed document of %1 that was still not a complete PDF after %2 checks%3.")
                .arg(Log::size(size)).arg(patience).arg(unreadable.isEmpty()?QString():": "+unreadable);
            problems.append(QStringLiteral("A document printed here was not a complete PDF and was not sent."));
        }
    }
    // Only now, since a receiver may end the printer and this with it.
    QPointer<SpoolFolder> alive(this);
    for (const auto &problem:problems) {
        emit skipped(problem);
        if (!alive) return;
    }
    if (done.size()>before) emit ready();
}
}
