// What a Linux computer plays, as a viewer hears it. PipeWire and its PulseAudio
// server run for this test alone, with outputs that lead nowhere, so nothing is
// heard and nothing of this computer is recorded. Skipped where they are missing.
// By hand, with PulseAudio itself: FluxSoundCheck --server pulseaudio ARGUMENTS...
#include "linuxsound.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cmath>
#include <deque>
#include <mutex>
#include <stdexcept>
using namespace flux;
static void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
template<class F> static bool until(int ms,F done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {if (clock.elapsed()>ms) return false;QCoreApplication::processEvents(QEventLoop::AllEvents,5);QThread::msleep(5);}
    return true;
}
static QByteArray tone(double hertz,int channels,double from,double seconds,double loud=.25) {
    const int frames=int(seconds*48000);
    QByteArray pcm(frames*channels*2,Qt::Uninitialized);
    auto *to=reinterpret_cast<qint16 *>(pcm.data());
    for (int i=0;i<frames;++i) for (int c=0;c<channels;++c) *to++=qint16(32767*loud*std::sin(2*M_PI*hertz*(from+i/48000.)));
    return pcm;
}
// The last half second that was heard, and how loud a tone is in it: 1 for full.
static std::mutex mutex;
static QByteArray heard;
static qint64 total=0;
static void hear(const QByteArray &pcm) {
    std::lock_guard lock(mutex);
    heard.append(pcm);total+=pcm.size();
    if (heard.size()>96000) heard.remove(0,heard.size()-96000);
}
static double loud(double hertz) {
    std::lock_guard lock(mutex);
    const auto *pcm=reinterpret_cast<const qint16 *>(heard.constData());
    const int frames=int(heard.size()/4);
    if (frames<12000) return 0;
    double a=0,b=0;
    for (int i=0;i<frames;++i) {
        // A window keeps the edges of one tone out of the others.
        const double w=.5-.5*std::cos(2*M_PI*i/frames),v=pcm[i*2]/32768.*w;
        a+=v*std::cos(2*M_PI*hertz*i/48000);b+=v*std::sin(2*M_PI*hertz*i/48000);
    }
    return 4*std::hypot(a,b)/frames;
}
static void forget() {std::lock_guard lock(mutex);heard.clear();}
struct Server {
    QProcess process;
    explicit Server(const QString &program,const QStringList &arguments={}) {
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(program,arguments);
        check(process.waitForStarted(5000),program+" does not start");
    }
    ~Server() {process.terminate();if (!process.waitForFinished(2000)) {process.kill();process.waitForFinished(2000);}}
};
static bool pactl(const QStringList &arguments,QByteArray *said=nullptr) {
    QProcess p;
    p.start("pactl",arguments);
    const bool ok=p.waitForFinished(5000) && !p.exitCode();
    if (said) *said=p.readAll();
    return ok;
}
// Another program that plays one tone for as long as it lives.
struct Program {
    QProcess process;
    Program(const QString &output,double hertz) {
        process.start("pacat",{"--playback","--format=s16le","--rate=48000","--channels=2","--latency-msec=60","--device="+output,"--stream-name=A program"});
        check(process.waitForStarted(5000),"pacat does not start");
        process.write(tone(hertz,2,0,40));
    }
    ~Program() {process.kill();process.waitForFinished(2000);}
};
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto other=app.arguments().value(1)=="--server"?app.arguments().mid(2):QStringList();
    const auto serve=[&]{return other.isEmpty()?std::make_unique<Server>("pipewire-pulse"):std::make_unique<Server>(other.first(),other.mid(1));};
    if (other.isEmpty()) for (const auto *program:{"pipewire","wireplumber","pipewire-pulse","pactl","pacat"})
        if (QStandardPaths::findExecutable(program).isEmpty()) {qInfo().noquote()<<"Skipped: this system has no"<<program;return 77;}
    if (!SystemSound::possible()) {qInfo()<<"Skipped: this system has no libpulse.";return 77;}
    QTemporaryDir dir;
    QFile::setPermissions(dir.path(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
    const auto place=dir.path().toLocal8Bit();
    for (const auto *name:{"HOME","XDG_RUNTIME_DIR","XDG_CONFIG_HOME","XDG_STATE_HOME","XDG_DATA_HOME","XDG_CACHE_HOME"}) qputenv(name,place);
    for (const auto *name:{"PULSE_SERVER","PULSE_RUNTIME_PATH","PULSE_COOKIE","PIPEWIRE_REMOTE","PIPEWIRE_RUNTIME_DIR","DBUS_SESSION_BUS_ADDRESS","DISPLAY","WAYLAND_DISPLAY"}) qunsetenv(name);
    qputenv("DBUS_SESSION_BUS_ADDRESS","unix:path=/nonexistent");
    try {
        {
            QElapsedTimer clock;clock.start();
            SystemSound none(&hear);
            check(!none.start() && clock.elapsed()<4000,"sound without a server");
        }
        std::unique_ptr<Server> pipewire,session;
        if (other.isEmpty()) {
            pipewire=std::make_unique<Server>("pipewire");
            QThread::msleep(400);
            session=std::make_unique<Server>("wireplumber");
        }
        auto pulse=serve();
        check(until(15000,[]{QThread::msleep(100);return pactl({"info"});}),"the sound server does not answer");
        for (const auto *name:{"one","two"}) check(pactl({"load-module","module-null-sink",QString("sink_name=%1").arg(name)}),"no output for the test");
        check(until(8000,[]{QThread::msleep(100);return pactl({"set-default-sink","one"});}),"the output cannot be chosen");
        until(8000,[]{QThread::msleep(100);QByteArray now;return pactl({"get-default-sink"},&now) && now.trimmed()=="one";});
        auto first=std::make_unique<Program>("one",440);
        auto second=std::make_unique<Program>("two",2500);
        auto sound=std::make_unique<SystemSound>(&hear);
        check(sound->start(),"the capture does not start");
        const auto tones=[](const char *what){qInfo().noquote()<<QString("%1: 440 Hz %2, 1 kHz %3, 2.5 kHz %4").arg(what).arg(loud(440),0,'f',4).arg(loud(1000),0,'f',4).arg(loud(2500),0,'f',4);};
        check(until(8000,[]{return loud(440)>.2 && loud(2500)<.002;}),QString("the default output is not heard: %1").arg(loud(440)));
        tones("The first output");
        // The person chooses another output, such as headphones. Programs that
        // play into the default one would move there as well.
        first.reset();
        check(pactl({"set-default-sink","two"}),"the output cannot be changed");
        check(until(10000,[]{return loud(2500)>.2 && loud(440)<.002;}),"the capture does not follow the default output");
        tones("The second output");
        // The voice of the viewer comes out of the same output. They hear the rest, not themselves.
        {
            Audio voice;
            check(voice.output({}),"the voice has no output");
            double at=0;
            QElapsedTimer clock;clock.start();
            const auto speak=[&]{while (at*1000<clock.elapsed()+30) {voice.play(tone(1000,1,at,.01));at+=.01;}};
            until(1500,[&]{speak();return false;});
            forget();
            check(until(6000,[&]{speak();return loud(2500)>.2 && loud(1000)<.0025;}),QString("the viewer hears their own voice: %1, and the rest at %2").arg(loud(1000)).arg(loud(2500)));
            tones("With the viewer's voice");
            // Another program starts and ends meanwhile.
            first=std::make_unique<Program>("two",440);
            check(until(8000,[&]{speak();return loud(2500)>.2 && loud(440)>.2 && loud(1000)<.0025;}),"two programs beside the voice");
            tones("Two programs and the voice");
            first.reset();
            check(until(8000,[&]{speak();return loud(2500)>.2 && loud(440)<.002;}),"a program that ended");
        }
        forget();
        check(until(8000,[]{return loud(2500)>.2;}),"nothing is heard after the voice");
        // The sound server starts again.
        second.reset();pulse.reset();
        QThread::msleep(500);
        pulse=serve();
        check(until(15000,[]{QThread::msleep(100);return pactl({"info"});}),"the sound server does not come back");
        pactl({"load-module","module-null-sink","sink_name=three"});
        until(8000,[]{QThread::msleep(100);return pactl({"set-default-sink","three"});});
        forget();
        second=std::make_unique<Program>("three",2500);
        check(until(15000,[]{return loud(2500)>.2;}),"nothing is heard once the server is back");
        tones("After the server started again");
        sound.reset();
        const auto after=[]{std::lock_guard lock(mutex);return total;}();
        QThread::msleep(300);
        check([]{std::lock_guard lock(mutex);return total;}()==after,"it goes on after its end");
        qInfo()<<"System sound passed";
    } catch (const std::exception &e) {qCritical()<<"FAILED:"<<e.what();return 1;}
    return 0;
}
