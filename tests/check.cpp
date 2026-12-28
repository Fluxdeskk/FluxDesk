#include "media.h"
#include "link.h"
#include "scale.h"
#include "soundcodec.h"
#include <QEventLoop>
#include <QApplication>
#include <QPainter>
#include <QDebug>
#include <QElapsedTimer>
#include <stdexcept>
#include <cmath>
#include <random>
#include <thread>
#if defined(Q_OS_LINUX) && !defined(FLUX_X11_ONLY)
#include "portal.h"
#endif
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/log.h>
}
#endif
using namespace flux;

void verify(bool ok,const char *message) { if (!ok) throw std::runtime_error(message); }
struct Synthetic : Capture {
    QImage img;
    explicit Synthetic(QSize s) : img(s,QImage::Format_RGB32) {
        for (int y=0; y<s.height(); ++y) {
            auto row = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x=0; x<s.width(); ++x) row[x]=qRgb(x&255,y&255,(x+y)&255);
        }
    }
    bool acquire(int) override { return true; }
    QImage pixels() override { return img; }
    void release() override {}
    std::vector<weave::Box> areas;
    bool nativeDamage() const override { return !areas.empty(); }
    std::span<const weave::Box> damage() const override { return areas; }
};
void testWeave() {
    std::mt19937 rng(42);
    for (auto size : {QSize(65,65),QSize(319,241),QSize(1920,1080)}) {
        Synthetic src(size);
        Config cfg; cfg.mode=Mode::Weave;
        Encoder enc(size,cfg); Decoder dec(size);
        for (int i=0;i<48;++i) {
            int x=int(rng()%(size.width()-32)),y=int(rng()%(size.height()-32));
            src.areas={{x,y,32,32}};
            for (int a=x;a<x+32;++a) for(int b=y;b<y+32;++b)
                src.img.setPixel(a,b,i%2 ? 0xff00aa22 : 0xff000000|rng());
            auto p=enc.encode(src);
            if (!p.data.isEmpty()) verify(dec.decode(p).image()==src.img,"Weave mismatch");
        }
    }
    weave::Decoder bad;
    bool caught=false;
    try {
        std::array<uint8_t,4> missing{0,0,1,1};
        bad.decode(missing,32,32,nullptr,weave::blit);
    } catch (const std::exception &) { caught=true; }
    verify(caught,"Uninitialized tile accepted");
    qInfo()<<"Weave randomized sparse frames, edges and invalid reference rejection passed";
}
void testOpeningFrame() {
    const QSize size(1920,1080);
    Synthetic desktop(size);
    Config cfg;cfg.mode=Mode::Weave;
    Encoder legacy(size,cfg);
    const auto plain=legacy.encode(desktop);
    cfg.compactStart=true;
    Encoder host(size,cfg);
    Decoder viewer(size);
    auto first=host.encode(desktop);
    first.sequence=1;
    verify(!plain.packed && first.packed && first.data.size()<plain.data.size(),"Opening frame compression");
    verify(viewer.decode(first).image()==desktop.img,"Opening frame lost detail");
    qInfo()<<"1080p generated opening frame bytes, original / packed"<<plain.data.size()<<first.data.size();
    desktop.img.setPixel(45,70,qRgb(0,0,0));
    auto patch=host.encode(desktop);
    patch.sequence=2;
    verify(!patch.packed && viewer.decode(patch).image()==desktop.img,"Opening frame broke subsequent references");
    auto reject=[&](Packet packet){
        try {Decoder fresh(size);fresh.decode(packet);}
        catch (const std::runtime_error &) {return true;}
        return false;
    };
    first.sequence=2;
    verify(reject(first),"Packed delta accepted");
    first.sequence=1;
    first.data=QByteArray(8,char(0xff));
    verify(reject(first),"Oversized opening frame accepted");
    first.data=QByteArray::fromHex("00400000deadbeef");
    verify(reject(first),"Invalid opening frame compressed block accepted");
    cfg.compactUpdates=true;
    Encoder modern(size,cfg);
    Decoder modernViewer(size);
    auto start=modern.encode(desktop);start.sequence=1;
    verify(modernViewer.decode(start).image()==desktop.img,"Compressed start failed");
    desktop.img.invertPixels();
    auto normal=host.encode(desktop);
    auto delta=modern.encode(desktop);delta.sequence=2;
    verify(!normal.packed && delta.packed && delta.data.size()<normal.data.size() &&
           modernViewer.decode(delta).image()==desktop.img,"Compressed Weave update mismatch");
    qInfo()<<"1080p generated Weave update bytes, original / packed"<<normal.data.size()<<delta.data.size();
    desktop.img.setPixel(1,1,0xff123456);
    auto next=modern.encode(desktop);next.sequence=3;
    verify(modernViewer.decode(next).image()==desktop.img,"Lost reference after packed update");
}
void test5K() {
    const QSize size(5120,2880);
    verify(supported(size) && supported(size.transposed()) && !supported({5121,2880}),"5K pixel budget");
    Synthetic src(size);
    Config cfg;cfg.screens.append({"5K","5K",{},size});cfg.resolution=2160;
    verify(cfg.streamSize(0)==QSize(3840,2160),"UHD scaling");
    cfg.resolution=0;
    std::mt19937 rng(981);
    for (int y=0;y<size.height();++y) {
        auto *row=reinterpret_cast<QRgb *>(src.img.scanLine(y));
        for (int x=0;x<size.width();++x) row[x]=0xff000000u|rng();
    }
    for (auto mode:{Mode::Exact,Mode::Weave}) {
        cfg.mode=mode;Encoder encoder(size,cfg);Decoder decoder(size);
        auto packet=encoder.encode(src);
        verify(packet.data.size()>40*1024*1024 && packet.data.size()+9<=maxVideoBytes,"5K frame limit");
        const auto *storage=packet.data.constData();
        const Packet queued=packet;
        packet={};
        verify(queued.data.constData()==storage,"Queued frame was copied");
        verify(decoder.decode(queued).image()==src.img,"5K image mismatch");
    }
    qInfo()<<"5K high-entropy lossless frames and resolution limits passed";
}
void testScaler(Mode mode) {
    auto source=std::make_unique<Synthetic>(QSize(727,409));
    auto *raw=source.get();raw->areas={{0,0,727,409}};
    const auto size=raw->img.size();const QSize output(320,180);
    ScaledCapture scaled(std::move(source),size,output,true);
    Config cfg;cfg.mode=mode;
    Encoder enc(output,cfg); Decoder dec(output);
    QImage original=raw->img.copy(),expected(output,QImage::Format_RGB32),actual;
    std::mt19937 random(187);
    for (int i=0;i<84;++i) {
        if (i && i!=42) {
            // Poison every source pixel outside dirty rectangles. These
            // pixels need not be valid after a sparse DXGI readback.
            raw->img.fill(Qt::magenta);
            raw->areas.clear();
            for (int n=0;n<i%4+1;++n) {
                int w=i%5==0 ? 1 : 1+int(random()%47),h=1+int(random()%39);
                int x=int(random()%(size.width()-w+1)),y=int(random()%(size.height()-h+1));
                if (i%3==0) {x=size.width()-w;y=size.height()-h;}
                raw->areas.push_back({x,y,w,h});
                for (int v=y;v<y+h;++v) for (int u=x;u<x+w;++u) {
                    QRgb color=0xff000000u|random();
                    original.setPixel(u,v,color);raw->img.setPixel(u,v,color);
                }
            }
        } else if (i) {
            original.fill(Qt::darkCyan);raw->img=original.copy();raw->areas.clear();
        }
        for (int y=0;y<output.height();++y) for (int x=0;x<output.width();++x) {
            int u=int((x+0.5)*size.width()/output.width()),v=int((y+0.5)*size.height()/output.height());
            expected.setPixel(x,y,original.pixel(u,v));
        }
        auto packet=enc.encode(scaled);
        if (!packet.data.isEmpty()) actual=dec.decode(packet).image().copy();
        verify(actual==expected,"Scaled sparse reconstruction diverged from a full resample");
    }
    qInfo()<<"Scaled fractional edges, overlapping updates, stale staging memory and missing metadata passed";
}
void testWatermark() {
    const QSize size(733,419);
    auto source=std::make_unique<Synthetic>(size);
    auto *raw=source.get();
    auto marked=markedCapture(std::move(source),"Private test");
    raw->areas={{0,0,size.width(),size.height()}};
    QImage full=raw->img.copy();
    verify(marked->pixels()!=full && marked->nativeDamage(),"Missing watermark");
    for (int i=0;i<20;++i) {
        raw->img.fill(Qt::magenta);
        raw->areas={{611+i*2,385,57,25},{651+i*2,392,41,22},{0,0,1,1}};
        for (const auto r:raw->areas) {
            const QRect bounds(r.x,r.y,r.width,r.height);
            const QColor color(i,130,22);
            QPainter(&full).fillRect(bounds,color);
            QPainter(&raw->img).fillRect(bounds,color);
        }
        auto reference=std::make_unique<Synthetic>(size);
        reference->img=full;
        auto expected=markedCapture(std::move(reference),"Private test")->pixels();
        verify(marked->sparsePixels()==expected && marked->damage().size()==3,"Sparse watermark mismatch");
    }
    raw->areas.clear();raw->img=full;
    verify(marked->sparsePixels()!=full && marked->damage().empty(),"Missing metadata on a marked capture");
}
void benchScaler() {
    for (bool sparse:{false,true}) {
        auto source=std::make_unique<Synthetic>(QSize(3840,2160));
        auto *raw=source.get();raw->areas={{0,0,3840,2160}};
        ScaledCapture scaled(std::move(source),{3840,2160},{1280,720},true);
        scaled.pixels();
        QList<int> times;
        for (int i=0;i<125;++i) {
            int x=i*19,y=i*11;
            raw->areas={{x,y,128,128}};
            QPainter p(&raw->img);p.fillRect(x,y,128,128,QColor(i,206,181));p.end();
            auto start=micros();
            QImage frame=sparse ? scaled.sparsePixels() : scaled.pixels();
            auto elapsed=micros()-start;
            verify(frame.pixel((x+20)/3,(y+20)/3)==qRgb(i,206,181),"Benchmark resample failed");
            if (i>=5) times.append(int(elapsed));
        }
        std::sort(times.begin(),times.end());
        qInfo()<<"4K to 720p"<<(sparse?"sparse":"full")<<"resample median / p95 (us)"<<times[59]<<times[113];
    }
}
void testRGB() {
    Config cfg; cfg.mode = Mode::Exact;
    QSize size(395,259);
    Synthetic src(size);
    Encoder enc(size,cfg);
    Decoder dec(size);
    for (int i=0; i<10; ++i) {
        src.img.setPixel(size.width()-1,size.height()-1,qRgb(i,43,255));
        src.img.setPixel(i*17,i*15,qRgb(i,0,75));
        auto packet = enc.encode(src);
        auto result = dec.decode(packet);
        verify(result.image()==src.img,"RGB mismatch");
        verify(enc.encode(src).data.isEmpty(),"Idle frames must be skipped");
    }
    bool rejected = false;
    try { Packet p; p.data = QByteArray::fromHex("ffffffff0000"); dec.decode(p); }
    catch (std::exception &) { rejected = true; }
    verify(rejected,"Malformed frame accepted");
    // The readback may contain no valid pixels outside the advertised boxes,
    // even within a tile. The viewer may still be displaying the previous frame.
    QImage expected=src.img.copy();
    src.img.fill(Qt::magenta);
    src.areas={{62,62,5,5},{63,62,5,3},{394,258,1,1}};
    for (auto r:src.areas) {
        QRect rect(r.x,r.y,r.width,r.height);
        QPainter(&src.img).fillRect(rect,Qt::red);
        QPainter(&expected).fillRect(rect,Qt::red);
    }
    auto previous=dec.decode(enc.encode(src));
    verify(previous.surface && previous.image()==expected,"RGB sparse tile used stale pixels");
    previous.surface->changed={};
    src.areas={{394,258,1,1}};
    expected.setPixel(394,258,qRgb(0,1,2));
    src.img.setPixel(394,258,expected.pixel(394,258));
    auto current=dec.decode(enc.encode(src));
    verify(current.surface==previous.surface && current.surface->changed.bounds()==QRect(384,256,11,3)
           && current.image()==expected,"RGB partial repaint failed");
    // A clock in a far corner does not make everything between them change.
    Patches apart(QRect(10,10,20,20));
    apart.add(QRect());apart.add({3000,2000,60,20});apart.add({25,12,20,20});
    verify(apart.end()-apart.begin()==2 && apart.bounds()==QRect(10,10,3050,2010),"Areas apart from each other were joined");
    QRegion wanted(apart.bounds()&QRect(10,10,35,22));
    for (int i=0;i<40;++i) {const QRect one(i*90,i*50,12,9);apart.add(one);wanted|=one;}
    QRegion kept;
    for (const QRect &one:apart) kept|=one;
    verify(apart.end()-apart.begin()<=6 && (wanted-kept).isEmpty(),"A changed area was lost");
    verify(enc.encode(src).data.isEmpty(),"Unchanged damage resent");
    src.areas={{394,258,2,1}};
    rejected=false;
    try { enc.encode(src); } catch (const std::exception &) {rejected=true;}
    verify(rejected,"Invalid RGB readback bounds accepted");
    qInfo() << "RGB tile reconstruction, idle suppression and size bounds passed";
}
void testSound() {
    if (!SoundEncoder::available() || !SoundDecoder::available()) {
        verify(!SoundEncoder(96).ready(),"Sound codec reported ready");
        qInfo()<<"No sound codec in this edition. System sound stays uncompressed";
        return;
    }
    // Three notes with overtones, panned and swelling, in uneven pieces.
    constexpr int seconds=2,total=48000*seconds;
    QByteArray pcm(total*4,0);
    auto *out=reinterpret_cast<qint16 *>(pcm.data());
    for (int i=0;i<total;++i) {
        const double t=i/48000.0,swell=0.6+0.4*std::sin(2*3.14159*1.5*t);
        double l=0,r=0;
        int n=0;
        for (double f:{220.0,277.2,329.6}) {
            const double v=std::sin(2*3.14159*f*t)+0.4*std::sin(4*3.14159*f*t)+0.2*std::sin(6*3.14159*f*t);
            l+=v*(0.3+0.2*n);r+=v*(0.7-0.2*n);++n;
        }
        out[2*i]=qint16(5000*swell*l);out[2*i+1]=qint16(5000*swell*r);
    }
    SoundEncoder encoder(96);SoundDecoder decoder;
    verify(encoder.ready(),"Sound encoder");
    QByteArray heard;
    qsizetype bytes=0;
    for (qsizetype at=0;at<pcm.size();at+=940*4) for (const auto &p:encoder.add(pcm.mid(at,940*4))) {bytes+=p.size();heard+=decoder.decode(p);}
    const auto *got=reinterpret_cast<const qint16 *>(heard.constData());
    const int count=int(heard.size()/4);
    double best=-99;int delay=0;
    for (int shift=0;shift<1200;++shift) {
        double signal=0,noise=0;
        for (int i=12000;i<24000;++i) for (int c=0;c<2;++c) {
            const double a=out[2*i+c],d=a-got[2*(i+shift)+c];
            signal+=a*a;noise+=d*d;
        }
        const double ratio=10*std::log10(signal/qMax(1.0,noise));
        if (ratio>best) {best=ratio;delay=shift;}
    }
    qInfo().noquote()<<QString("Sound: %1 kbit/s instead of 1536, signal to noise %2 dB, %3 ms codec delay")
        .arg(bytes*8/1000/seconds).arg(best,0,'f',1).arg(delay/48.0,0,'f',1);
    verify(count>total-2000 && bytes*8/seconds<130000 && best>15 && delay<960,"Compressed sound quality");
    for (int i=0;i<300;++i) {
        QByteArray junk(1+i*7%1400,Qt::Uninitialized);
        for (auto &c:junk) c=char(qHash(&c)+i*31);
        decoder.decode(junk);
    }
    verify(decoder.decode(QByteArray(5000,'x')).isEmpty() && decoder.decode({}).isEmpty(),"Oversized sound packet");
}
void bench(Mode mode,QSize size,int frames,bool damage=true,bool noise=false) {
    Config cfg; cfg.mode = mode;
    Synthetic src(size);
    Encoder enc(size,cfg); Decoder dec(size);
    QList<int> write, read;
    qint64 total = 0;
    for (int i=0; i<frames+5; ++i) {
        QPainter pen(&src.img);
        int x = (i*17)%(size.width()-128);
        pen.fillRect(x,20,128,128,QColor(20,200,i%255));
        if (damage) src.areas = {{x,20,128,128}};
        pen.end();
        if (noise) {
            uint32_t state=125+i;
            for (int y=0;y<size.height();++y) {
                auto *scan=reinterpret_cast<uint32_t *>(src.img.scanLine(y));
                for (int j=0;j<size.width();++j) {
                    state=state*1664525u+1013904223u;
                    scan[j]=0xff000000u|(state>>8);
                }
            }
            src.areas={{0,0,size.width(),size.height()}};
        }
        auto packet = enc.encode(src);
        verify(!packet.data.isEmpty(),"Encoder produced no data");
        auto pic = dec.decode(packet);
        if (i==0) {
            qInfo().noquote() << size << enc.name() << "codec" << int(packet.codec) << "decoder" << pic.decoder;
            verify(pic.image().size()==size,"Incorrect decoded size");
            if (packet.codec==Codec::Weave) verify(pic.image()==src.img,"Benchmark Weave pixels differ");
        }
        if (i>=5) {
            write << int(packet.encodeUs); read << int(pic.decodeUs); total += packet.data.size();
        }
    }
    std::sort(write.begin(),write.end()); std::sort(read.begin(),read.end());
    qInfo() << "encode median/p95 (us)" << write[frames/2] << write[frames*95/100]
            << "decode median/p95 (us)" << read[frames/2] << read[frames*95/100] << "bytes/frame" << total/frames;
}
void loopback(Mode mode,bool real) {
    Config cfg; cfg.mode=mode;
    if (real) {
        auto list = displays();
        verify(!list.isEmpty(),"No local display");
        if (list.first().portal) {
            QString why;
            // Whether others can work there depends on the desktop. One that only shows its screen says so.
            verify(list.size()==1 && (requestPermissions(true,why) || !why.isEmpty()),
                   "A desktop that only shows its screen does not say so");
        }
        cfg.screens << list.first();
    } else cfg.screens << flux::Display{"fake","Test",{0,0,800,600},{800,600}};
    auto pattern=[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<Synthetic>(d.pixels);
    };
    Link host(real?&capture:+pattern),viewer,wrong;
    const bool pairing=!real && mode==Mode::Weave;
    const QByteArray info=QByteArray(32,'x')+"Test device"+QByteArray(64,'s');
    bool identified=false,saved=false;
    if (pairing) {
        host.allowPairing([](bool local){return local?QByteArray(32,'h'):QByteArray();});
        viewer.offerPairing([&](const QByteArray &hostKey,const QByteArray &invitation){
            return hostKey==QByteArray(32,'h') && !invitation.isEmpty()?info:QByteArray();
        });
        QObject::connect(&host,&Link::viewerIdentified,&host,[&](QByteArray peer,QByteArray invitation,bool local){
            identified=peer==info && !invitation.isEmpty() && local;
        });
        QObject::connect(&host,&Link::started,&host,[&]{host.confirmPairing(QByteArray(1,0)+"Host");});
        QObject::connect(&viewer,&Link::hostSaved,&viewer,[&](QByteArray data){saved=data==QByteArray(1,0)+"Host";});
    }
    QEventLoop loop;
    const bool fallback=!Decoder::supportsAvc() && (mode==Mode::Motion || mode==Mode::Studio);
    bool pass=false,badPin=false,approved=false,negotiated=false;
    QString invitation;
    QObject::connect(&host,&Link::invitation,&loop,[&](QString text){
        invitation = text;
        auto invite = Invite::parse(text);
        verify(invite.valid(),"Invitation parsing failed");
        invite.pin[0] ^= 1;
        wrong.join(invite.text());
    });
    QObject::connect(&wrong,&Link::finished,&loop,[&](QString why){
        badPin = why.contains("identity");
        QTimer::singleShot(150,&loop,[&]{viewer.join(invitation);});
    });
    QObject::connect(&host,&Link::pending,&loop,[&](QString){
        approved=identified==pairing;
        host.approve();
    });
    QObject::connect(&viewer,&Link::started,&loop,[&](Config actual,bool){
        negotiated=actual.mode==(fallback?Mode::Weave:mode) && actual.keyboardHost!=KeyboardHost::Legacy;
    });
    QObject::connect(&host,&Link::encoder,&loop,[](int,QString name){ qInfo()<<"host encoder"<<name; });
    QObject::connect(&viewer,&Link::frame,&loop,[&](int i,Picture pic){
        pass = badPin && approved && negotiated && saved==pairing && pic.image().size()==cfg.screens[0].pixels
               && (!fallback || pic.codec==Codec::Weave2 || pic.codec==Codec::VP9); // As in the runtime of Flatpak, which has VP9 but no H.264.
        qInfo()<<"First local desktop frame"<<cfg.screens[0].pixels<<pic.decoder<<"bytes"<<pic.bytes;
        viewer.presented(i,pic.sequence); loop.quit();
    });
    for (auto *l : {&host,&viewer}) QObject::connect(l,&Link::finished,&loop,[&](QString msg){
        if (!msg.isEmpty()) qWarning()<<msg;
        loop.quit();
    });
    QTimer::singleShot(15000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{host.host(cfg,QHostAddress::LocalHost,0);});
    loop.exec(); viewer.stop(); host.stop();
    verify(pass,"TLS loopback failed");
    qInfo()<<"TLS pin rejection, one-time invite and consent passed";
}
void testTickets() {
    Invite remote;
    remote.internet=QByteArray(49,'x');remote.internet[48]=2;
    remote.key=remote.internet.left(16);
    auto text=remote.text();
    verify(Invite::parse(text).internet==remote.internet && !Invite::parse(text).localOnly(),"Internet ticket round trip");
    verify(!Invite::parse(text+"x").valid() && !Invite::parse(text.left(81)).valid(),"Bad length accepted");
    remote.internet+=QByteArray::fromHex("c0a80001a123");
    verify(Invite::parse(remote.text()).internet==remote.internet && !remote.localOnly(),"Automatic ticket round trip");
    remote.internet[48]=char(255);
    auto local=Invite::parse(remote.text());
    verify(local.valid() && local.localOnly(),"Local-only Automatic invitation");
    remote.internet[48]=2;
    remote.internet[49]=8;
    verify(!Invite::parse(remote.text()).valid(),"Public address supplied as private route");
    remote.internet.truncate(49);
    remote.internet[48]=56;
    verify(!Invite::parse(remote.text()).valid(),"Unknown relay accepted");
    verify(!Invite::parse("flux://internet/../../host").valid(),"Invalid ticket accepted");
    qInfo()<<"Internet invitation syntax and relay allowlist passed";
}
// Never capture a real screen, cursor, sound or input during an Internet test.
struct TestPattern final : Synthetic {
    int n=0;
    explicit TestPattern(QSize s):Synthetic(s){img.fill(Qt::black);}
    bool acquire(int) override {
        ++n;
        if (img.width()>=1280) {
            QPainter p(&img);
            p.fillRect(0,0,img.width(),img.height(),QColor(18,29,41));
            for(int k=0;k<12;++k) {
                int x=((n*(k+5)+k*141)%(img.width()+180))-180;
                p.fillRect(x,k*90,180,89,QColor(32+k*12,198,177-k*6));
            }
        } else img.setPixel(1,1,qRgb(n%256,33,44));
        return true;
    }
};
void interruptedSession() {
    Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
    cfg.screens.append({{}, {}, {}, QSize(160,90)});
    QEventLoop loop;
    bool held=false,released=false,stalled=false,resumed=false,stale=false,fresh=false,newFrame=false;
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<TestPattern>(d.pixels);
    },{},[&](const flux::Display &,Input input){
        if (input.action==Action::Release) {released=held;held=false;}
        if (input.action!=Action::KeyDown) return;
        if (input.code=='A') held=true;
        if (input.code=='B') stale=true;
        if (input.code=='C') fresh=true;
    }),viewer;
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::warning,&loop,[&](QString text){
        if (text.startsWith("Connection interrupted")) stalled=released;
        if (text.startsWith("Connection restored")) {
            resumed=true;
            viewer.input(0,{Action::KeyDown,0,0,'C'});
        }
    });
    QObject::connect(&viewer,&Link::frame,&loop,[&](int id,Picture frame){
        viewer.presented(id,frame.sequence);
        if (frame.sequence==1) viewer.input(0,{Action::KeyDown,0,0,'A'});
        if (frame.sequence==5) {
            // Stall delivery to the host while the local TLS connection
            // remains open. The queued key must be discarded on recovery.
            auto *socket=host.findChild<QSslSocket *>();
            if (!socket || !held) {loop.quit();return;}
            socket->blockSignals(true);
            viewer.input(0,{Action::KeyDown,0,0,'B'});
            QTimer::singleShot(4500,socket,[socket]{
                socket->blockSignals(false);
                emit socket->readyRead();
            });
        }
        if (resumed && fresh) {newFrame=true;loop.quit();}
    });
    QTimer::singleShot(10000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{host.host(cfg,QHostAddress::LocalHost,0);});
    loop.exec();
    viewer.stop();host.stop();
    verify(stalled && resumed && newFrame && !stale && fresh,"Failed to recover safely from a stalled link");
    qInfo()<<"4.5 s TLS interruption: held input released, stale key dropped, video and fresh input resumed";
}
// A computer that was busy for a while has not lost its network. What came in
// meanwhile is read before the session judges the silence.
void busyComputer() {
    Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
    cfg.screens.append({{}, {}, {}, QSize(160,90)});
    QEventLoop loop;
    bool held=false,released=false,busy=false,after=false;
    QStringList warnings;
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<TestPattern>(d.pixels);
    },{},[&](const flux::Display &,Input input){
        if (input.action==Action::KeyDown) held=true;
        if (input.action==Action::Release && held && !after) released=true;
    }),viewer;
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    for (auto *l:{&host,&viewer}) QObject::connect(l,&Link::warning,&loop,[&](QString text){warnings<<text;});
    QObject::connect(&viewer,&Link::frame,&loop,[&](int id,Picture frame){
        viewer.presented(id,frame.sequence);
        if (frame.sequence==1) viewer.input(0,{Action::KeyDown,0,0,'A'});
        // A timer, as timers that are due come before what has arrived.
        if (frame.sequence==5) QTimer::singleShot(1,Qt::PreciseTimer,&loop,[&]{
            QThread::msleep(4600);busy=true;
            QTimer::singleShot(1500,&loop,[&]{after=true;loop.quit();});
        });
    });
    QTimer::singleShot(12000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{host.host(cfg,QHostAddress::LocalHost,0);});
    loop.exec();
    viewer.stop();host.stop();
    if (!warnings.isEmpty() || !held || !busy || !after || released) qInfo()<<held<<busy<<after<<released<<warnings;
    verify(held && busy && after && !released && warnings.isEmpty(),"A busy computer was taken for a lost connection");
    qInfo()<<"4.6 s without the processor: the session went on, and the held key stayed down";
}
void liveControls() {
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.resolution=720;cfg.control=true;
    for (auto s:{QSize(1600,900),QSize(180,320),QSize(96,96),QSize(224,128)})
        cfg.screens.append({{}, {}, {}, s});
    verify(cfg.streamSize(0)==QSize(1280,720) && cfg.streamSize(1)==QSize(180,320),"Stream size or upscaling");
    Config portrait=cfg;portrait.screens[0].pixels={2160,3840};
    verify(portrait.streamSize(0)==QSize(720,1280),"Portrait resolution");
    portrait.screens[0].pixels={3440,1440};
    verify(portrait.streamSize(0)==QSize(1280,534),"Ultrawide resolution");
    QList<int> typed;
    bool securityRequest=false;
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<TestPattern>(d.pixels);
    },{},[&](const flux::Display &,Input in){
        if (in.action==Action::Text) typed.append(in.code);
        if (in.action==Action::WindowsSecurity) securityRequest=true;
    }),viewer;
    QEventLoop loop;
    std::array<int,4> frames{},baseline{};
    std::array<quint32,4> last{};
    bool negotiated=false,revoked=false,passed=false;
    int timing=0,stage=0;
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&viewer,&Link::started,&loop,[&](Config actual,bool){
        negotiated=actual.liveControls && actual.control && !actual.securityKeys && actual.screens.size()==4 &&
            actual.screens.first().pixels==QSize(1280,720);
        viewer.input(0,{Action::WindowsSecurity});
        viewer.input(0,{Action::Text,0,0,0x1f30d});
        viewer.input(0,{Action::Text,0,0,0xd800});
    });
    QObject::connect(&viewer,&Link::controlRevoked,&loop,[&]{revoked=true;});
    QObject::connect(&viewer,&Link::timing,&loop,[&](int i,int median,int p95,int rate){
        if (p95>=median && median>0 && !rate) timing|=1<<i;
    });
    QObject::connect(&viewer,&Link::frame,&loop,[&](int id,Picture pic){
        // A large update can take several packets that are shown as one
        // picture. Numbers may skip but never repeat or go back.
        if (pic.sequence<=last[id] || pic.image().size()!=cfg.streamSize(id)) {
            loop.quit();return;
        }
        last[id]=pic.sequence;++frames[id];
        viewer.presented(id,pic.sequence);
        if (!stage && *std::min_element(frames.begin(),frames.end())>=4) {
            stage=1;
            host.revokeControl();
            viewer.input(0,{Action::Text,0,0,'Z'});
            // A shared VM can deliver under 15 fps even without a limit.
            // Put the throttled stream well below that and check its ceiling.
            viewer.requestRate(0,0);viewer.requestRate(1,4);
            viewer.requestRate(2,61);viewer.requestRate(3,-1);
            // Allow any encode already in progress to drain before sampling.
            QTimer::singleShot(250,&loop,[&]{
                baseline=frames;
                QTimer::singleShot(3200,Qt::PreciseTimer,&loop,[&]{
                    qInfo()<<"Paused / 4 / 60 / 60 update counts"<<frames[0]-baseline[0]<<frames[1]-baseline[1]
                           <<frames[2]-baseline[2]<<frames[3]-baseline[3]
                           <<"negotiated"<<negotiated<<"revoked"<<revoked<<"timing mask"<<timing;
                    const int limited=frames[1]-baseline[1];
                    const int fast=std::min(frames[2]-baseline[2],frames[3]-baseline[3]);
                    if (!negotiated || !revoked || timing!=15 || frames[0]!=baseline[0] ||
                        limited<6 || limited>15 || fast<20 || fast*2<limited*3) {loop.quit();return;}
                    stage=2;viewer.requestRate(0,cfg.fps);
                });
            });
        } else if (stage==2 && frames[0]>=baseline[0]+3) { passed=true;loop.quit(); }
    });
    for (auto *l:{&host,&viewer}) QObject::connect(l,&Link::finished,&loop,[&](QString msg){
        if (!msg.isEmpty()) qWarning()<<msg;
        loop.quit();
    });
    QTimer::singleShot(12000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{host.host(cfg,QHostAddress::LocalHost,0);});
    loop.exec();viewer.stop();host.stop();
    verify(passed,"Live control, throttle, resolution or timing regression");
    verify(!securityRequest,"Unapproved Windows security request");
