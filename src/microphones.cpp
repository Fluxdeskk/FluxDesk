#include "microphones.h"
#include <QtEndian>
#include <QSettings>

namespace flux {
namespace {
// The setting as last read or chosen, -1 until then. Every microphone packet checks it.
std::atomic<int> echoSetting{-1};
}
Microphones::Microphones(bool hosting,const Config &cfg,Factory makeAudio)
    : host(hosting),allowed((cfg.viewerMic?FromViewer:0)|(cfg.hostMic?FromHost:0)),
      factory(std::move(makeAudio)),output(cfg.viewerMicOutput) {
    if (!factory) factory=[] {return std::make_unique<Audio>();};
}
Microphones::~Microphones() {stop();}

void Microphones::stop() {
    revoked=true;
    microphone.reset();closePlayback();echo.reset();
}
// A stream still playing into the virtual microphone would move to the
// speakers when its sink goes, so the stream goes first.
void Microphones::closePlayback() {
    playback.reset();virtualMic.reset();echo.reset();
}
void Microphones::revoke() {
    if (!host || revoked) return;
    stop();
    emit changed(false,false,true);
    // A legacy viewer ignores the extra offer bits and never opts in.
    if (generation) announce(Revoked);
}
void Microphones::announce(int flags) {
    QByteArray message(5,Qt::Uninitialized);
    qToBigEndian(generation,message.data());
    message[4]=char(flags);
    emit negotiate(message);
}
void Microphones::select(bool send,bool listen,QByteArray device) {
    if (host || revoked) return;
    wanted=allowed & ((send?FromViewer:0)|(listen?FromHost:0));
    if (!(wanted & FromViewer)) microphone.reset();
    if (!(wanted & FromHost) || output!=device) closePlayback();
    output=std::move(device);
    // Cancel locally before waiting for any network response.
    ++generation;
    emit changed(bool(microphone),bool(playback),false);
    announce(wanted);
}
bool Microphones::control(const QByteArray &message) {
    if (message.size()!=5) return false;
    auto serial=qFromBigEndian<quint32>(message.constData());
    const int flags=quint8(message[4]);
    if (!serial) return false;
    if (host) {
        if ((flags & ~allowed) || serial!=generation+1) return false;
        generation=serial;
        if (revoked) announce(Revoked);
        else announce(apply(flags));
        return true;
    }
    if (serial>generation) return false;
    if (flags==Revoked) {
        stop();emit changed(false,false,true);
        return true;
    }
    if (flags & ~allowed) return false;
    if (serial!=generation || revoked) return true;
    if (flags & ~wanted) return false;
    if (flags!=wanted) emit warning("The other computer could not open its microphone or audio output. Look at Settings, Camera, there.");
    const int active=apply(flags);
    wanted=active;
    if (active!=flags) select(active & FromViewer,active & FromHost,output);
    return true;
}
int Microphones::apply(int flags) {
    int send=host ? FromHost : FromViewer, listen=host ? FromViewer : FromHost;
    if (!(flags & send)) {microphone.reset();echo.reset();}
    else if (!microphone && VirtualMicrophone::defaultInputIsDriver())
        emit warning("The default input is the "+VirtualMicrophone::driverInput()+
                     ", which plays what the other side says. Choose your own microphone in System Settings → Sound.");
    else if (!microphone) {
        auto source=factory();
        const auto id=++captureId;
        if (source->microphone([this,id](QByteArray b){capture(std::move(b),id);})) microphone=std::move(source);
        else emit warning("Microphone unavailable. Check the default input and microphone permission.");
    }
    if (!(flags & listen)) closePlayback();
    else if (!playback) {
        // The other side's microphone as an input for programs here.
        std::shared_ptr<VirtualMicrophone> mic;
        QString why="Could not open the selected microphone output. Choose another device.";
        auto device=output;
        if (output==VirtualMicrophone::id) {
            device.clear();
            if (VirtualMicrophone::available()) {if ((mic=VirtualMicrophone::acquire(&why))) device=mic->device();}
            else if (const auto found=VirtualMicrophone::find()) device=found->id;
            else why="Programs here have no microphone that a viewer can speak into yet. Set it up in Settings, Camera.";
        }
        auto sink=factory();
        if ((output!=VirtualMicrophone::id || !device.isEmpty()) && sink->output(device)) {
            playback=std::move(sink);virtualMic=std::move(mic);
            unheard=output==VirtualMicrophone::id || VirtualMicrophone::isFeed(output);
        } else emit warning(why);
    }
    emit changed(bool(microphone),bool(playback),false);
    return (microphone?send:0)|(playback?listen:0);
}
void Microphones::capture(QByteArray pcm,quint64 source) {
    if (pcm.isEmpty() || pcm.size()>4096 || pcm.size()%2 || queued.load()>=3) return;
    ++queued;
    QMetaObject::invokeMethod(this,[this,source,time=micros(),pcm=std::move(pcm)]() mutable {
        --queued;
        if (!microphone || source!=captureId || micros()-time>40000) return;
        // Turned off in the menu while the microphone is open.
        if (echo && !echoCancellation()) echo.reset();
        if (echo) echo->nearEnd({reinterpret_cast<std::int16_t *>(pcm.data()),std::size_t(pcm.size()/2)});
        QByteArray packet(4,Qt::Uninitialized);
        qToBigEndian(generation,packet.data());
        packet.append(pcm);
        emit transmit(std::move(packet));
    },Qt::QueuedConnection);
}
bool Microphones::receive(QByteArray data) {
    if (data.size()<=4 || data.size()>4100 || data.size()%2 ||
        !(allowed & (host?FromViewer:FromHost))) return false;
    // The media lane may cross a stop, a device change or a revocation.
    if (playback && qFromBigEndian<quint32>(data.constData())==generation) {
        data.remove(0,4);
        // What the speakers here play is the echo that may reach the
        // microphone. Until something plays there is no echo, and the
        // microphone passes without the canceller's delay. A virtual
        // microphone plays to no speaker.
        if (!echo && microphone && !unheard && echoCancellation())
            echo=std::make_unique<EchoCanceller>();
        if (echo && !echoCancellation()) echo.reset();
        if (echo) echo->farEnd({reinterpret_cast<const std::int16_t *>(data.constData()),std::size_t(data.size()/2)});
        playback->play(data);
    }
    return true;
}
bool Microphones::echoCancellation() {
    int on=echoSetting.load();
    if (on<0) echoSetting=on=QSettings().value("echoCancellation",true).toBool();
    return on;
}
void Microphones::setEchoCancellation(bool on) {
    QSettings().setValue("echoCancellation",on);
    echoSetting=on;
}
}
