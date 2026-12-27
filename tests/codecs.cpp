// Motion as VP9 made by the processor and as AV1: pictures through encoder and
// decoder, the target of the connection while it runs, the choice between
// codecs, damaged streams, and whole sessions with viewers that show different
// things. --measure compares it with Weave 2 on generated desktops. Exits with
// 77, which CTest reports as skipped, where this FFmpeg has no libvpx.
#include "desk.h"
#include "link.h"
#include "media.h"
#include "crew.h"
#include "screen.h"
#include <QGuiApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QSslSocket>
#include <QRandomGenerator>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <stdexcept>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
}
using namespace flux;
namespace {
void verify(bool ok,const QString &message) {if (!ok) throw std::runtime_error(message.toStdString());}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
double psnr(const QImage &a,const QImage &b) {
    double error=0;
    for (int y=0;y<a.height();++y) {
        const auto *p=reinterpret_cast<const QRgb *>(a.constScanLine(y)),*q=reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x=0;x<a.width();++x) for (int s:{0,8,16}) {const int d=int(p[x]>>s&255)-int(q[x]>>s&255);error+=d*d;}
    }
    return error ? 10*std::log10(65025.0*3*a.width()*a.height()/error) : 99;
}
// A generated desktop as a capture. With hints, only what changed is valid.
struct Stage final : Capture {
    Desk desk;QString kind;QImage part;int n=-1;bool hints;
    std::vector<weave::Box> boxes;
    Stage(QSize size,const QString &k,bool sparse=false):desk(size),kind(k),hints(sparse) {
        if (kind=="text") desk.startTyping();
        if (kind=="scroll") desk.show(Desk::Browser);
        boxes=desk.takeDamage();
    }
    bool acquire(int) override {
        ++n;
        const auto size=desk.frame().size();
        if (kind=="text") {if (n%6==0) desk.type(QChar("the quick brown fox"[n/6%19]));}
        else if (kind=="scroll") desk.scroll(n/90%2?-9:9);
        else if (kind=="video") desk.video(n,{size.width()/4/2*2,size.height()/5/2*2,size.width()/2,size.height()/2});
        else if (kind=="film") desk.video(n,{{},size});
        boxes=desk.takeDamage();
        return true;
    }
    QImage pixels() override {return desk.frame();}
    QImage sparsePixels() override {
        if (!hints || boxes.empty()) return desk.frame();
        part=QImage(desk.frame().size(),QImage::Format_RGB32);part.fill(0xff00ff); // What nobody may read.
        for (const auto &b:boxes) for (int y=b.y;y<b.y+b.height;++y) memcpy(part.scanLine(y)+4*b.x,desk.frame().constScanLine(y)+4*b.x,size_t(b.width)*4);
        return part;
    }
    bool nativeDamage() const override {return hints;}
    std::span<const weave::Box> damage() const override {return boxes;}
    void release() override {}
};
QString times(QList<int> us) {
    std::sort(us.begin(),us.end());
    return QString("%1 / %2 ms").arg(us[us.size()/2]/1000.0,0,'f',1).arg(us[us.size()*95/100]/1000.0,0,'f',1);
}
Config motion(int mbps=80) {Config cfg;cfg.mode=Mode::Motion;cfg.fps=60;cfg.mbps=mbps;return cfg;}
void roundtrip(QSize size,const QString &kind,bool sparse,bool hardware) {
    Stage src(size,kind,sparse);
    Encoder encoder(size,motion());encoder.allowVideo({false,true,false});
    Decoder decoder(size,hardware);
    double worst=99;QString by;
    for (int i=0;i<40;++i) {
        src.acquire(0);
        auto packet=encoder.encode(src);
        if (packet.data.isEmpty()) {verify(kind=="text" && i,"VP9 left out a picture that changed");continue;}
        verify(packet.codec==Codec::VP9,"another codec than VP9");
        packet.sequence=quint32(i+1);
        const auto pic=decoder.decode(packet);
        verify(pic.yuv && pic.codec==Codec::VP9,"no picture came out");
        by=pic.decoder;
        if (i%8==0 || i==39) worst=std::min(worst,psnr(pic.image(),src.desk.frame()));
        QThread::msleep(8);
    }
    qInfo().noquote()<<QString("  %1x%2 %3%4 through %5: at least %6 dB").arg(size.width()).arg(size.height()).arg(kind,sparse?", only changes":"",by).arg(worst,0,'f',1);
    verify(worst>=(kind=="text" || kind=="scroll"?28:32),"VP9 looks too bad");
}
// It follows the connection while it runs, without whole new pictures, and
// what was coarse gets sharp once nothing moves.
void follows() {
    const QSize size(1280,720);
    Stage src(size,"film");
    Encoder encoder(size,motion());encoder.allowVideo({false,true,false});
    Decoder decoder(size,false);
    quint32 sequence=0;
    QImage shown;
    const auto run=[&](int kbps,int pictures){
        encoder.setTargetKbps(kbps);
        qint64 bytes=0;
        QElapsedTimer clock;clock.start();
        for (int i=0;i<pictures;++i) {
            src.acquire(0);
            auto packet=encoder.encode(src);
            packet.sequence=++sequence;
            if (i>=pictures/2) bytes+=packet.data.size();
            shown=decoder.decode(packet).image();
            while (clock.nsecsElapsed()/1000<(i+1)*16667LL) QThread::usleep(500);
        }
        return bytes*8*60/(pictures-pictures/2)/1000;
    };
    const auto fast=run(40000,60),slow=run(600,80),again=run(40000,60);
    verify(slow<1800 && fast>slow*3 && again>slow*2,QString("%1, %2 and %3 kbit/s do not follow the target").arg(fast).arg(slow).arg(again));
    run(600,30);
    const auto before=psnr(shown,src.desk.frame());
    verify(encoder.coarse(),"a coarse picture passes for a sharp one");
    int steps=0;
    for (;encoder.coarse() && steps<60;++steps) {
        QThread::msleep(40);
        auto packet=encoder.refine();
        verify(!packet.data.isEmpty() && packet.codec==Codec::VP9,"it does not get sharper");
        packet.sequence=++sequence;
        shown=decoder.decode(packet).image();
    }
    const auto after=psnr(shown,src.desk.frame());
    verify(!encoder.coarse() && after>=before+1 && after>=36,QString("%1 dB became %2 dB in %3 steps").arg(before).arg(after).arg(steps));
    qInfo().noquote()<<QString("VP9 follows the connection: %1, %2 and %3 kbit/s for 40, 0.6 and 40 Mbit/s. At rest %4 dB become %5 dB in %6 steps")
        .arg(fast).arg(slow).arg(again).arg(before,0,'f',1).arg(after,0,'f',1).arg(steps);
}
// A picture that takes many times what the connection carries gets sharp all
// the same once it rests, also while someone types in it, and no single step
// is so large that the next change has to wait for long behind it.
// It is grey, as video keeps only a quarter of the colors. Of colored noise it
// never shows more than 12.5 dB.
struct Grain final : Capture {
    QImage image;QRandomGenerator any{5};bool typing=false;
    explicit Grain(QSize size):image(size,QImage::Format_RGB32) {}
    void fill(QRect area) {
        for (int y=area.top();y<=area.bottom();++y) for (int x=area.left();x<=area.right();++x)
            reinterpret_cast<quint32 *>(image.scanLine(y))[x]=0xff000000|(any.generate()&255)*0x010101;
    }
    bool acquire(int) override {fill(typing?QRect(64,64,16,16):image.rect());return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
void settles() {
    constexpr int kbps=2000;
    for (const bool typing:{false,true}) {
        Grain src({640,360});
        Encoder encoder(src.image.size(),motion());encoder.allowVideo({false,true,false});encoder.setTargetKbps(kbps);
        Decoder decoder(src.image.size(),false);
        quint32 sequence=0;
        QImage shown;
        const auto show=[&](Packet packet){
            verify(!packet.data.isEmpty() && packet.codec==Codec::VP9,"no picture");
            packet.sequence=++sequence;shown=decoder.decode(packet).image();
            return packet.data.size();
        };
        for (int i=0;i<12;++i) {src.acquire(0);show(encoder.encode(src));QThread::msleep(16);}
        const auto before=psnr(shown,src.image);
        verify(encoder.coarse(),"so much noise passes for a sharp picture");
        src.typing=typing;
        int steps=0;
        qsizetype most=0;
        for (;encoder.coarse() && steps<150;++steps) {
            QThread::msleep(40);
            const bool key=typing && steps%3==2;
            if (key) src.acquire(0);
            most=qMax(most,show(key?encoder.encode(src):encoder.refine()));
        }
        const auto after=psnr(shown,src.image);
        const auto text=QString("%1 dB became %2 dB in %3 steps, of which the largest takes the connection %4 ms").arg(before,0,'f',1).arg(after,0,'f',1).arg(steps).arg(most*8/kbps);
        verify(!encoder.coarse() && before<30 && after>=36 && most*8/kbps<600,text+(typing?" while typing":""));
        qInfo().noquote()<<"  Noise at rest"<<(typing?"while typing:":"alone:")<<text;
    }
}
// What a host sends with what the viewer shows, also when that changes.
void choice() {
    const QSize size(640,360);
    Stage src(size,"video");
    Encoder encoder(size,motion());
    Decoder decoder(size);
    quint32 sequence=0;
    const auto step=[&](Encoder::Shows shows,int pictures=3){
        encoder.allowVideo(shows);
        Codec codec{};
        for (int i=0;i<pictures;++i) {
            src.acquire(0);
            auto packet=encoder.encode(src);
            verify(!packet.data.isEmpty(),"no picture");
            packet.sequence=++sequence;codec=packet.codec;
            verify(psnr(decoder.decode(packet).image(),src.desk.frame())>=26,"a change of codecs damaged the picture");
            QThread::msleep(8);
        }
        return codec;
    };
    Encoder::testWithoutCards(true);
    verify(step({true,false,false})==Codec::Weave,"an earlier viewer got something new");
    verify(step({true,true,false})==Codec::VP9,"no VP9 where no graphics card makes video");
    verify(step({true,false,false})==Codec::Weave,"VP9 for a viewer that no longer shows it");
    verify(step({false,true,true})==Codec::VP9,"no VP9 for a viewer without H.264");
    Encoder::testWithoutCards(false);
    // With a graphics card it stays with H.264 as before.
    const auto card=step({true,false,false}),also=step({true,true,false});
    verify(card==also || also==Codec::VP9,"VP9 took the place of a graphics card");
    if (card==Codec::AVC420) verify(step({false,true,false})==Codec::VP9 && step({true,true,false})==Codec::AVC420,"the way from H.264 to VP9 and back");
    qInfo()<<"The codec follows what the viewer shows, here"<<(card==Codec::AVC420?"H.264 from the graphics card first":"without a graphics card");
}
QList<QByteArray> stream(const char *name,QSize size,int frames) {
    const auto *codec=avcodec_find_encoder_by_name(name);
    auto *ctx=codec ? avcodec_alloc_context3(codec) : nullptr;
    QList<QByteArray> out;
    if (!ctx) return out;
    ctx->width=size.width();ctx->height=size.height();ctx->time_base={1,30};ctx->framerate={30,1};ctx->pix_fmt=AV_PIX_FMT_YUV420P;ctx->bit_rate=2000000;ctx->max_b_frames=0;
    AVDictionary *opts=nullptr;
    if (!strcmp(name,"libsvtav1")) {ctx->bit_rate=0;av_dict_set(&opts,"preset","11",0);av_dict_set(&opts,"crf","40",0);av_dict_set(&opts,"svtav1-params","pred-struct=1",0);}
    else {av_dict_set(&opts,"deadline","realtime",0);av_dict_set(&opts,"cpu-used","8",0);av_dict_set(&opts,"lag-in-frames","0",0);}
    verify(avcodec_open2(ctx,codec,&opts)>=0,"the test encoder did not start");
    av_dict_free(&opts);
    auto *f=av_frame_alloc();auto *pkt=av_packet_alloc();
    f->format=ctx->pix_fmt;f->width=ctx->width;f->height=ctx->height;
    verify(av_frame_get_buffer(f,32)>=0,"Out of memory");
    const auto collect=[&]{while (avcodec_receive_packet(ctx,pkt)>=0) {out<<QByteArray(reinterpret_cast<const char *>(pkt->data),pkt->size);av_packet_unref(pkt);}};
    for (int i=0;i<frames;++i) {
        verify(av_frame_make_writable(f)>=0,"Frame not writable");
        for (int p=0;p<3;++p) for (int y=0;y<(p?f->height/2:f->height);++y) for (int x=0;x<(p?f->width/2:f->width);++x)
            f->data[p][y*f->linesize[p]+x]=uint8_t(x*3+y*2+i*5+p*60);
        f->pts=i;verify(avcodec_send_frame(ctx,f)>=0,"the test encoder failed");collect();
    }
    avcodec_send_frame(ctx,nullptr);collect();
    av_packet_free(&pkt);av_frame_free(&f);avcodec_free_context(&ctx);
    return out;
}
void malformed() {
    av_log_set_level(AV_LOG_QUIET);
    const QSize size(320,240);
    const auto refused=[&](const QList<QByteArray> &packets,Codec codec,QSize at,bool gpu){
        Decoder decoder(at,gpu);
        for (int i=0;i<packets.size();++i) {
            Packet p;p.codec=codec;p.sequence=quint32(i+1);p.data=packets[i];
            Picture pic;
            try {pic=decoder.decode(p);} catch (const std::exception &) {return true;}
            verify(pic.yuv && pic.yuv->width==at.width() && pic.yuv->height==at.height() &&
                   (pic.yuv->format==AV_PIX_FMT_YUV420P || pic.yuv->format==AV_PIX_FMT_NV12),"the decoder let another picture through");
            pic.image();
        }
        return false;
    };
    const auto vp9=stream("libvpx-vp9",size,3),av1=stream("libsvtav1",size,3);
    int failed=0;
    // Without a graphics card that helps, both come from the processor. FFmpeg's own AV1 cannot do that.
    Decoder::testWithoutCards(true);
    verify(!refused(vp9,Codec::VP9,size,true) && (av1.isEmpty() || !Decoder::supportsAv1() || !refused(av1,Codec::AV1,size,true)),"no picture without a graphics card");
    Decoder::testWithoutCards(false);
    for (const bool gpu:{false,true}) {
        verify(!refused(vp9,Codec::VP9,size,gpu),"a valid VP9 stream was refused");
        if (!av1.isEmpty() && Decoder::supportsAv1()) {
            verify(!refused(av1,Codec::AV1,size,gpu),"a valid AV1 stream was refused");
            verify(refused(av1,Codec::VP9,size,gpu) && refused(vp9,Codec::AV1,size,gpu) && refused(av1,Codec::AV1,{640,480},gpu),"another codec or size passed");
        }
        verify(refused(vp9,Codec::AVC420,size,gpu) && refused(vp9,Codec::Deep,size,gpu) && refused(vp9,Codec::VP9,{640,480},gpu),"VP9 passed as something else");
        for (const auto codec:{Codec::VP9,Codec::AV1}) for (const auto &noise:{QByteArray(4096,'\x5a'),QByteArray(3,'\xff'),QByteArray(1,'\0'),QByteArray(70000,'\0')})
            verify(refused({noise},codec,size,gpu),"noise passed as video");
        // Damaged pictures may fail or show damage. Nothing else may happen.
        std::mt19937 random(9);
        for (int i=0;i<200;++i) {
            const bool other=i%2 && !av1.isEmpty();
            auto packets=other?av1:vp9;
            auto &target=packets[i%3];
            if (i%4<2) target.truncate(int(random()%quint32(target.size())));
            else for (int k=0;k<1+i%5;++k) target[int(random()%quint32(target.size()))]^=char(1<<(random()%8));
            failed+=refused(packets,other?Codec::AV1:Codec::VP9,size,gpu);
        }
    }
    av_log_set_level(AV_LOG_ERROR);
    qInfo()<<"The decoder refused other codecs, sizes and noise, and survived 400 damaged streams, of which"<<failed<<"failed";
}
// Several at once, as for more displays and viewers, leave each other time and the computer some for the rest.
void sharing() {
    const QSize size(640,360);
    std::vector<std::unique_ptr<Encoder>> all;
    std::vector<std::unique_ptr<Stage>> stages;
    const auto work=[&](size_t i,int pictures){for (int n=0;n<pictures;++n) {stages[i]->acquire(0);verify(!all[i]->encode(*stages[i]).data.isEmpty(),"no picture");}};
    for (int i=0;i<8;++i) {
        stages.push_back(std::make_unique<Stage>(size,"video"));
        all.push_back(std::make_unique<Encoder>(size,motion()));all.back()->allowVideo({false,true,false});
    }
    QThread::msleep(1100); // Those of the tests before.
    work(0,6);
    const auto alone=all[0]->spacingUs();
    for (size_t i=1;i<all.size();++i) work(i,1);
    const auto together=all[0]->spacingUs();
    const int processors=weave::Crew::processors(),threads=std::clamp(processors/3,1,4);
    const double share=std::max(1.,2.*threads*8/processors)/std::max(1.,2.*threads/processors);
    verify(alone>0 && std::abs(double(together)/double(alone)-share)<0.05,QString("eight encoders rest %1 us after a picture, and one %2 us").arg(together).arg(alone));
    QThread::msleep(1100);
    verify(all[0]->spacingUs()<=alone,"those whose display stands still count");
    qInfo().noquote()<<QString("Eight VP9 encoders at once rest %1 times as long as one").arg(share,0,'f',1);
}
struct Result {QList<int> codecs;Abilities abilities=0;bool ended=false;QString why,name;QImage last;int frames=0;};
const QSize sessionSize(640,360);
// Of a host with or without a graphics card and a viewer that lacks something.
// `failsAt`: from that picture on, the viewer cannot decode VP9 anymore.
Result session(bool quic,bool cards,bool avc,Abilities missing,bool oldHost,int frames=40,int failsAt=0) {
    Encoder::testWithoutCards(!cards);
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Stage>(d.pixels,"video");}),viewer;
    viewer.limitAbilities(~missing);
    if (!avc) viewer.withoutAvc();
    if (oldHost) host.limitAbilities(~Abilities(Vp9Video|Av1Video));
    Result r;
    QObject here;
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::encoder,&here,[&](int,QString name){r.name=name;});
    QObject::connect(&viewer,&Link::abilitiesChanged,&here,[&](Abilities a){r.abilities=a;});
    QObject::connect(&viewer,&Link::finished,&here,[&](QString why){r.ended=true;r.why=why;});
    QObject::connect(&viewer,&Link::frame,&here,[&](int id,const Picture &p){
        if (r.codecs.isEmpty() || r.codecs.last()!=int(p.codec)) r.codecs.append(int(p.codec));
        if (++r.frames==failsAt) Decoder::testFailing(1<<int(Codec::VP9));
        viewer.presented(id,p.sequence);
    });
    auto cfg=motion(40);cfg.fps=30;
    cfg.screens.append({"one","One",{{},sessionSize},sessionSize});
    if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
    else host.host(cfg,QHostAddress::LocalHost,0);
    until(quic?20000:10000,[&]{return r.ended || r.frames>=frames;});
    QObject::disconnect(&viewer,nullptr,&here,nullptr);
    viewer.stop();host.stop();
    Encoder::testWithoutCards(false);
    static const QStringList names{"RGB","H.264","H.264 4:4:4","Weave","Weave 2","HDR","H.265 4:4:4","VP9","AV1"};
    QStringList seen;for (int c:r.codecs) seen<<names.value(c,"?");
    qInfo().noquote()<<QString("  %1, %2, %3%4%5: %6 in %7 pictures%8").arg(quic?"QUIC":"TLS",cards?"graphics card":"no graphics card",avc?"H.264":"no H.264",
        missing?", earlier viewer":"",oldHost?", earlier host":"",seen.join(" then ")).arg(r.frames).arg(r.ended?", ended: "+r.why:QString());
    verify(!r.ended && r.frames>=frames,"a session did not go on");
    return r;
}
void sessions(bool quic) {
    const QList<int> vp9{int(Codec::VP9)},weave{int(Codec::Weave)},newer{int(Codec::Weave2)},avc{int(Codec::AVC420)};
    const Abilities both=Vp9Video|Av1Video;
    auto r=session(quic,false,true,0,false);
    verify(r.codecs==vp9 && (r.abilities&Vp9Video) && r.name.startsWith("VP9"),"a host without a graphics card sends no VP9");
    // Earlier versions get what they got before.
    verify(session(quic,false,true,both,false).codecs==weave && session(quic,false,true,0,true).codecs==weave,"an earlier version got something new");
    // A viewer that only lacks H.264 keeps its video.
    verify(session(quic,true,false,0,false).codecs==vp9,"a viewer without H.264 was sent Weave");
    verify(session(quic,true,false,both,false).codecs==newer,"a viewer without any video got some");
    r=session(quic,true,true,0,false);
    verify(r.codecs==avc || r.codecs==vp9,"the graphics card was left out");
    // A decoder that turns out not to work, at once or in the middle, is no end. The host goes on in another way.
    Decoder::testFailing(1<<int(Codec::VP9));
    r=session(quic,false,true,0,false);
    verify(r.codecs==weave && !(r.abilities&Vp9Video),"a session without a decoder for VP9");
    verify(session(quic,true,false,0,false).codecs==weave,"a session without H.264 and without a decoder for VP9");
    Decoder::testFailing(0);
    r=session(quic,false,true,0,false,60,20);
    Decoder::testFailing(0);
    verify(r.codecs==QList<int>({int(Codec::VP9),int(Codec::Weave)}) && !(r.abilities&Vp9Video),"a decoder that fails in the middle");
}
// Times and sizes at the same rate as Weave 2, for the guide.
void measure() {
    for (const auto size:{QSize(1920,1080),QSize(2560,1440)}) for (const auto *kind:{"text","scroll","video","film"}) {
        constexpr int frames=180;
        QList<int> encode,decode,weaveTook;
        qint64 bytes=0,weaveBytes=0;double quality=0;int looked=0;
        Stage src(size,kind,true);
        Encoder encoder(size,motion());encoder.allowVideo({false,true,false});
        Decoder decoder(size,false);
        weave::HostScreen screen(size.width(),size.height(),true);
        Decoder other(size);
        double exact=0;quint32 parts=0;
        const auto begun=micros();
        QImage last;
        for (int i=0;i<frames;++i) {
            src.acquire(0);
            auto packet=encoder.encode(src);
            if (!packet.data.isEmpty()) {
                packet.sequence=quint32(i+1);
                const auto pic=decoder.decode(packet);
                if (i>10) {encode<<int(packet.encodeUs);decode<<int(pic.decodeUs);bytes+=packet.data.size();}
                if (i%30==29) {quality+=psnr(pic.image(),src.desk.frame());++looked;}
            }
            const auto start=micros();
            screen.update(src.desk.view(),src.boxes,i>0,start);
            weave::Allowance allowance;
            allowance.room=1<<20;allowance.soon=300000;allowance.pens=weave::Crew::usual();
            allowance.text=allowance.pens*25000;allowance.tiles=allowance.pens*96;allowance.finest=12;allowance.film=true;
            qint64 made=0;
            Picture shown;
            for (int turn=0;turn<12;++turn) {
                const auto part=screen.next(allowance,micros());
                if (part.empty()) break;
                made+=qint64(part.size());
                Packet p;p.codec=Codec::Weave2;p.sequence=++parts;p.data=QByteArray(reinterpret_cast<const char *>(part.data()),qsizetype(part.size()));
                shown=other.decode(p);
                if (screen.progress().whole) break;
            }
            screen.tidy();
            if (i%30==29) {if (!shown.empty()) last=shown.image();exact+=qMin(60.,psnr(last,src.desk.frame()));}
            if (i>10 && made) {weaveTook<<int(micros()-start);weaveBytes+=made;}
            while (micros()-begun<(i+1)*16667LL) QThread::usleep(300);
        }
        const auto mbit=[&](qint64 b){return QString::number(b*8.*60/(frames-11)/1e6,'f',1);};
        qInfo().noquote()<<QString("%1x%2 %3: VP9 encode %4, decode %5, %6 Mbit/s, %7 dB | Weave 2 encode and decode %8, %9 Mbit/s, %10 dB").arg(size.width()).arg(size.height()).arg(QString::fromLatin1(kind),-6)
            .arg(times(encode),times(decode),mbit(bytes)).arg(looked?quality/looked:0,0,'f',1).arg(weaveTook.isEmpty()?QString("-"):times(weaveTook),mbit(weaveBytes)).arg(exact/(frames/30),0,'f',1);
    }
}
}
int main(int argc,char **argv) {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QGuiApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    av_log_set_level(AV_LOG_ERROR);
    qputenv("SVT_LOG","1");
    if (!Encoder::supportsVp9()) {qInfo()<<"This FFmpeg has no libvpx, or this computer too few processors";return 77;}
    try {
        if (app.arguments().contains("--measure")) {measure();return 0;}
        malformed();
        for (const auto &kind:{QString("text"),QString("scroll"),QString("video")}) for (const bool sparse:{false,true}) roundtrip({1280,720},kind,sparse,sparse);
        roundtrip({1920,1080},"film",true,true);
        follows();settles();choice();sharing();
        sessions(false);sessions(true);
    } catch (const std::exception &e) {qCritical().noquote()<<e.what();return 1;}
    qInfo()<<"VP9 and AV1 passed";
    return 0;
}
