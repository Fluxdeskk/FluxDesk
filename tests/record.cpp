// Recordings: where sound goes on the clock of the pictures, the files of this
// edition for minutes of generated time, the thread that makes them from
// shared pictures, a process that is killed in the middle, a disk that fills
// up, a computer that sleeps, and what a session starts, announces and ends.
// ffprobe and ffmpeg check the files where they are installed. Nothing is
// captured or played.
#include "awake.h"
#include "collaboration.h"
#include "language.h"
#include "link.h"
#include "recorder.h"
#include "recordingindex.h"
#include "sessionrecorder.h"
#include <QCoreApplication>
#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>
#include <cmath>
#include <numbers>
#include <random>
#include <stdexcept>
#include <thread>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/log.h>
}
#endif
using namespace flux;
using Kind=MovieFile::Kind;
namespace {
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
template<class Pred> bool until(Pred pred,int ms=8000) {
    QElapsedTimer timer;timer.start();
    while (!pred() && timer.elapsed()<ms) {QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(2);}
    return pred();
}
QString tool(const char *name) {
    const auto found=QStandardPaths::findExecutable(name);
    return found.isEmpty()?QStandardPaths::findExecutable(name,{"/opt/homebrew/bin","/usr/local/bin","/usr/bin"}):found;
}
QByteArray run(const QString &program,const QStringList &args,int *code=nullptr) {
    QProcess p;
    p.start(program,args);
    check(p.waitForFinished(60000),"a tool did not end: "+program);
    if (code) *code=p.exitCode();
    return p.readAllStandardOutput();
}
// What ffprobe says of a file, by the kind of the stream.
struct Facts {bool known=false;double duration=0,video=0,audio=0,start=0;QSize size;QString codec,sound;int frames=0;};
Facts facts(const QString &path,bool count=false) {
    Facts f;
    const auto probe=tool("ffprobe");
    if (probe.isEmpty()) return f;
    QStringList args{"-v","error","-print_format","json","-show_format","-show_streams"};
    if (count) args<<"-count_packets";
    const auto root=QJsonDocument::fromJson(run(probe,args<<path)).object();
    f.known=true;f.duration=root["format"].toObject()["duration"].toString().toDouble();
    for (const auto &value:root["streams"].toArray()) {
        const auto s=value.toObject();
        if (s["codec_type"]=="video") {
            f.codec=s["codec_name"].toString();f.size={s["width"].toInt(),s["height"].toInt()};f.video=s["duration"].toString().toDouble();
            f.start=s["start_time"].toString().toDouble();f.frames=s["nb_read_packets"].toString().toInt();
        } else {f.sound=s["codec_name"].toString();f.audio=s["duration"].toString().toDouble();}
    }
    return f;
}
// Decodes all of it. Returns what ffmpeg complained about.
QByteArray decoded(const QString &path) {
    const auto ffmpeg=tool("ffmpeg");
    if (ffmpeg.isEmpty()) return {};
    QProcess p;p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(ffmpeg,{"-v","error","-xerror","-i",path,"-fps_mode","vfr","-f","null","-"});
    check(p.waitForFinished(120000),"decoding did not end");
    const auto said=p.readAll();
    return p.exitCode()?said+" (exit "+QByteArray::number(p.exitCode())+")":said;
}
// A tone for a part of a second.
QByteArray tone(qint64 from,int count,bool on) {
    QByteArray pcm(count*4,0);
    if (on) for (int i=0;i<count;++i) {
        const auto v=qint16(std::lround(12000*std::sin(double(from+i)*2*std::numbers::pi*880/48000)));
        qToLittleEndian(v,pcm.data()+4*i);qToLittleEndian(v,pcm.data()+4*i+2);
    }
    return pcm;
}
// The first moment of each second in which something is heard, in seconds.
QList<double> onsets(const QByteArray &pcm,int channels=2) {
    QList<double> list;
    const auto *s=reinterpret_cast<const qint16 *>(pcm.constData());
    const auto count=pcm.size()/2/channels;
    qint64 quiet=48000;
    for (qint64 i=0;i<count;++i) {
        if (std::abs(int(s[i*channels]))>3000) {if (quiet>4800) list<<double(i)/48000;quiet=0;}
        else ++quiet;
    }
    return list;
}
void soundLine() {
    std::mt19937 random(7);
    // A beep at each full second for twelve minutes, from a sound card that
    // runs a little fast or slow, over a network that delays pieces, now and
    // then holds them up for a third of a second and loses some.
    for (const double clock:{1.0,1.00015,0.99985}) {
        SoundLine line;
        QByteArray all;
        const qint64 end=12*60;
        qint64 sample=0,held=0,asked=0;
        std::vector<std::pair<qint64,QByteArray>> network;
        while (sample<end*48000) {
            const double at=double(sample+480)/48000/clock*1e6;
            const bool lost=random()%2000==0;
            if (!held && random()%3000==0) held=qint64(at)+330000;
            if (held && at>held) held=0;
            qint64 arrives=held?held:qint64(at)+20000+qint64(random()%25000);
            if (!network.empty()) arrives=qMax(arrives,network.back().first);
            // Sound of the first second here is what the picture showed then.
            const auto second=double(sample)/48000/clock;
            if (!lost) network.push_back({arrives,tone(sample,480,second-std::floor(second)<0.2)});
            sample+=480;
        }
        size_t next=0;
        for (qint64 now=0;now<end*1000000;now+=100000) {
            while (next<network.size() && network[next].first<=now) {line.add(network[next].second,network[next].first);++next;}
            asked=now;all+=line.take(now);
        }
        all+=line.end(end*1000000);
        check(all.size()==end*48000*4,"the sound is not as long as the recording");
        const auto heard=onsets(all);
        check(heard.size()>=end-3 && heard.size()<=end+3,QString("%1 beeps in %2 seconds").arg(heard.size()).arg(end));
        double worst=0;
        for (const auto at:heard) worst=qMax(worst,std::abs(at-std::round(at)-0.02));
        check(worst<0.045,QString("a beep was %1 ms off with a clock of %2").arg(worst*1000,0,'f',1).arg(clock));
    }
    // Nothing for a while, as when a program stops playing, and then sound again.
    SoundLine line;QByteArray all;
    for (int i=0;i<100;++i) line.add(tone(i*480,480,true),(i+1)*10000);
    for (qint64 now=0;now<=10000000;now+=100000) all+=line.take(now);
    for (int i=0;i<100;++i) line.add(tone(i*480,480,true),10000000+(i+1)*10000);
    all+=line.take(11500000);all+=line.end(12000000);
    const auto heard=onsets(all);
    check(heard.size()==2 && std::abs(heard[0])<0.02 && std::abs(heard[1]-10)<0.02 && all.size()==12*48000*4,"a pause moved the sound");
    // Nonsense changes nothing.
    line.add("abc",0);line.add({},0);
    check(line.end(12000000).isEmpty(),"half a sample was taken");
    // A clock that jumps ahead by hours. That is a lot of silence, and none of it is large.
    SoundLine late;
    qint64 samples=0,beep=-1;
    const qint64 hours=2*3600;
    const auto drain=[&](const std::function<QByteArray()> &next){
        for (;;) {
            const auto pcm=next();
            const auto count=pcm.size()/4;
            check(count<=SoundLine::most+480,QString("%1 MB of silence in one piece").arg(pcm.size()>>20));
            const auto *s=reinterpret_cast<const qint16 *>(pcm.constData());
            for (qint64 i=0;beep<0 && samples>48000*60 && i<count;++i) if (std::abs(int(s[2*i]))>3000) beep=samples+i;
            samples+=count;
            if (count<SoundLine::most/2) return;
        }
    };
    for (int i=0;i<100;++i) late.add(tone(i*480,480,true),(i+1)*10000);
    drain([&]{return late.take(1500000);});
    for (int i=0;i<100;++i) late.add(tone(i*480,480,true),hours*1000000+(i+1)*10000);
    drain([&]{return late.take(hours*1000000+1500000);});
    check(std::abs(double(beep)/48000-hours)<0.02,QString("sound after the jump is at %1 s").arg(double(beep)/48000));
    drain([&]{return late.end(2*hours*1000000);});
    check(samples==2*hours*48000 && late.length()==samples,"the sound after a jump is not as long as the recording");
    qInfo()<<"Sound stays within 45 ms of its picture for twelve minutes of jitter, bursts, losses and a clock that runs off";
}
// A page of text that scrolls, a field that is white for the first fifth of each second, and the time.
QImage page(QSize size,double second) {
    static QImage text;
    if (text.width()!=size.width()) {
        text=QImage(size.width(),size.height()*2,QImage::Format_RGB32);text.fill(Qt::white);
        QPainter p(&text);QFont font("Helvetica");font.setPixelSize(15);p.setFont(font);
        for (int y=20;y<text.height();y+=20) p.drawText(12,y,QString("%1  The quick brown fox jumps over the lazy dog, and %2 pages follow. ").arg(y).arg(y*7%93).repeated(4));
    }
    QImage image(size,QImage::Format_RGB32);
    QPainter p(&image);
    p.drawImage(0,0,text,0,int(second*40)%size.height(),size.width(),size.height());
    p.fillRect(size.width()/4,0,size.width()/2,size.height()/2,second-std::floor(second)<0.2?Qt::white:Qt::black);
    p.fillRect(size.width()/2,size.height()/2,int(second*30)%(size.width()/2),20,QColor(200,60,40));
    return image;
}
// How far the light and the beep of each second are apart in a file.
// A computer that is busy with other tests may show one light late, so only
// files that were written without a clock have to be exact each time.
void synchronous(const QString &path,int seconds,bool exact) {
    const auto ffmpeg=tool("ffmpeg");
    if (ffmpeg.isEmpty()) return;
    const auto pcm=run(ffmpeg,{"-v","error","-i",path,"-map","0:a","-f","s16le","-ac","2","-ar","48000","-"});
    const auto grey=run(ffmpeg,{"-v","error","-i",path,"-map","0:v","-vf","crop=iw/4:ih/4:iw*3/8:ih/4,scale=2:2,format=gray","-fps_mode","cfr","-r","100","-f","rawvideo","-"});
    const auto beeps=onsets(pcm);
    QList<double> lights;
    bool dark=true;
    for (qsizetype i=0;i+4<=grey.size();i+=4) {
        const bool bright=quint8(grey[i])>128;
        if (bright && dark) lights<<double(i/4)/100;
        dark=!bright;
    }
    check(beeps.size()>=seconds-1 && lights.size()>=seconds-1,QString("%1 beeps and %2 lights in %3 s").arg(beeps.size()).arg(lights.size()).arg(seconds));
    QList<double> apart;
    for (const auto beep:beeps) {
        double nearest=9;
        for (const auto light:lights) nearest=qMin(nearest,std::abs(light-beep));
        apart<<nearest;
    }
    std::sort(apart.begin(),apart.end());
    const auto worst=exact?apart.last():apart[apart.size()/2];
    const auto list=[](const QList<double> &times){QStringList all;for (const auto t:times) all<<QString::number(t,'f',2);return all.join(' ');};
    // Both depend on when this computer gets to it, so a busy one gets more room.
    check(worst<(qEnvironmentVariableIsSet("GITHUB_ACTIONS")?0.25:0.12),QString("light and beep are %1 ms apart: %2 | %3").arg(worst*1000,0,'f',0).arg(list(lights).left(200),list(beeps).left(200)));
    qInfo().noquote()<<QString("  %1: light and beep %2 ms apart").arg(QFileInfo(path).fileName()).arg(worst*1000,0,'f',0);
}
void look(const Facts &f,Kind kind,double seconds,QSize size,bool sound) {
    if (!f.known) return;
    const QStringList codecs=kind==Kind::MP4?QStringList{"h264"}:kind==Kind::WebM?QStringList{"vp9","av1"}:kind==Kind::AVI?QStringList{"mjpeg"}:QStringList{"apng"};
    check(codecs.contains(f.codec),"another codec: "+f.codec);
    check(f.size==size,QString("another size: %1x%2").arg(f.size.width()).arg(f.size.height()));
    constexpr double late=0.25; // A busy computer ends it a moment later. synchronous() looks at the exact times inside.
    check(std::abs(f.duration-seconds)<=late,QString("%1 s instead of %2").arg(f.duration).arg(seconds));
    check(!sound || f.sound==(kind==Kind::MP4?"aac":kind==Kind::WebM?"opus":"pcm_s16le"),"another sound: "+f.sound);
    if (sound && f.audio>0) check(std::abs(f.audio-seconds)<=late,QString("the sound is %1 s long").arg(f.audio));
}
// Minutes of generated time as fast as this computer writes them.
void longFile(const QString &folder,Kind kind,int minutes,QSize size) {
    const auto path=QDir(folder).filePath("long."+MovieFile::suffix(kind));
    auto file=MovieFile::make(kind);
    const auto fit=MovieFile::fitting(kind,size);
    check(file && file->start({path,fit,true}),"no file: "+(file?file->problem:QString()));
    QElapsedTimer clock;clock.start();
    const int seconds=minutes*60;
    for (int s=0;s<seconds;++s) {
        // Two new pictures a second, and one that stays.
        for (const int part:{0,200000,600000}) {
            const bool same=part==600000;
            check(file->picture(same?QImage():page(fit,s+part/1e6+0.0001),qint64(s)*1000000+part),"a picture failed: "+file->problem);
        }
        check(file->sound(tone(qint64(s)*48000,9600,true)+QByteArray(38400*4,0)),"sound failed: "+file->problem);
    }
    check(file->finish(qint64(seconds)*1000000),"the end failed: "+file->problem);
    const auto bytes=QFileInfo(path).size();
    const auto f=facts(path);
    look(f,kind,seconds,fit,true);
    qInfo().noquote()<<QString("  %1: %2 minutes as %3 with %4 in %5 s, %6 MB").arg(QFileInfo(path).fileName()).arg(minutes).arg(file->coding,file->maker)
        .arg(clock.elapsed()/1000.,0,'f',1).arg(bytes/1e6,0,'f',1);
    const auto said=decoded(path);
    check(said.isEmpty(),"the file does not decode: "+QString::fromUtf8(said.left(300)));
    synchronous(path,seconds,true);
    QFile::remove(path);
}
// An AVI of several parts, past the two gigabytes where the old format ends.
// Not one of the tests that run by themselves, as it needs the space.
void hugeFile(const QString &folder) {
    const auto path=QDir(folder).filePath("huge.avi");
    auto file=MovieFile::make(Kind::AVI);
    const QSize size(1280,720);
    check(file->start({path,size,true}),"no file");
    std::mt19937 random(5);
    QImage noise(size,QImage::Format_RGB32);
    int seconds=0;
    for (;QFileInfo(path).size()<2500LL*1000*1000;++seconds) for (int part=0;part<10;++part) {
        for (int y=0;y<size.height();++y) {auto *row=reinterpret_cast<quint32 *>(noise.scanLine(y));for (int x=0;x<size.width();++x) row[x]=random();}
        QPainter(&noise).fillRect(320,0,640,360,part<2?Qt::white:Qt::black);
        check(file->picture(noise,seconds*1000000LL+part*100000) && file->sound(tone(seconds*48000LL+part*4800,4800,part<2)),"a picture failed: "+file->problem);
    }
    check(file->finish(seconds*1000000LL),"the end failed: "+file->problem);
    look(facts(path),Kind::AVI,seconds,size,true);
    qInfo().noquote()<<QString("  %1 s in %2 GB").arg(seconds).arg(QFileInfo(path).size()/1e9,0,'f',2);
    const auto said=decoded(path);
    check(said.isEmpty(),"it does not decode: "+QString::fromUtf8(said.left(300)));
    synchronous(path,seconds,true);
}
Picture weave(const std::shared_ptr<Surface> &surface,const QImage &image,QRect area={}) {
    std::lock_guard lock(surface->guard);
    if (surface->image.size()!=image.size()) {surface->image=QImage(image.size(),QImage::Format_RGB32);area=image.rect();}
    if (area.isNull()) area=image.rect();
    for (int y=area.top();y<=area.bottom();++y) memcpy(surface->image.scanLine(y)+area.left()*4,image.constScanLine(y)+area.left()*4,size_t(area.width())*4);
    surface->drew(area);
    Picture p;p.surface=surface;p.sequence=1;p.at=micros();
    return p;
}
// Plays a session of some seconds in real time: light and beep at each full
// second, a pointer, and another size of the display in the middle.
// Returns how long it was from the first picture on.
double feed(Recorder &recorder,int seconds,QSize size,bool resize,bool sound=true) {
    auto surface=std::make_shared<Surface>();
    page(size,0); // Drawing the text takes a moment, once.
    qint64 first=0;
    const auto begun=micros();
    qint64 heard=0,shown=-1;
    for (;;) {
        const auto us=micros()-begun;
        if (us>=qint64(seconds)*1000000) break;
        if (us/16667!=shown) {
            shown=us/16667;
            const auto now=resize && us>qint64(seconds)*500000?QSize(size.width()*3/4,size.height()*3/4):size;
            if (surface->image.size()!=now && !surface->image.isNull()) surface=std::make_shared<Surface>();
            const auto image=page(now,us/1e6);
            if (!first) first=micros();
            recorder.picture(weave(surface,image));
            QImage arrow(8,8,QImage::Format_ARGB32_Premultiplied);arrow.fill(Qt::red);
            if (shown%5==0) recorder.pointer({{int(us/20000)%size.width()/2,size.height()*3/4},arrow,{}});
        }
        while (sound && heard*1000000/48000<us) {recorder.sound(tone(heard,480,heard%48000<9600));heard+=480;}
        QThread::msleep(3);
    }
    return (micros()-first)/1e6;
}
void live(const QString &folder,Kind kind) {
    Recorder::Plan plan;
    plan.path=QDir(folder).filePath("live."+MovieFile::suffix(kind));plan.kind=kind;plan.sound=true;
    Recorder recorder(plan);
    int ready=0;QStringList said;
    QObject::connect(&recorder,&Recorder::done,qApp,[&]{++ready;});
    QObject::connect(&recorder,&Recorder::notice,qApp,[&](const QString &text){said<<text;});
    recorder.start();
    const QSize size(1280,720);
    const auto length=feed(recorder,6,size,true);
    recorder.end();
    check(until([&]{return ready==1;}),"the recording did not end");
    recorder.wait();
    const auto result=recorder.result();
    check(result.saved && result.message.isEmpty() && result.paths==QStringList{result.path},"nothing saved: "+result.message);
    const auto f=facts(result.path,true);
    look(f,result.kind,length,MovieFile::fitting(result.kind,size),true);
    const auto wrong=decoded(result.path);
    check(wrong.isEmpty(),"the recording does not decode: "+QString::fromUtf8(wrong.left(300)));
    qInfo().noquote()<<QString("  live %1: %2 pictures in %3 s").arg(MovieFile::title(result.kind)).arg(f.frames).arg(f.duration);
    if (f.known) check(kind==Kind::AVI || f.frames>=6*5,QString("only %1 pictures in six seconds").arg(f.frames)); // Sixty a second on a free computer.
    synchronous(result.path,6,false);
}
// Whether this computer can write such files itself. A rented Linux computer has neither a graphics card nor
// OpenH264, so nothing makes an MP4 there. The recorder then takes WebM, which live() shows.
bool possible(const QString &folder,Kind kind) {
    const auto path=QDir(folder).filePath("possible."+MovieFile::suffix(kind));
    auto file=MovieFile::make(kind);
    const auto fit=MovieFile::fitting(kind,{640,360});
    const bool yes=file && file->start({path,fit,true}) && file->picture(page(fit,0),0);
    if (!yes) qInfo().noquote()<<QString("  no %1 on this computer: %2").arg(MovieFile::title(kind),file?file->problem:QString("not in this edition"));
    file.reset();QFile::remove(path);
    return yes;
}
// The best that this computer can write.
Kind usual(const QString &folder) {
    static const auto kind=[&]{
        for (const auto k:MovieFile::kinds()) if (possible(folder,k)) return k;
        return Kind::AVI;
    }();
    return kind;
}
// The writer is gone in the middle. What it wrote plays nearly up to there.
void killed(const QString &folder,Kind kind) {
    const auto path=QDir(folder).filePath("killed."+MovieFile::suffix(kind));
    QProcess writer;
    writer.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    writer.start(QCoreApplication::applicationFilePath(),{"-platform","offscreen","--write",path,QString::number(int(kind))});
    check(writer.waitForStarted(5000),"no second process");
    check(writer.waitForReadyRead(20000) && writer.readLine().startsWith("recording"),"the second process does not record");
    const auto begun=micros();
    QThread::msleep(8000);
    writer.kill();writer.waitForFinished(5000);
    const auto wrote=(micros()-begun)/1e6;
    check(QFileInfo(path).size()>20000,"nothing was in the file");
    auto f=facts(path);
    // A WebM only knows its length once it is complete. The last picture tells as well.
    if (f.known && f.duration<=0) f.duration=run(tool("ffprobe"),{"-v","quiet","-select_streams","v","-show_entries","packet=pts_time","-of","csv=p=0",path}).trimmed().split('\n').last().toDouble();
    if (f.known) {
        check(f.duration>=wrote-3.5 && f.duration<wrote+1.5,QString("%1 s are left of %2").arg(f.duration).arg(wrote));
        // The last piece may be cut, but what is before it has to play.
        const auto ffmpeg=tool("ffmpeg");
        if (!ffmpeg.isEmpty()) {
            const auto grey=run(ffmpeg,{"-v","quiet","-i",path,"-map","0:v","-vf","scale=2:2,format=gray","-fps_mode","cfr","-r","10","-f","rawvideo","-"});
            check(grey.size()/40>=wrote-4,QString("only %1 s of pictures play").arg(grey.size()/40));
        }
    }
    qInfo().noquote()<<QString("  killed %1 after %2 s: %3 s play").arg(MovieFile::title(kind)).arg(wrote,0,'f',1).arg(f.duration,0,'f',1);
}
int write(const QString &path,Kind kind) {
    Recorder::Plan plan;plan.path=path;plan.kind=kind;plan.sound=true;
    auto *recorder=new Recorder(plan);
    QObject::connect(recorder,&Recorder::started,recorder,[]{std::puts("recording");std::fflush(stdout);},Qt::DirectConnection);
    recorder->start();
    feed(*recorder,60,{640,480},false);
    return 0;
}
// The whole display changes while it is recorded, faster than it can be. Each
// picture in the file is one that was there, never parts of two.
void whole(const QString &folder) {
    for (const bool smaller:{false,true}) {
        Recorder::Plan plan;
        plan.kind=smaller?Kind::APNG:usual(folder);plan.path=QDir(folder).filePath("whole."+MovieFile::suffix(plan.kind));
        Recorder recorder(plan);
        recorder.start();
        auto surface=std::make_shared<Surface>();
        surface->image=QImage(2560,1440,QImage::Format_RGB32);
        std::atomic_bool over{false};
        qint64 longest=0;
        std::thread decoder([&]{
            for (int n=0;!over;++n) {
                const auto asked=micros();
                {
                    std::lock_guard lock(surface->guard);
                    longest=qMax(longest,micros()-asked);
                    const int shade=20+n*97%200; // Far from the one before.
                    surface->image.fill(qRgb(shade,shade,shade));surface->drew(surface->image.rect());
                }
                Picture p;p.surface=surface;p.sequence=quint32(n+1);p.at=micros();
                recorder.picture(p);
                QThread::usleep(700);
            }
        });
        QThread::msleep(3000);
        over=true;decoder.join();
        recorder.end();recorder.wait();
        const auto result=recorder.result();
        check(result.saved && result.message.isEmpty(),"no recording of a display that changes: "+result.message);
        const auto ffmpeg=tool("ffmpeg");
        int pictures=0,shades=0;
        if (!ffmpeg.isEmpty()) {
            const auto grey=run(ffmpeg,{"-v","error","-i",result.path,"-an","-vf","scale=4:36:flags=area,format=gray","-fps_mode","passthrough","-f","rawvideo","-"});
            for (qsizetype i=0;i+144<=grey.size();i+=144,++pictures) {
                const auto *from=reinterpret_cast<const uchar *>(grey.constData())+i;
                const auto [low,high]=std::minmax_element(from,from+144);
                check(*high-*low<24,QString("picture %1 of %2 has parts of two, from %3 to %4").arg(pictures).arg(MovieFile::title(plan.kind)).arg(int(*low)).arg(int(*high)));
                shades+=!i || std::abs(int(from[0])-int(from[-144]))>24;
            }
            check(shades>=6,QString("only %1 different pictures").arg(shades));
        }
        QFile::remove(result.path);
        qInfo().noquote()<<QString("  %1: %2 whole pictures, and decoding waited %3 ms for the recording at most").arg(MovieFile::title(plan.kind)).arg(pictures).arg(longest/1000.,0,'f',1);
    }
}
// The computer sleeps in the middle. The clock goes on, and the recording goes
// on after it as if there had been no time.
void asleep(const QString &folder) {
    Recorder::Plan plan;
    plan.kind=usual(folder);plan.path=QDir(folder).filePath("asleep."+MovieFile::suffix(plan.kind));
    plan.sound=true;plan.pause=2000000;
    std::atomic_bool tired{false};
    std::atomic<qint64> slept{0};
    plan.room=[&](const QString &){
        if (tired.exchange(false)) {const auto since=micros();QThread::msleep(5000);slept=micros()-since;}
        return 1LL<<40;
    };
    Recorder recorder(plan);
    recorder.start();
    const QSize size(640,480);
    const auto begun=micros();
    feed(recorder,3,size,false);
    tired=true;
    check(until([&]{return slept>0;},12000),"it did not look at the disk");
    feed(recorder,3,size,false);
    const auto awake=(micros()-begun-slept)/1e6,shown=(micros()-recorder.begun())/1e6;
    recorder.end();
    check(until([&]{return recorder.isFinished();}),"it did not end after the sleep");
    const auto result=recorder.result();
    check(result.saved && result.message.isEmpty() && result.paths.size()==1,"the sleep ended the recording: "+result.message);
    check(std::abs(shown-awake)<1,QString("it claims to be %1 s long after %2").arg(shown).arg(awake));
    const auto f=facts(result.path);
    if (f.known) check(std::abs(f.duration-awake)<1,QString("%1 s in the file after %2").arg(f.duration).arg(awake));
    check(decoded(result.path).isEmpty(),"the file is damaged after the sleep");
    synchronous(result.path,5,false);
    // No memory in the middle ends the recording, and nothing else.
    plan.path=QDir(folder).filePath("memory."+MovieFile::suffix(plan.kind));
    plan.room=[&](const QString &)->qint64 {if (tired) throw std::bad_alloc();return 1LL<<40;};
    Recorder poor(plan);
    int ready=0;
    QObject::connect(&poor,&Recorder::done,qApp,[&]{++ready;});
    poor.start();
    feed(poor,2,size,false);
    tired=true;
    check(until([&]{return ready==1 && poor.isFinished();}) && poor.result().saved && !poor.result().message.isEmpty(),"it did not end without memory");
    check(decoded(poor.result().path).isEmpty(),"the file is damaged without memory");
}
#ifndef FLUX_LITE
// Decoded pictures go into the file as they are, with the pointer drawn on them.
// Its place comes from the other computer. And an encoder that failed in one
// recording is there for the next.
void codecs(const QString &folder) {
    const QSize size(320,240);
    QImage arrow(24,24,QImage::Format_ARGB32_Premultiplied);arrow.fill(Qt::red);
    std::shared_ptr<AVFrame> film(av_frame_alloc(),[](AVFrame *f){av_frame_free(&f);});
    film->format=AV_PIX_FMT_YUV420P;film->width=size.width();film->height=size.height();film->colorspace=AVCOL_SPC_BT709;film->color_range=AVCOL_RANGE_MPEG;
    check(av_frame_get_buffer(film.get(),32)>=0,"no memory");
    for (int p=0;p<3;++p) for (int y=0;y<(p?120:240);++y) memset(film->data[p]+y*film->linesize[p],p?128:90,p?160:320);
    for (const auto kind:MovieFile::kinds()) if (possible(folder,kind)) {
        const auto path=QDir(folder).filePath("codecs."+MovieFile::suffix(kind));
        const auto attempt=[&](QHash<QByteArray,int> *failed,const QList<QPoint> &places={{10,10}}){
            auto file=MovieFile::make(kind);
            check(file->start({path,size,false,failed}),"no file: "+file->problem);
            qint64 us=0;
            for (const auto &at:places) if (!file->film(*film,us+=100000,{arrow,at})) return QString("failed: "+file->problem);
            check(file->finish(us+100000),"no end: "+file->problem);
            return file->maker;
        };
        constexpr int far=std::numeric_limits<int>::max(),low=std::numeric_limits<int>::min();
        const auto maker=attempt(nullptr,{{-12,-12},{310,230},{far,5},{far-3,far-3},{5,far-10},{low,low},{low,5},{-24,0},{320,0},{319,239},{65536,65536}});
        check(!maker.startsWith("failed"),"a pointer far outside: "+maker);
        check(decoded(path).isEmpty(),"the pointers damaged the file");
        QHash<QByteArray,int> failed{{maker.toLatin1(),2}};
        const auto other=attempt(&failed);
        check(other!=maker,maker+" was tried again in the same recording");
        failed[maker.toLatin1()]=1;
        check(attempt(&failed)==maker && attempt(nullptr)==maker,maker+" did not get another chance");
        qInfo().noquote()<<QString("  %1: %2, and without it %3").arg(MovieFile::title(kind),maker,other.left(80));
    }
}
#endif
// It ends by itself while there is still room for the end of the file.
void fullDisk(const QString &folder) {
    for (const bool start:{true,false}) {
        std::atomic<qint64> room{start?3LL<<30:1LL<<30};
        Recorder::Plan plan;
        plan.kind=usual(folder);plan.path=QDir(folder).filePath("full."+MovieFile::suffix(plan.kind));
        plan.room=[&](const QString &where){check(QFileInfo(where).isDir(),"another folder");return room.load();};
        Recorder recorder(plan);
        QStringList said;
        QObject::connect(&recorder,&Recorder::notice,qApp,[&](const QString &text){said<<text;});
        recorder.start();
        auto surface=std::make_shared<Surface>();
        double second=0;
        const auto step=[&]{recorder.picture(weave(surface,page({640,480},second+=0.02)));return false;};
        if (!start) check(until([&]{step();return said.size()==1;}),"nobody was warned");
        until(step,2500);
        check(!recorder.isFinished() && said.size()==(start?0:1),"it ended or warned too early");
        room=100LL<<20;
        check(until([&]{step();return recorder.isFinished();}),"it filled the disk");
        const auto result=recorder.result();
        check(result.saved && !result.message.isEmpty(),"it ended without a word");
        check(decoded(result.path).isEmpty(),"the file is damaged");
        QFile::remove(result.path);
    }
    // A folder that cannot be is no reason to hang.
    Recorder::Plan plan;plan.kind=usual(folder);plan.path=folder+"/file.txt/x."+MovieFile::suffix(plan.kind);
    QFile file(folder+"/file.txt");check(file.open(QIODevice::WriteOnly),"no file");file.close();
    Recorder recorder(plan);recorder.start();
    recorder.picture(weave(std::make_shared<Surface>(),page({640,480},0)));
    check(until([&]{return recorder.isFinished();}) && !recorder.result().saved && !recorder.result().message.isEmpty(),"a folder that is a file");
    // Ended before there was a picture.
    plan.path=folder+"/none."+MovieFile::suffix(plan.kind);
    Recorder none(plan);none.start();none.end();
    check(until([&]{return none.isFinished();}) && !none.result().saved && !QFileInfo::exists(plan.path),"an empty recording was kept");
}
void names(const QString &folder) {
    QSettings().setValue("recordingFolder",folder);
    const QDateTime when({2026,12,27},{14,5});
    const auto ending="."+MovieFile::suffix(Recordings::kind());
    const auto name=[&](const QString &computer,int display=0){return QFileInfo(Recordings::place(computer,when,display,Recordings::kind())).fileName();};
    check(name("Office")=="Office 2026-12-27 14.05"+ending,"the name: "+name("Office"));
    check(name("Office",1)=="Office 2026-12-27 14.05 Display 2"+ending,"the name of a second display");
    for (const auto &hostile:{QString("../../etc/passwd"),QString("a\\b:c*d?\"<>|"),QString("\u202Egpj.exe"),QString("x\ny")+QChar(0)+"z",QString(5000,'z'),QString("..."),QString(" "),QString()}) {
        const auto path=Recordings::place(hostile,when,0,Recordings::kind());
        const auto only=QFileInfo(path).fileName();
        check(QFileInfo(path).absolutePath()==QDir(folder).absolutePath() && only.size()<100 && only.endsWith(" 2026-12-27 14.05"+ending),"a name left the folder: "+path);
        for (const auto c:only) check(c.isLetterOrNumber() || QString(" -_().").contains(c),"a strange letter in "+only);
    }
    check(name("Büro 東京")=="Büro 東京 2026-12-27 14.05"+ending,"other scripts");
    QFile taken(QDir(folder).filePath("Office 2026-12-27 14.05"+ending));check(taken.open(QIODevice::WriteOnly),"no file");taken.close();
    check(name("Office")=="Office 2026-12-27 14.05 (2)"+ending,"a file was to be replaced");
    taken.remove();
    check(!Recordings::setFolder("relative") && !Recordings::setFolder(folder+"/missing") && Recordings::folder()==QDir(folder).absolutePath(),"a folder that is none");
}
// What a session does around them, without a connection.
void session(const QString &folder) {
    QSettings().setValue("indexRecordings",true);
    Recordings::setAutomatic(true);
    Link link;
    QByteArrayList told;QStringList said;QList<int> wanted;
    auto recorder=std::make_unique<SessionRecorder>(&link,nullptr);
    QObject::connect(recorder.get(),&SessionRecorder::announce,qApp,[&](const QByteArray &code){told<<code;});
    QObject::connect(recorder.get(),&SessionRecorder::notice,qApp,[&](const QString &text){said<<text;});
    QObject::connect(recorder.get(),&SessionRecorder::attend,qApp,[&](int display){if (!wanted.contains(display)) wanted<<display;});
    recorder->setComputer("Office");recorder->setSound(true);
    std::array<std::shared_ptr<Surface>,2> surfaces{std::make_shared<Surface>(),std::make_shared<Surface>()};
    double second=0;
    const auto step=[&]{second+=0.02;for (int i=0;i<2;++i) recorder->frame(i,weave(surfaces[size_t(i)],page({640,480},second)));return false;};
    until(step,200);
    check(!recorder->any() && told.isEmpty(),"it recorded what the host does not allow");
    recorder->allow(true);
    until(step,1500);
    check(recorder->active(0) && recorder->active(1) && recorder->automatic() && told==QByteArrayList{"R"} && wanted.size()==2,"not every display is recorded");
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    check(Awake::active(),"the computer may sleep during a recording");
#endif
    // Sound of the connection reaches them from its own thread.
    for (int i=0;i<100;++i) emit link.systemSound(1,tone(i*480,480,true));
    // Beside them a clip and sound alone.
    check(recorder->start(SessionRecorder::Clip,1) && recorder->start(SessionRecorder::Sound) && !recorder->start(SessionRecorder::Sound),"no clip or sound beside them");
    for (int i=0;i<50;++i) emit link.systemSound(1,tone(i*480,480,true));
    until(step,1200);
    recorder->stop(SessionRecorder::Clip);recorder->stop(SessionRecorder::Sound);
    check(until([&]{step();return said.size()==2;}),"clip and sound did not end");
    check(told==QByteArrayList({"R","A","Z"}),"the host heard "+told.join(' '));
    // The host takes it back. What was recorded stays.
    recorder->allow(false);
    check(until([&]{return !recorder->any();}) && told.last()=="E","it went on without permission");
    check(!Awake::active(),"the computer stays awake after the recording");
    until(step,200);
    check(!recorder->any() && !recorder->start(0),"it began again without permission");
    const auto files=QDir(folder).entryInfoList({"Office*"},QDir::Files);
    check(files.size()==4 && RecordingIndex::entries().size()==4,QString("%1 files and %2 in the index").arg(files.size()).arg(RecordingIndex::entries().size()));
    for (const auto &file:files) check(decoded(file.absoluteFilePath()).isEmpty(),"damaged: "+file.fileName());
    // Someone who ends one that began by itself wants none in this session.
    recorder->allow(true);until(step,600);
    check(recorder->active(0),"it did not begin again");
    recorder->stop(0);until(step,600);
    check(!recorder->active(0) && !recorder->active(1),"it came back by itself");
    check(until([&]{step();return !recorder->busy(1);}) && recorder->start(1),"nobody can start one by hand then");
    // The session goes away in the middle. The file is completed and listed.
    until(step,800);
    const auto path=recorder->path(1);
    const auto before=RecordingIndex::entries().size();
    recorder.reset();
    check(until([&]{return RecordingIndex::entries().size()==before+1;}),"the last recording was lost");
    check(decoded(path).isEmpty(),"the last recording is damaged");
    Recordings::setAutomatic(false);
}
// The connection is lost and comes back. What someone recorded by hand goes on
// in other files, if the host still allows it.
void returns() {
    Link link;
    std::array<std::shared_ptr<Surface>,2> surfaces{std::make_shared<Surface>(),std::make_shared<Surface>()};
    double second=0;
    QStringList said;
    const auto make=[&]{
        auto one=std::make_unique<SessionRecorder>(&link,nullptr);
        one->setComputer("Back");one->setSound(true);said.clear();
        QObject::connect(one.get(),&SessionRecorder::notice,qApp,[&](const QString &text){said<<text;});
        return one;
    };
    const auto play=[&](SessionRecorder &one,int ms){until([&]{
        second+=0.02;
        for (int i=0;i<2;++i) one.frame(i,weave(surfaces[size_t(i)],page({640,480},second)));
        emit link.systemSound(1,tone(qint64(second*48000),960,true));
        return false;
    },ms);};
    const auto listed=[]{return RecordingIndex::entries().size();};
    const auto before=listed();
    auto one=make();
    one->allow(true);play(*one,300);
    check(one->start(1) && one->start(SessionRecorder::Sound) && one->start(SessionRecorder::Clip,0),"nothing starts by hand");
    play(*one,700);
    one->stop(SessionRecorder::Clip); // Ended by someone, so it stays so.
    const auto kept=one->byHand();
    check(kept==QMap<int,int>{{1,1},{SessionRecorder::Sound,-1}},"it does not know what runs");
    one.reset();
    check(until([&]{return listed()==before+3;}),"what was recorded before the loss is not in the list");
    one=make();
    one->goOn(kept);play(*one,300);
    check(!one->any(),"it went on before the host allowed it");
    check(one->byHand()==kept,"lost once more before it could go on, it is forgotten");
    one->allow(true);play(*one,700);
    check(one->active(1) && one->active(SessionRecorder::Sound) && !one->busy(0) && !one->busy(SessionRecorder::Clip) && said.filter("in another file").size()==2,"it did not go on after the return");
    one->stopAll();
    check(until([&]{return !one->any();}) && listed()==before+5,"the other files are not in the list");
    play(*one,300);
    check(!one->any(),"it went on again after someone ended it");
    // The host changed its mind meanwhile, and says so before or after the windows are back.
    for (const bool early:{false,true}) {
        one=make();
        if (early) one->refuse();
        one->goOn(kept);
        if (!early) one->refuse();
        play(*one,200);
        check(!one->any() && said.filter("ended with the connection").size()==1,"nobody hears that a recording ended with the connection");
        one->allow(true);play(*one,300);
        check(!one->any(),"it went on after all");
    }
    one.reset();
    // By itself is another matter. All of them begin again without this.
    Recordings::setAutomatic(true);
    one=make();
    one->allow(true);play(*one,300);
    check(one->active(0) && one->byHand().isEmpty(),"those that begin by themselves would begin twice");
    // Someone ends those, and then records one display by hand. After the return it is this one alone.
    one->stop(0);
    check(until([&]{return !one->any();}) && one->start(1),"nothing starts by hand after that");
    play(*one,300);
    const auto chosen=one->byHand();
    check(chosen==QMap<int,int>{{1,1},{SessionRecorder::None,SessionRecorder::None}},"it does not know what was ended");
    one=make();
    one->allow(true);one->goOn(chosen);play(*one,400);
    check(one->active(1) && !one->busy(0),"one that was ended began again after the return");
    one->stop(1);
    check(until([&]{return !one->any();}),"it does not end");
    one->allow(false);one->allow(true);play(*one,300);
    check(!one->any() && one->byHand().size()==1,"it began again after the host allowed it anew");
    one.reset();
    Recordings::setAutomatic(false);
    check(until([&]{return listed()==before+9;}),"the last ones are not in the list");
}
#ifndef FLUX_LITE
// An encoder works, and fails once the display stands still. It gets one more
// chance and then another one takes over, maybe in another format.
// Whether another encoder can go on where one fails. The FFmpeg for Intel Macs has a single one.
bool spare(const QString &folder) {
    const QSize size(640,480);
    QHash<QByteArray,int> failed;
    for (const auto kind:MovieFile::kinds()) for (;;) {
        const auto path=QDir(folder).filePath("spare."+MovieFile::suffix(kind));
        auto file=MovieFile::make(kind);
        const bool made=file && file->start({path,size,false,&failed}) && file->picture(page(size,0),0) && file->finish(100000);
        const auto maker=file?file->maker.toLatin1():QByteArray();
        file.reset();QFile::remove(path);
        if (!made) break;
        if (!failed.isEmpty()) return true;
        failed.insert(maker,2);
    }
    return false;
}
void weakEncoder(const QString &folder) {
    const bool more=spare(folder);
    QSettings().setValue("indexRecordings",true);
    const auto before=RecordingIndex::entries().size();
    auto surface=std::make_shared<Surface>();
    QStringList said;
    MovieFile::testWeakEncoder(true);
    {
        SessionRecorder one(nullptr,nullptr);
        QObject::connect(&one,&SessionRecorder::notice,qApp,[&](const QString &text){said<<text;});
        one.setComputer("Weak");one.allow(true);
        one.frame(0,weave(surface,page({640,480},1)));
        check(one.start(0),"nothing starts");
        until([]{return false;},3000);
        if (!more) { // Then it ends, and someone hears about it.
            check(!one.active(0) && said.filter("could not be written any further").size()==1,"it does not end without an encoder: "+said.join(' '));
            MovieFile::testWeakEncoder(false);
            return;
        }
        check(one.active(0),"the recording ended with its encoder: "+said.join(' '));
        one.stop(0);
        check(until([&]{return !one.any();}),"it does not end");
    }
    const auto all=RecordingIndex::entries();
    const auto files=all.size()-before;
#ifdef Q_OS_WIN
    // The encoder of Windows still holds its first picture when it fails, and a file without one is not kept.
    check(files>=1 && files<=3,QString("%1 files instead of up to 3").arg(files));
#else
    check(files==3,QString("%1 files instead of 3").arg(files));
#endif
    for (int i=0;i<files;++i) {
        const auto path=all[i].toObject()["path"].toString(),format=all[i].toObject()["format"].toString();
        check(format.toLower()==QFileInfo(path).suffix(),QFileInfo(path).fileName()+" is listed as "+format);
    }
#ifndef Q_OS_WIN // A folder in use stays there.
    // The drive is gone when the next file is due. Something was saved, so it did start.
    MovieFile::testWeakEncoder(true);
    const auto drive=QDir(folder).filePath("drive");
    check(QDir().mkpath(drive),"no folder");
    Recorder::Plan plan;
    plan.kind=usual(folder);plan.path=drive+"/gone."+MovieFile::suffix(plan.kind);
    plan.room=[drive,path=plan.path](const QString &){
        if (QFile::exists(path)) {QDir().rename(drive,drive+" away");QFile block(drive);check(block.open(QIODevice::WriteOnly),"no file");}
        return qint64(1)<<40;
    };
    Recorder recorder(plan);
    recorder.start();recorder.picture(weave(surface,page({640,480},1)));
    check(until([&]{return recorder.isFinished();}),"it goes on without its drive");
    check(recorder.result().saved && recorder.result().message.contains("written any further"),"it says: "+recorder.result().message);
    QFile::remove(drive);QDir(drive+" away").removeRecursively();
#endif
    MovieFile::testWeakEncoder(false);
}
#endif
// The app quits in the middle of a session. No event comes after that.
void quits() {
    const auto before=RecordingIndex::entries().size();
    auto recorder=std::make_unique<SessionRecorder>(nullptr,nullptr);
    recorder->setComputer("Quit");recorder->allow(true);
    auto surface=std::make_shared<Surface>();
    double second=0;
    const auto play=[&](int ms){until([&]{second+=0.02;recorder->frame(0,weave(surface,page({640,480},second)));return false;},ms);};
    play(200);
    check(recorder->start(0),"nothing starts before the end");
    play(700);
    const auto path=recorder->path(0);
    QTimer::singleShot(0,qApp,[]{QCoreApplication::exit(0);});
    QCoreApplication::exec();
    check(!recorder->any() && RecordingIndex::entries().size()==before+1,"the recording of the last session is not in the list");
    recorder.reset();
    check(RecordingIndex::entries().size()==before+1 && decoded(path).isEmpty(),"the recording of the last session is damaged");
}
// An encoder that opened and failed gets one more chance, and one that never worked none.
void encoders() {
    QHash<QByteArray,int> failed;
    MovieFile::Plan plan,other;
    plan.failed=&failed;
    plan.blame("card",1);
    check(!plan.given("card"),"one failure is too many");
    plan.blame("card",1);plan.blame("other",2);
    check(plan.given("card") && plan.given("other") && !plan.given("third"),"it would fail in every file");
    other.blame("card",2);
    check(!other.given("card"),"another recording has nothing to do with it");
}
// Two sides on this computer: who may record, what the host hears, and what
// happens once it changes its mind.
struct Scene final : Capture {
    QImage image;int n=0;
    explicit Scene(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(0x336699);}
    bool acquire(int) override {++n;for (int y=0;y<40;++y) for (int x=0;x<40;++x) image.setPixel(x,y,qRgb(n*7%256,x*6,y*6));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
void permission(bool held,bool earlier,bool byHand=false) {
    Recordings::setAutomatic(!byHand);
    Link host([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Scene>(d);},{},[](const flux::Display &,Input){}),viewer;
    Collaboration there(&host,true);
    auto here=earlier?nullptr:std::make_unique<Collaboration>(&viewer,false);
    QStringList heard,said;QList<int> masks;
    bool live=false;
    QObject::connect(&there,&Collaboration::notice,qApp,[&](const QString &text){heard<<text;});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,[&](const QString &text){viewer.join(text);});
    QObject::connect(&viewer,&Link::toolsChanged,qApp,[&](int mask){masks<<mask;});
    QObject::connect(&viewer,&Link::started,qApp,[&]{live=true;});
    QObject::connect(&viewer,&Link::frame,qApp,[&](int id,Picture p){if (here) here->frame(id,p);viewer.presented(id,p.sequence);});
    if (here) {
        here->setComputer("Pair");
        QObject::connect(here.get(),&Collaboration::notice,qApp,[&](const QString &text){said<<text;});
    }
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;cfg.options.tools=Chat|Recording;
    cfg.screens.append({"one","One",{0,0,320,240},{320,240}});
    host.holdTools(held);
    host.host(cfg,QHostAddress::LocalHost,0);
    check(until([&]{return live;}),"no session");
    const auto begun=tr("Viewer started recording.");
    if (earlier) {
        // A viewer from before knows only the end of all tools.
        check(until([&]{return masks==QList<int>{Chat|Recording};}),"no tools");
        there.withdrawRecording();
        check(until([&]{return masks.last()==0;}) && there.endedRecordingOnly(),"an earlier viewer may still record, or loses more than that for good");
        return;
    }
    auto *recorder=here->recordings();
    if (byHand) {
        QPushButton *film=nullptr;
        check(until([&]{
            for (auto *b:here->findChildren<QPushButton *>()) if (b->property("part")=="recordVideo") film=b;
            return film && film->isEnabled();
        }) && !recorder->any(),"the host allows it, but nobody can start a recording");
        check(until([&]{if (!recorder->busy(0)) film->click();return recorder->active(0) && heard.contains(begun);}),"the button starts nothing");
        check(film->isEnabled() && film->text()==tr("Stop and save video"),"nobody can end the recording");
        film->click();
        check(until([&]{return !recorder->any();}) && film->isEnabled() && film->text()==tr("Record video"),"no second one can start");
        there.withdrawRecording();
        check(until([&]{return !recorder->allowed();}) && !film->isEnabled(),"the button stays without permission");
        return;
    }
    check(until([&]{return recorder->active(0);}),"the session is not recorded by itself");
    if (held) {
        // Nobody is signed in there yet. It hears of the recording once someone is.
        check(masks==QList<int>{Recording} && !heard.contains(begun),"the tools are open before someone is there");
        until([]{return false;},700);
        host.holdTools(false);
        check(until([&]{return masks.last()==(Chat|Recording) && recorder->active(0);}),"the recording ended when someone signed in");
    }
    check(until([&]{return heard.contains(begun);}),"the host heard nothing");
    until([]{return false;},1200);
    there.withdrawRecording();
    check(until([&]{return !recorder->any();}) && !recorder->allowed() && here->enabled() && masks.last()==(Chat|Recording),"it went on without permission");
    check(said.contains(tr("The other computer no longer allows recording. What was recorded is saved.")),"nobody said why it ended");
    const auto path=recorder->lastFile();
    check(QFileInfo(path).fileName().startsWith("Pair ") && decoded(path).isEmpty(),"what was recorded is lost");
    const auto f=facts(path);
    if (f.known) check(f.duration>1 && f.size==QSize(320,240),"the recording of the session");
}
}
int main(int argc,char **argv) {
    if (argc>1 && !qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
#ifndef FLUX_LITE
    av_log_set_level(AV_LOG_ERROR);
#endif
    QSslSocket::setActiveBackend("openssl");
    QCoreApplication::setOrganizationName("FluxDesk-test");
    QCoreApplication::setApplicationName(QString("record-%1").arg(QCoreApplication::applicationPid()));
    const auto args=app.arguments();
    if (const auto at=args.indexOf("--write");at>0) return write(args.value(at+1),Kind(args.value(at+2).toInt()));
    QTemporaryDir folder;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,folder.path()+"/settings");
    const auto videos=folder.path()+"/videos";
    QDir().mkpath(videos);
    try {
        if (tool("ffprobe").isEmpty()) qInfo()<<"ffprobe is not installed, so the files are only written";
        auto kinds=MovieFile::kinds();
        if (!kinds.contains(Kind::AVI)) kinds<<Kind::AVI; // For the Linux edition, on every system.
        const auto working=[&]{
            QList<Kind> list;
            for (const auto kind:kinds) if (possible(videos,kind)) list<<kind;
            check(list.size()>1 || kinds.size()==1,"only AVI works here"); // The recorder needs one of the others.
            return list;
        };
        if (args.contains("--huge")) hugeFile(videos);
        else if (args.contains("--long")) {
            for (const auto kind:working()) longFile(videos,kind,12,{640,360});
        } else {
            soundLine();names(videos);
            for (const auto kind:kinds) live(videos,kind);
            for (const auto kind:working()) killed(videos,kind);
            Recordings::setKind(usual(videos)); // What follows is not about the way from one format to another.
            whole(videos);asleep(videos);
#ifndef FLUX_LITE
            codecs(videos);
#endif
            encoders();fullDisk(videos);session(videos);returns();quits();
#ifndef FLUX_LITE
            weakEncoder(videos);
#endif
            permission(false,false);permission(true,false);permission(false,true);permission(false,false,true);
            Recordings::setAutomatic(false);
        }
    } catch (const std::exception &e) {qCritical().noquote()<<e.what();return 1;}
    qInfo()<<"Recordings passed";
    return 0;
}