#if defined(_WIN32) || defined(__APPLE__)
    verify(typed==QList<int>{0x1f30d},"Unicode input negotiation or revocation failed");
#else
    // X11 types characters on spare keys. Without them, or on Wayland, it cannot.
    verify(typed==(textSupported()?QList<int>{0x1f30d}:QList<int>{}),"Unicode input negotiation on Linux failed");
#endif
    qInfo()<<"Live rate, pause/resume, scaled video, LAN timing and input revocation passed";
}
// Use an in-memory duplex device so that tests never open a real microphone.
struct MicProbe {
    Sound capture,system;
    QByteArray device,received,stereo;
    bool reject=false;
    struct Fake final : Audio {
        MicProbe &p;
        bool recording=false,music=false;
        explicit Fake(MicProbe &p):p(p) {}
        ~Fake() override {if (recording) p.capture={};if (music) p.system={};}
        bool start(Sound send={}) override {music=true;p.system=std::move(send);return true;}
        bool microphone(Sound send) override {
            if (p.reject) return false;
            p.capture=std::move(send);recording=true;return true;
        }
        bool output(const QByteArray &id) override {p.device=id;return !p.reject;}
        void play(const QByteArray &pcm) override {(music?p.stereo:p.received)=pcm;}
    };
    Microphones::Factory factory() {return [this]{return std::make_unique<Fake>(*this);};}
};
void micTest(bool remote=false) {
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.hostMic=cfg.viewerMic=true;
    cfg.viewerMicOutput="host-local";cfg.audio=true;cfg.options.tools=Recording;
    cfg.screens.append({{},{},{},{192,128}});
    MicProbe a,b;
    Microphones closed(true,Config{},a.factory());
    auto request=QByteArray::fromHex("0000000103");
    verify(!closed.control(request) && !closed.receive(QByteArray(16,'x')) && !a.capture,"Unapproved audio opened");
    Microphones guard(false,cfg,b.factory());
    verify(!guard.control(request) && !b.capture,"Unsolicited microphone start");
    guard.select(true,false,{});
    guard.select(false,false,{});
    verify(guard.control(QByteArray::fromHex("0000000101")) && !b.capture,"Late confirmation restarted capture");
    verify(!guard.control(QByteArray::fromHex("0000000201")) && !guard.receive(QByteArray(5,'x')),
           "Unexpected route or truncated PCM accepted");
    Config tooMany=cfg;
    tooMany.screens.fill(cfg.screens.first(),maxDisplays+1);
    verify(!tooMany.supportedDisplays(),"Display count not bounded");
    tooMany.screens.fill(flux::Display{{},{},{},{4096,2304}},9);
    verify(!tooMany.supportedDisplays(),"Aggregate display budget not bounded");
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<TestPattern>(d.pixels);
    },a.factory()),viewer(&capture,b.factory());
    int stage=0,frames=0;
    bool done=false,revoked=false,warning=false,soundAllowed=false,recorded=false;
    QByteArray track(1920,'m');
    // A slow path may carry system sound compressed.
    const auto heard=[&](const QByteArray &pcm){return remote?pcm.size()==track.size():pcm==track;};
    QEventLoop loop;
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&viewer,&Link::toolsChanged,&loop,[&](int flags){
        soundAllowed=flags&Recording;
        if (soundAllowed) viewer.recordSound(9);
    });
    QObject::connect(&viewer,&Link::systemSound,&loop,[&](quint64 id,QByteArray pcm){
        viewer.soundConsumed();
        recorded=id==9 && heard(pcm);
    });
    QObject::connect(&viewer,&Link::started,&loop,[&](Config c,bool){
        if (a.capture || b.capture || !c.viewerMic || !c.hostMic || !c.audio || !c.viewerMicOutput.isEmpty()) {
            loop.quit();return;
        }
        viewer.selectMicrophones(true,true,"viewer-local");
    });
    QObject::connect(&viewer,&Link::microphonesChanged,&loop,[&](bool,bool,bool stopped){revoked=stopped;});
    QObject::connect(&viewer,&Link::warning,&loop,[&](QString){warning=true;});
    const QByteArray outbound(960,'a'),inbound(960,'b');
    QObject::connect(&viewer,&Link::frame,&loop,[&](int id,Picture pic){
        viewer.presented(id,pic.sequence);
        ++frames;
        if (!stage && a.capture && b.capture && a.system && soundAllowed) {
            if (a.device!="host-local" || b.device!="viewer-local") {loop.quit();return;}
            a.capture(outbound);b.capture(inbound);a.system(track);
            stage=1;
        } else if (stage==1 && a.received==inbound && b.received==outbound && heard(b.stereo) && recorded) {
            viewer.mute(true);a.system(QByteArray(1920,'q'));
            viewer.selectMicrophones(false,false,{});
            stage=2;
        } else if (stage==2 && !a.capture && !b.capture) {
            b.reject=true;viewer.selectMicrophones(true,false,{});
            stage=3;
        } else if (stage==3 && warning && !b.capture) {
            b.reject=false;viewer.selectMicrophones(true,true,{});
            stage=4;
        } else if (stage==4 && a.capture && b.capture) {
            a.capture(QByteArray(960,'z'));host.revokeMicrophones();
            stage=5;
        } else if (stage==5 && revoked && !a.capture && !b.capture) {
            viewer.selectMicrophones(true,true,{});
            stage=6;frames=0;
        } else if (stage==6 && frames>3) {
            done=!a.capture && !b.capture && b.received==outbound && heard(b.stereo) && recorded;loop.quit();
        }
    });
    for (auto *l:{&host,&viewer}) QObject::connect(l,&Link::finished,&loop,[&](QString message){
        if (!message.isEmpty()) qWarning()<<message;
        loop.quit();
    });
    QTimer::singleShot(remote?48000:6000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{if(remote) host.hostInternet(cfg);else host.host(cfg,QHostAddress::LocalHost,0);});
    loop.exec();viewer.stop();host.stop();
    if (!done) qCritical()<<"Mic test stopped at stage"<<stage;
    verify(done,"Microphone loopback failed");
    qInfo()<<"Stereo playback, mute, recording, duplex microphone consent, output selection and revocation passed";
}
void internetTest(bool forceRelay,bool motion=false) {
    if (forceRelay) qputenv("FLUXDESK_RELAY_ONLY","1");
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;
    cfg.automaticNetwork=true;cfg.control=true;
    int controls=0;
    bool revoked=false;
    const auto motionRoute=forceRelay?"Via server":"Direct";
    if (motion) {
        cfg.mode=Mode::Motion;cfg.fps=forceRelay?30:120;
        if (forceRelay) cfg.mbps=4;
        cfg.screens << flux::Display{"test","Motion",{},{1920,1080}};
    } else for (int i=0;i<4;++i) cfg.screens << flux::Display{"test","Pattern",{},{192+i*32,128}};
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
        return std::make_unique<TestPattern>(d.pixels);
    },{},[&](const flux::Display &,Input event){
        if (event.action==Action::KeyDown && event.code==Qt::Key_Space) ++controls;
    }),client,wrong;
    QObject::connect(&client,&Link::controlRevoked,&client,[&]{revoked=true;client.input(0,{Action::KeyDown,0,0,Qt::Key_Space});});
    QObject::connect(&client,&Link::started,&client,[&]{client.input(0,{Action::KeyDown,0,0,Qt::Key_Space});});
    QEventLoop loop;
    QString ticket,local,peer,route;
    bool rejected=false,approved=false,pass=false,ready=false,bad=false,closed=false;
    std::array<int,4> count{};
    int pings=0,feedback=0,rateCheck=0;
    QObject::connect(&client,&Link::timing,&loop,[&](int i,int median,int p95,int rate) {
        if (median<=0 || p95<median || rate<1 || rate>cfg.mbps) {bad=true;loop.quit();return;}
        feedback|=1<<i;
        if (!i) qInfo()<<"Frame ACK median/p95 (us)"<<median<<p95<<"pacing (Mbps)"<<rate;
    });
    auto approve=[&]{
        if (motion && route!=motionRoute) return;
        if (!local.isEmpty() && ready && !approved) {
            if (!rejected || local!=peer || local.size()!=6) {bad=true;loop.quit();return;}
            approved=true;host.approve();
        }
    };
    QObject::connect(&host,&Link::invitation,&loop,[&](QString s){
        ticket=s;
        auto invalid=Invite::parse(ticket);
        invalid.internet[0]^=1;
        wrong.join(invalid.text());
    });
    QObject::connect(&wrong,&Link::finished,&loop,[&](QString why){
        rejected=!why.isEmpty() && local.isEmpty();
        qInfo()<<"Rejected wrong internet token"<<rejected;
        QTimer::singleShot(200,&loop,[&]{client.join(ticket);});
    });
    QObject::connect(&client,&Link::verification,&loop,[&](QString s){peer=s;});
    QObject::connect(&host,&Link::pending,&loop,[&](QString s){local=s;approve();});
    QObject::connect(&client,&Link::waiting,&loop,[&]{
        QTimer::singleShot(250,&loop,[&]{ready=true;approve();});
    });
    QObject::connect(&client,&Link::route,&loop,[&](QString name){route=name;qInfo()<<"Network route"<<name;approve();});
    QObject::connect(&host,&Link::encoder,&loop,[&](int id,QString name){if (!id) qInfo()<<"Encoder"<<name;});
    QObject::connect(&client,&Link::ping,&loop,[&](double ms){
        ++pings;qInfo()<<"Application RTT (ms)"<<ms;
        if (motion) return;
        if (pings==1) {client.requestRate(3,0);host.revokeControl();}
        if (pings==2) rateCheck=count[3];
        if (pings==3) {
            if (count[3]!=rateCheck || count[0]<=count[3]) {bad=true;loop.quit();return;}
            client.requestRate(3,15);
        }
    });
    QObject::connect(&client,&Link::frame,&loop,[&](int id,Picture pic){
        if (motion && !count[id] && pic.image().size()!=cfg.screens[id].pixels) {bad=true;loop.quit();return;}
        const auto img=motion ? QImage{} : pic.image();
        if (!approved || pic.sequence<=quint32(count[id]) || (!motion && (img.size()!=cfg.screens[id].pixels ||
            qGreen(img.pixel(1,1))!=33 || qBlue(img.pixel(1,1))!=44))) {
            bad=true;loop.quit();return;
        }
        count[id]=int(pic.sequence);
        client.presented(id,pic.sequence);
        if (motion && pings>=6 && feedback==1 && count[0]>=10) {pass=route==motionRoute;loop.quit();return;}
        if (pings>=3 && count[3]>=rateCheck+5 && feedback==15 && *std::min_element(count.begin(),count.end())>=10 && !route.isEmpty()
             && (!forceRelay || route=="Via server")) {pass=true;loop.quit();}
    });
    for (auto *p:{&host,&client}) QObject::connect(p,&Link::finished,&loop,[&](QString msg){
        if (!msg.isEmpty()) qWarning()<<msg;
        loop.quit();
    });
    QTimer::singleShot(80000,&loop,&QEventLoop::quit);
    QTimer::singleShot(0,&loop,[&]{host.hostInternet(cfg);});
    loop.exec();
    QEventLoop drain;
    QObject::connect(&host,&Link::finished,&drain,[&](QString){closed=true;drain.quit();});
    client.stop();
    if(pass && !closed) {
        QTimer::singleShot(4500,&drain,&QEventLoop::quit);
        drain.exec();
    }
    bool clean=closed;
    host.stop();wrong.stop();
    qInfo()<<"Last acknowledged sequence per screen"<<count[0]<<count[1]<<count[2]<<count[3];
    verify(controls==1 && (motion || revoked),"Internet control or revocation failed");
    verify(pass && !bad && approved && rejected && clean,"Internet integration test failed");
    qInfo()<<"Matching verification code, consent, video and remote shutdown passed";
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
#ifndef FLUX_LITE
    av_log_set_level(AV_LOG_ERROR);
