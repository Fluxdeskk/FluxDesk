#include "virtualmic.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <mutex>
#ifdef Q_OS_MACOS
#include <CoreAudio/AudioHardware.h>
#endif

namespace flux {
namespace {
std::mutex guard;
std::weak_ptr<VirtualMicrophone> shared;
VirtualMicrophone::Runner replaced;
constexpr char leftKey[]="virtualMicrophoneLoaded";

std::optional<QByteArray> pactl(const QStringList &arguments) {
    if (replaced) return replaced(arguments);
    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.start("pactl",arguments,QIODevice::ReadOnly);
    const auto command="pactl "+arguments.join(' ');
    if (!process.waitForStarted(2000)) {
        qCWarning(lcAudio).noquote()<<"Could not run"<<command+":"<<process.errorString();
        return std::nullopt;
    }
    // A sound server that does not answer must not hold up the session long.
    if (!process.waitForFinished(3000)) {
        process.kill();process.waitForFinished(1000);
        qCWarning(lcAudio).noquote()<<command<<"did not finish within 3 s and was stopped.";
        return std::nullopt;
    }
    if (process.exitStatus()!=QProcess::NormalExit || process.exitCode()) {
        const auto said=QString::fromLocal8Bit(process.readAllStandardError()).simplified().left(200);
        qCWarning(lcAudio).noquote()<<QString("%1 failed (%2)%3").arg(command,process.exitStatus()!=QProcess::NormalExit?
            QString("crashed"):QString("exit code %1").arg(process.exitCode()),said.isEmpty()?QString("."):": "+said);
        return std::nullopt;
    }
    return process.readAllStandardOutput();
}
// Names per program and edition, so that FluxDesk and FluxDesk Lite never
// remove each other's source.
QString base() {
    QString name;
    for (const QChar c:QCoreApplication::applicationName().toLower())
        name+=c.unicode()<128 && c.isLetterOrNumber()?c:QChar('_');
    while (name.contains("__")) name.replace("__","_");
    while (name.startsWith('_')) name.remove(0,1);
    while (name.endsWith('_')) name.chop(1);
    return name.isEmpty()?"fluxdesk":name;
}
QString sinkName() {return base()+"_mic_feed";}
QString sourceName() {return base()+"_mic";}
// A module index as pactl prints it, and nothing else.
std::optional<QByteArray> loaded(const std::optional<QByteArray> &printed) {
    if (!printed) return std::nullopt;
    const auto index=printed->trimmed();
    bool number=false;
    index.toUInt(&number);
    return number?std::optional(index):std::nullopt;
}
// Unloads modules of ours that are still loaded, the source before the sink
// that feeds it.
void removeLeft() {
    const auto list=pactl({"list","short","modules"});
    if (!list) return;
    QList<QByteArray> sources,sinks;
    for (const auto &line:list->split('\n')) {
        const auto fields=line.split('\t');
        if (fields.size()<3) continue;
        const auto words=fields[2].split(' ');
        if (fields[1]=="module-remap-source" && words.contains(("source_name="+sourceName()).toUtf8())) sources+=fields[0];
        if (fields[1]=="module-null-sink" && words.contains(("sink_name="+sinkName()).toUtf8())) sinks+=fields[0];
    }
    if (!sources.isEmpty() || !sinks.isEmpty())
        qCInfo(lcAudio)<<"Removing"<<sources.size()+sinks.size()<<"virtual microphone modules that an earlier run left loaded.";
    for (const auto &index:sources+sinks) pactl({"unload-module",QString::fromLatin1(index)});
}
}
bool VirtualMicrophone::available() {
    if (replaced) return true;
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    return !QStandardPaths::findExecutable("pactl").isEmpty();
#else
    return false;
#endif
}
QString VirtualMicrophone::label() {
    // Quotes would end the description in pactl's arguments.
    QString name=QCoreApplication::applicationName();
    name.remove('\'');name.remove('"');name.remove('\\');
    return (name.trimmed().isEmpty()?QString("FluxDesk"):name.trimmed())+" microphone";
}
std::shared_ptr<VirtualMicrophone> VirtualMicrophone::acquire(QString *why) {
    std::lock_guard lock(guard);
    if (auto mic=shared.lock()) return mic;
    const auto fail=[why](const QString &text) {
        if (why) *why=text;
        return std::shared_ptr<VirtualMicrophone>();
    };
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (!available()) return fail("A microphone for other apps needs pactl from PulseAudio or PipeWire.");
#else
    if (!available()) return fail("A microphone for other apps needs a virtual audio driver such as VB-CABLE or BlackHole.");
#endif
    removeLeft();
    // Remembered until both are gone, so that the next start removes what a crash left.
    QSettings().setValue(leftKey,true);
    const auto sink=loaded(pactl({"load-module","module-null-sink","sink_name="+sinkName(),"rate=48000","channels=1",
                                  QString("sink_properties=\"device.description='%1 feed'\"").arg(label())}));
    if (!sink) {
        QSettings().remove(leftKey);
        return fail("Could not create the "+label()+". Check that PulseAudio or PipeWire is running.");
    }
    const auto source=loaded(pactl({"load-module","module-remap-source","master="+sinkName()+".monitor",
                                    "source_name="+sourceName(),
                                    QString("source_properties=\"device.description='%1'\"").arg(label())}));
    if (!source) {
        pactl({"unload-module",QString::fromLatin1(*sink)});
        QSettings().remove(leftKey);
        return fail("Could not create the "+label()+". Check that PulseAudio or PipeWire is running.");
    }
    std::shared_ptr<VirtualMicrophone> mic(new VirtualMicrophone(*sink,*source));
    qCInfo(lcAudio).noquote()<<QString("Created the %1 for other apps (PulseAudio modules %2 and %3).")
        .arg(label(),QString::fromLatin1(*sink),QString::fromLatin1(*source));
    shared=mic;
    return mic;
}
void VirtualMicrophone::cleanUp() {
    std::lock_guard lock(guard);
    if (shared.lock() || !QSettings().value(leftKey,false).toBool()) return;
    if (available()) removeLeft();
    QSettings().remove(leftKey);
}
std::optional<QString> VirtualMicrophone::cableInput(const QString &output) {
    // VB-Audio cables play into "… Input" and record from "… Output".
    // BlackHole and Soundflower use one name for both sides.
    const int input=output.lastIndexOf("Input");
    if (input>=0 && (output.startsWith("CABLE",Qt::CaseInsensitive) || output.contains("VB-Audio",Qt::CaseInsensitive) ||
                     output.startsWith("VoiceMeeter",Qt::CaseInsensitive)))
        return QString(output).replace(input,5,"Output");
    if (output.startsWith("BlackHole",Qt::CaseInsensitive) || output.startsWith("Soundflower",Qt::CaseInsensitive)) return output;
    return std::nullopt;
}
// The UIDs that packaging/microphone.cmake gives the driver's devices.
static QByteArray driverUid() {return QByteArray(brand::id)+".microphone";}
bool VirtualMicrophone::isFeed(const QByteArray &output) {
#ifdef Q_OS_MACOS
    // miniaudio keeps the UID as a C string at the start of the device id.
    const auto uid=driverUid()+".feed";
    return output.size()>uid.size() && output.startsWith(uid) && output.at(uid.size())=='\0';
#else
    Q_UNUSED(output);
    return false;
#endif
}
QString VirtualMicrophone::driverInput() {return QString::fromUtf8(brand::name)+" Microphone";}
bool VirtualMicrophone::defaultInputIsDriver() {
#ifdef Q_OS_MACOS
    AudioObjectID device=kAudioObjectUnknown;
    UInt32 size=sizeof device;
    const AudioObjectPropertyAddress input{kAudioHardwarePropertyDefaultInputDevice,kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject,&input,0,nullptr,&size,&device) || device==kAudioObjectUnknown)
        return false;
    CFStringRef uid=nullptr;
    size=sizeof uid;
    const AudioObjectPropertyAddress name{kAudioDevicePropertyDeviceUID,kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(device,&name,0,nullptr,&size,&uid) || !uid) return false;
    const bool ours=QString::fromCFString(uid)==QString::fromUtf8(driverUid());
    CFRelease(uid);
    return ours;
#else
    return false;
#endif
}
void VirtualMicrophone::setRunner(Runner run) {
    std::lock_guard lock(guard);
    replaced=std::move(run);
}
VirtualMicrophone::VirtualMicrophone(QByteArray sink,QByteArray source)
    : sinkModule(std::move(sink)),sourceModule(std::move(source)) {}
VirtualMicrophone::~VirtualMicrophone() {
    std::lock_guard lock(guard);
    pactl({"unload-module",QString::fromLatin1(sourceModule)});
    pactl({"unload-module",QString::fromLatin1(sinkModule)});
    QSettings().remove(leftKey);
}
QByteArray VirtualMicrophone::device() const {return "pulse:"+sinkName().toUtf8();}
}
