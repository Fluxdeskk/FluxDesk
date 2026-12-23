// The virtual microphone without a sound server: pactl is replaced by a fake
// that keeps a module list, and the speaker by a fake that notes where the
// received microphone plays. Both write to one log, so the order shows.
#include "microphones.h"
#include "virtualmic.h"
#include "brandinfo.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <cstdio>
#include <map>

using namespace flux;
namespace {
int failures=0;
void expect(bool ok,const char *what) {
    if (!ok) {std::printf("FAILED: %s\n",what);++failures;}
}
struct Server {
    QStringList log;
    std::map<int,QString> modules;
    int next=31;
    bool refuse=false;           // The source cannot be loaded.
    std::optional<QByteArray> run(const QStringList &args) {
        log+=args.join(' ');
        if (args==QStringList{"list","short","modules"}) {
            QByteArray list;
            for (const auto &[index,line]:modules) list+=QByteArray::number(index)+'\t'+line.toUtf8()+"\t\n";
            return list;
        }
        if (args.size()>=2 && args[0]=="load-module") {
            if (refuse && args[1]=="module-remap-source") return std::nullopt;
            modules[next]=args[1]+'\t'+args.mid(2).join(' ');
            return QByteArray::number(next++)+'\n';
        }
        if (args.size()==2 && args[0]=="unload-module" && modules.erase(args[1].toInt())) return QByteArray();
        return std::nullopt;
    }
    bool ours() const {
        for (const auto &[index,line]:modules) if (line.contains("fluxdesk_mic ") || line.contains("fluxdesk_mic_feed ")) return true;
        return false;
    }
};
struct Speaker final : Audio {
    QStringList &log;
    Sound *mic=nullptr;          // Where a test microphone delivers, if any.
    bool open=false;
    explicit Speaker(QStringList &l,Sound *m=nullptr) : log(l),mic(m) {}
    ~Speaker() override {if (open) log+="speaker closed";}
    bool microphone(Sound send) override {
        if (!mic) return false;
        *mic=std::move(send);return true;
    }
    bool output(const QByteArray &id) override {open=true;log+="speaker on "+QString::fromUtf8(id);return true;}
    void play(const QByteArray &) override {}
};
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName("FluxDesk Tests");
    QCoreApplication::setApplicationName("FluxDesk");
    // Settings go to a folder that disappears with the test.
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settings.path());
    Server server;
    VirtualMicrophone::setRunner([&server](const QStringList &args){return server.run(args);});

    // Echo cancellation is on unless someone turned it off.
    expect(Microphones::echoCancellation(),"Echo cancellation is not on by default");
    Microphones::setEchoCancellation(false);
    expect(!Microphones::echoCancellation() && !QSettings().value("echoCancellation").toBool(),"Echo cancellation did not turn off");
    Microphones::setEchoCancellation(true);

    // Nothing runs at start unless an earlier run may have left a source.
    server.modules={{12,"module-null-sink\tsink_name=fluxdesk_mic_feed rate=48000 channels=1"},
                    {13,"module-remap-source\tmaster=fluxdesk_mic_feed.monitor source_name=fluxdesk_mic"},
                    {20,"module-null-sink\tsink_name=fluxdesk_mic_feed_other"},
                    {21,"module-remap-source\tsource_name=fluxdesk_mic_other"}};
    VirtualMicrophone::cleanUp();
    expect(server.log.isEmpty(),"pactl ran at start without a reason");
    QSettings().setValue("virtualMicrophoneLoaded",true);
    VirtualMicrophone::cleanUp();
    expect(server.log==QStringList{"list short modules","unload-module 13","unload-module 12"},
           "A source left by a crash was not removed, source first");
    expect(server.modules.size()==2 && !QSettings().contains("virtualMicrophoneLoaded"),"Cleaning up touched other modules");

    // Made on first use, shared after, removed with the last user.
    server.log.clear();
    QString why;
    auto first=VirtualMicrophone::acquire(&why);
    expect(first && first->device()=="pulse:fluxdesk_mic_feed","No virtual microphone or wrong device");
    expect(server.log==QStringList{
        "list short modules",
        "load-module module-null-sink sink_name=fluxdesk_mic_feed rate=48000 channels=1 sink_properties=\"device.description='FluxDesk microphone feed'\"",
        "load-module module-remap-source master=fluxdesk_mic_feed.monitor source_name=fluxdesk_mic source_properties=\"device.description='FluxDesk microphone'\""},
        "Unexpected pactl commands");
    expect(QSettings().value("virtualMicrophoneLoaded").toBool(),"A loaded source is not remembered for crashes");
    auto second=VirtualMicrophone::acquire();
    expect(second==first && server.log.size()==3,"A second user made another source");
    first.reset();
    expect(server.log.size()==3,"The source went while still in use");
    second.reset();
    expect(server.log.mid(3)==QStringList{"unload-module 32","unload-module 31"} && !server.ours() &&
           !QSettings().contains("virtualMicrophoneLoaded"),"The source was not removed after use");

    // A failure leaves nothing behind and says why.
    server.log.clear();server.refuse=true;
    expect(!VirtualMicrophone::acquire(&why) && why.contains("Could not create the FluxDesk microphone"),"A failure was not reported");
    expect(!server.ours() && server.log.last()=="unload-module 33","A failure left the sink behind");
    server.refuse=false;

    // A host that chose the virtual microphone for the viewer's: made when
    // the viewer's microphone starts, and the stream stops before it goes.
    server.log.clear();
    Config cfg;cfg.viewerMic=true;cfg.viewerMicOutput=VirtualMicrophone::id;
    {
        Microphones host(true,cfg,[&server]{return std::make_unique<Speaker>(server.log);});
        QStringList warnings;
        QObject::connect(&host,&Microphones::warning,[&warnings](QString text){warnings+=text;});
        expect(host.control(QByteArray::fromHex("0000000101")),"The viewer's microphone was refused");
        expect(warnings.isEmpty() && server.log.size()==4 && server.log[3]=="speaker on pulse:fluxdesk_mic_feed",
               "The viewer's microphone does not play into the virtual microphone");
        QByteArray packet=QByteArray::fromHex("00000001")+QByteArray(960,'\1');
        expect(host.receive(packet),"The viewer's microphone was not played");
        host.revoke();
        expect(server.log.mid(4)==QStringList{"speaker closed","unload-module 35","unload-module 34"},
               "The source went before the stream that plays into it");
    }
    // Where pactl fails, the host hears why.
    server.log.clear();server.refuse=true;
    {
        Microphones host(true,cfg,[&server]{return std::make_unique<Speaker>(server.log);});
        QStringList warnings;
        QObject::connect(&host,&Microphones::warning,[&warnings](QString text){warnings+=text;});
        host.control(QByteArray::fromHex("0000000101"));
        expect(warnings.size()==1 && warnings[0].contains("FluxDesk microphone") && !server.log.join('\n').contains("speaker"),
               "A failed virtual microphone was not reported");
    }
    server.refuse=false;

    // The canceller starts when the other side's microphone plays here. Until
    // then this microphone passes untouched, without the canceller's delay.
    {
        Sound talk;
        QStringList log;
        Config both;both.viewerMic=both.hostMic=true;both.viewerMicOutput="speakers";
        Microphones host(true,both,[&log,&talk]{return std::make_unique<Speaker>(log,&talk);});
        QList<QByteArray> sent;
        QObject::connect(&host,&Microphones::transmit,[&sent](QByteArray packet){sent+=packet.mid(4);});
        expect(host.control(QByteArray::fromHex("0000000103")) && talk,"The host's microphone did not open");
        const QByteArray voice(960,'\3');
        talk(voice);QCoreApplication::processEvents();
        expect(sent.size()==1 && sent[0]==voice,"The microphone was changed before anything played");
        host.receive(QByteArray::fromHex("00000001")+QByteArray(960,'\1'));
        talk(voice);QCoreApplication::processEvents();
        expect(sent.size()==2 && sent[1]!=voice,"The canceller did not start when the other side played");
        Microphones::setEchoCancellation(false);
        talk(voice);QCoreApplication::processEvents();
        expect(sent.size()==3 && sent[2]==voice,"Turning echo cancellation off did not take effect at once");
        Microphones::setEchoCancellation(true);
    }

    // Another edition keeps names of its own.
    QCoreApplication::setApplicationName("FluxDesk Lite");
    server.log.clear();
    auto lite=VirtualMicrophone::acquire();
    expect(lite && lite->device()=="pulse:fluxdesk_lite_mic_feed" && server.log.size()==3 &&
           server.log[2].contains("source_name=fluxdesk_lite_mic ") && server.log[2].contains("'FluxDesk Lite microphone'"),
           "The Lite edition shares names with the full one");
    lite.reset();
    QCoreApplication::setApplicationName("FluxDesk");

    // Virtual cables on Windows and macOS: the side other programs record from.
    expect(VirtualMicrophone::cableInput("CABLE Input (VB-Audio Virtual Cable)")==QString("CABLE Output (VB-Audio Virtual Cable)") &&
           VirtualMicrophone::cableInput("VoiceMeeter Input (VB-Audio VoiceMeeter VAIO)")==QString("VoiceMeeter Output (VB-Audio VoiceMeeter VAIO)") &&
           VirtualMicrophone::cableInput("BlackHole 2ch")==QString("BlackHole 2ch") &&
           !VirtualMicrophone::cableInput("MacBook Pro Speakers") && !VirtualMicrophone::cableInput("Speakers (Realtek Audio)"),
           "Virtual cables are not recognized");

    // The feed of the macOS microphone driver, by its UID as miniaudio stores it.
    {
        auto device=[](const QByteArray &uid){QByteArray id(512,'\0');id.replace(0,uid.size(),uid);return id;};
        const QByteArray feed=QByteArray(brand::id)+".microphone.feed";
#ifdef Q_OS_MACOS
        expect(VirtualMicrophone::isFeed(device(feed)),"The driver's feed is not recognized");
#else
        expect(!VirtualMicrophone::isFeed(device(feed)),"A driver feed outside macOS");
#endif
        expect(!VirtualMicrophone::isFeed(device(feed+"x")) && !VirtualMicrophone::isFeed(device(QByteArray(brand::id)+".microphone")) &&
               !VirtualMicrophone::isFeed(feed) && !VirtualMicrophone::isFeed({}),"Another device counts as the feed");
        expect(VirtualMicrophone::driverInput()==QString::fromUtf8(brand::name)+" Microphone","The driver's input name");
    }

    VirtualMicrophone::setRunner({});
    if (failures) {std::printf("%d virtual microphone checks failed\n",failures);return 1;}
    std::printf("Virtual microphone checks passed\n");
    return 0;
}