#endif
    try {
        if (app.arguments().contains("--quiet")) {
            // Nobody touches the displays meanwhile. What this prints says whether a capture started again.
            std::vector<std::unique_ptr<Capture>> all;
            for (const auto &d:displays()) all.push_back(capture(d,120,{}));
            QElapsedTimer t;t.start();
            std::vector<int> pictures(all.size());
            while (t.elapsed()<45000) for (size_t i=0;i<all.size();++i) if (all[i]->acquire(10)) {++pictures[i];all[i]->release();}
            for (size_t i=0;i<all.size();++i) qInfo()<<"Display"<<i+1<<"gave"<<pictures[i]<<"pictures in 45 s";
            return 0;
        }
#if defined(Q_OS_LINUX) && !defined(FLUX_X11_ONLY)
        QImage portrait(90,160,QImage::Format_RGBA8888);
        portrait.fill(Qt::green);
        auto canvas=fitPortalFrame(portrait,{320,160});
        verify(canvas.size()==QSize(320,160) && canvas.format()==QImage::Format_RGB32 &&
               canvas.pixelColor(114,80)==Qt::black && canvas.pixelColor(115,80)==Qt::green &&
               canvas.pixelColor(204,80)==Qt::green && canvas.pixelColor(205,80)==Qt::black,
               "Wayland display aspect ratio or border");
        verify(fitPortalFrame({},canvas.size()).isNull(),"Missing portal frame accepted");
#endif
        testRGB();
        testSound();
        testWeave();
        testOpeningFrame();
        testScaler(Mode::Weave);
        testScaler(Mode::Exact);
        testWatermark();
        test5K();
        testTickets();
        loopback(Mode::Exact,false);
        loopback(Mode::Weave,false);
        if (!Decoder::supportsAvc()) {
            loopback(Mode::Motion,false);
            loopback(Mode::Studio,false);
            qInfo()<<"Motion and Studio negotiated Weave without a local H.264 decoder";
        }
        liveControls();
        if (app.arguments().contains("--outage")) {interruptedSession();busyComputer();}
        micTest();
        if (app.arguments().contains("--scale")) benchScaler();
        if (app.arguments().contains("--internet")) internetTest(false);
        if (app.arguments().contains("--motionpath")) internetTest(false,true);
        if (app.arguments().contains("--relay")) {internetTest(true);micTest(true);}
        if (app.arguments().contains("--motion-relay")) internetTest(true,true);
        if (app.arguments().contains("--desktop")) {
#ifdef Q_OS_LINUX
            // A capture and the lookup of the displays often connect to the X server at the same moment.
            std::thread lookup([]{for (int i=0;i<300;++i) displays();});
            for (int i=0;i<300;++i) displays();
            lookup.join();
#endif
            for (auto m : {Mode::Motion,Mode::Studio,Mode::Exact,Mode::Weave}) loopback(m,true);
        }
        if (app.arguments().contains("--bench")) {
            for (auto s : {QSize(1920,1080),QSize(3840,2160)})
                for (auto m : {Mode::Weave,Mode::Motion,Mode::Studio,Mode::Exact}) bench(m,s,90);
        }
        if (app.arguments().contains("--stress")) {
            for (auto s : {QSize(1920,1080),QSize(3840,2160)}) {
                qInfo()<<"128x128 update, native damage";bench(Mode::Weave,s,120);
                qInfo()<<"128x128 update, no damage hints";bench(Mode::Weave,s,60,false);
                qInfo()<<"Random noise on every pixel";bench(Mode::Weave,s,20,true,true);
            }
        }
    } catch (const std::exception &e) { qCritical()<<e.what(); return 1; }
    return 0;
}
