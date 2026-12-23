#pragma once
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>

namespace flux {
// Lets programs on this computer use a microphone that arrives from the other
// computer as an input device. Made only when someone chooses it as the output
// of a received microphone, and only while that microphone plays.
//
// Linux with PulseAudio or PipeWire: pactl loads a null sink that FluxDesk
// plays into and a source that remaps its monitor, called "<app> microphone".
// macOS: the FluxDesk microphone driver (packaging/microphone), once an
// administrator installed it, has a feed device that FluxDesk plays into and
// a "FluxDesk Microphone" input. Windows has no such interface without a
// driver, so an installed virtual audio cable serves instead, as on macOS
// without the driver.
class VirtualMicrophone {
public:
    // Runs pactl with these arguments: what it printed, or nothing on failure.
    using Runner=std::function<std::optional<QByteArray>(const QStringList &)>;
    // The microphone output id that selects it.
    static constexpr char id[]="virtual-microphone";
    // Whether this computer can make one.
    static bool available();
    // Makes the source, or shares the one this program made. Null, with the
    // reason, when it cannot.
    static std::shared_ptr<VirtualMicrophone> acquire(QString *why=nullptr);
    // Removes a source that an earlier run left behind when it crashed. Runs
    // pactl only if a source may be left.
    static void cleanUp();
    // What other programs show, such as "FluxDesk microphone".
    static QString label();
    // For a virtual cable among the outputs on Windows or macOS, the name of
    // its recording side, which other programs choose as their microphone.
    static std::optional<QString> cableInput(const QString &output);
    // macOS: whether this output id (a CoreAudio device UID as miniaudio
    // stores it) is the feed of the installed microphone driver, and the
    // name of the input that other programs record from.
    static bool isFeed(const QByteArray &output);
    static QString driverInput();
    // macOS: whether the default input is that driver's microphone. Sending
    // it would return the other side's voice to them.
    static bool defaultInputIsDriver();
    // Tests replace pactl. An empty runner restores it.
    static void setRunner(Runner run);
    VirtualMicrophone(const VirtualMicrophone &)=delete;
    VirtualMicrophone &operator=(const VirtualMicrophone &)=delete;
    ~VirtualMicrophone();
    // The output id that plays into the source.
    QByteArray device() const;
private:
    VirtualMicrophone(QByteArray sinkModule,QByteArray sourceModule);
    const QByteArray sinkModule,sourceModule;
};
}
