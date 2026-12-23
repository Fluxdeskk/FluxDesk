// Display profiles: checking what a peer sends, the pieces they travel in,
// conversion of known colors, and real sessions where the viewer matches the
// host's colors. Displays and pixels are made up, so this never changes the
// desktop or the profiles of this computer.
#include "viewingsession.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMenu>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#ifdef Q_OS_UNIX
#include <sys/resource.h>
#endif

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
// A calibrated display as a profiling tool describes it: wide primaries and
// a measured curve for each channel. About as large as real ones.
QByteArray calibrated(int entries=512) {
    QList<uint16_t> curves[3];
    for (int c=0;c<3;++c) for (int i=0;i<entries;++i)
        curves[c].append(uint16_t(qRound(65535*std::pow(i/double(entries-1),2.2+0.05*c))));
    return QColorSpace(QPointF(0.3127,0.3290),QPointF(0.680,0.320),QPointF(0.265,0.690),QPointF(0.150,0.060),
                       curves[0],curves[1],curves[2]).iccProfile();
}
QByteArray withField(QByteArray icc,int at,QByteArrayView value) {icc.replace(at,value.size(),value.toByteArray());return icc;}
QByteArray withNumber(QByteArray icc,int at,quint32 value) {qToBigEndian(value,icc.data()+at);return icc;}
void profiles() {
    const QByteArray srgb=QColorSpace(QColorSpace::SRgb).iccProfile(),p3=QColorSpace(QColorSpace::DisplayP3).iccProfile();
    const auto real=calibrated();
    check(real.size()>3000 && real.size()<4500,"the calibrated profile is not of a realistic size");
    for (const auto &good:{srgb,p3,real}) check(profileColors(good).isValid(),"a good profile was refused");
    // What the system here has, where it has it.
    int system=0;
    for (const QString dir:{"/System/Library/ColorSync/Profiles","/Library/ColorSync/Profiles/Displays"})
        for (const auto &info:QDir(dir).entryInfoList({"*.icc"},QDir::Files)) {
            QFile file(info.filePath());
            if (!file.open(QIODevice::ReadOnly)) continue;
            const auto icc=file.readAll();
            const auto colors=QColorSpace::fromIccProfile(icc);
            const bool usable=colors.isValid() && colors.colorModel()==QColorSpace::ColorModel::Rgb && icc.mid(12,4)=="mntr";
            check(profileColors(icc).isValid()==usable,"a profile of this system was judged wrongly");
            ++system;
        }
    const auto gray=QColorSpace(QPointF(0.3127,0.3290),QColorSpace::TransferFunction::SRgb).iccProfile();
    QByteArray padded=srgb;padded.append(QByteArray(64,0));
    QByteArray huge=srgb;huge.append(QByteArray(maxProfileBytes,0));
    const QList<std::pair<QByteArray,const char *>> bad{
        {{},"nothing"},{QByteArray(131,0),"a short header"},{QByteArray(4096,0),"zeros"},{QByteArray(4096,'\xff'),"ones"},
        {srgb.left(srgb.size()-12),"a cut profile"},{padded,"a profile with more data than it says"},
        {withNumber(huge,0,quint32(huge.size())),"a profile over the limit"},
        {withField(srgb,36,"xxxx"),"a wrong signature"},{withField(srgb,16,"CMYK"),"printer colors"},
        {gray,"gray"},{withField(srgb,12,"abst"),"an effect, not a display"},{withField(srgb,12,"nmcl"),"named colors"},
        {withField(srgb,20,"Luv "),"another connection space"},{withField(srgb,8,"\x05"),"a later version"},
        {withNumber(srgb,128,0),"no tags"},{withNumber(srgb,128,0xffffffff),"endless tags"},{withNumber(srgb,128,101),"too many tags"},
        {withNumber(srgb,132+4,0xfffffff0),"a tag far outside"},{withNumber(srgb,132+4,16),"a tag inside the header"},
        {withNumber(srgb,132+8,4),"a tag too short for its type"},{withNumber(srgb,132+8,0x7fffffff),"a tag longer than the profile"}};
    for (const auto &[icc,what]:bad) if (profileColors(icc).isValid()) throw std::runtime_error(std::string("accepted ")+what);
    // Damage anywhere must never crash, and whatever passes can convert.
    auto *random=QRandomGenerator::global();
    int passed=0;
    for (int n=0;n<3000;++n) {
        auto icc=n%2?real:srgb;
        for (int k=1+random->bounded(6);k>0;--k) icc[random->bounded(int(icc.size()))]=char(random->bounded(256));
        if (const auto colors=profileColors(icc);colors.isValid()) {
            ++passed;
            colors.transformationToColorSpace(QColorSpace::SRgb).map(qRgb(10,200,30));
        }
    }
    qInfo()<<"Checked profiles, system ones"<<system<<", damaged ones that still describe a display"<<passed<<"of 3000";
}
void pieces() {
    const auto real=calibrated(),large=calibrated(20000);
    ProfileSender out;
    ProfileReceiver in;
    auto all=[](quint64){return true;};
    auto deliver=[&](int expected,const QByteArray &icc){
        int display=-1,messages=0;
        for (;;) {
            const auto m=out.next([&](int,quint64 s){return all(s);});
            check(!m.isEmpty(),"a profile stopped half way");
            // QUIC carries session messages of up to 32 KiB on the control lane.
            check(m.size()<=32768+16 && m.startsWith(profileMark),"a piece does not fit the transport");
            out.sent();++messages;
            const auto r=in.add(m,display);
            check(r!=ProfileReceiver::Damaged && display==expected,"a good piece was refused");
            if (r==ProfileReceiver::Complete) break;
        }
        check(in.take(display)==icc && out.empty(),"the profile changed on the way");
        return messages;
    };
    out.add(3,1,real);
    check(deliver(3,real)==1,"a small profile took several messages");
    out.add(30,1,large);
    check(deliver(30,large)==(large.size()+ProfileSender::piece-1)/ProfileSender::piece,"a large profile came in other pieces");
    out.add(0,1,{});
    check(deliver(0,{})==1,"no profile was not said");
    // A newer one replaces what is still on its way, and a display that went
    // away gets nothing more.
    out.add(1,1,large);
    int display=-1;
    check(in.add(out.next([](int,quint64){return true;}),display)==ProfileReceiver::Partial,"no first piece");
    out.sent();
    out.add(1,2,real);
    check(deliver(1,real)==1,"an old profile was finished");
    out.add(2,7,real);
    check(out.next([](int i,quint64){return i!=2;}).isEmpty() && out.empty(),"a profile went to a display that is gone");
    // Damaged and hostile pieces.
    auto piece=[](int d,quint32 size,quint32 at,QByteArray data){
        QByteArray m=profileMark.toByteArray();
        m.append(char(d));
        char n[8];qToBigEndian(size,n);qToBigEndian(at,n+4);m.append(n,8);
        return m+data;
    };
    const QByteArray some(100,'x');
    const QList<std::pair<QByteArray,const char *>> bad{
        {{},"nothing"},{profileMark.toByteArray(),"only the mark"},{piece(0,100,0,some).left(12),"a cut header"},
        {"FXCQ"+piece(0,100,0,some).mid(4),"another mark"},{piece(31,100,0,some),"a display beyond the last"},
        {piece(255,100,0,some),"display 255"},{piece(0,maxProfileBytes+1,0,some),"a profile over the limit"},
        {piece(0,50,0,some),"more than the whole"},{piece(0,100,1,some),"a piece past the end"},
        {piece(0,0,0,some),"data for no profile"},{piece(0,0,5,{}),"a place in no profile"},{piece(0,100,0,{}),"an empty piece"},
        {piece(0,200,100,some),"a piece without its start"},{piece(0,0xffffffff,0xfffffff0,some),"sizes that wrap around"},
        {piece(0,100,0,QByteArray(32769,'x')),"a piece larger than any transport carries"}};
    for (const auto &[m,what]:bad) {
        ProfileReceiver fresh;
        if (fresh.add(m,display)!=ProfileReceiver::Damaged) throw std::runtime_error(std::string("accepted ")+what);
    }
    ProfileReceiver gaps;
    check(gaps.add(piece(4,300,0,some),display)==ProfileReceiver::Partial,"a first piece was refused");
    check(gaps.add(piece(4,300,150,some),display)==ProfileReceiver::Damaged,"a gap was accepted");
    check(gaps.add(piece(4,300,0,some),display)==ProfileReceiver::Partial &&
          gaps.add(piece(4,400,100,some),display)==ProfileReceiver::Damaged,"a profile changed its size");
    qInfo()<<"Pieces of"<<real.size()<<"and"<<large.size()<<"bytes, replacement, removal and"<<bad.size()+2<<"damaged pieces passed";
}
// sRGB to Display P3 by the book: both use the sRGB curve and D65 white.
QRgb byTheBook(QRgb c) {
    const auto linear=[](int v){const double x=v/255.;return x<=0.04045?x/12.92:std::pow((x+0.055)/1.055,2.4);};
    const auto encoded=[](double x){
        x=std::clamp(x,0.,1.);
        return int(std::lround(255*(x<=0.0031308?12.92*x:1.055*std::pow(x,1/2.4)-0.055)));
    };
    const double r=linear(qRed(c)),g=linear(qGreen(c)),b=linear(qBlue(c));
    return qRgb(encoded(0.8224621*r+0.1775380*g),encoded(0.0331941*r+0.9668058*g),encoded(0.0170827*r+0.0723974*g+0.9105199*b));
}
bool alike(QRgb a,QRgb b) {return qAbs(qRed(a)-qRed(b))<=1 && qAbs(qGreen(a)-qGreen(b))<=1 && qAbs(qBlue(a)-qBlue(b))<=1;}
void transforms() {
    ColorMatch match;
    check(!match.set(QColorSpace::SRgb,QColorSpace::SRgb) && !match.active(),"the same colors were converted");
    check(!match.set({},QColorSpace::SRgb) && !match.active(),"unknown colors were converted");
    check(match.set(QColorSpace::SRgb,QColorSpace::DisplayP3) && match.active(),"no conversion to Display P3");
    QImage image(16,16,QImage::Format_RGB32);
    const QList<QRgb> colors{qRgb(255,0,0),qRgb(0,255,0),qRgb(0,0,255),qRgb(255,255,255),qRgb(0,0,0),qRgb(128,128,128),
                             qRgb(200,100,50),qRgb(12,34,56),qRgb(250,240,10)};
    for (int i=0;i<colors.size();++i) image.setPixel(i,0,colors[i]);
    match.apply(image);
    for (int i=0;i<colors.size();++i) check(alike(image.pixel(i,0),byTheBook(colors[i])),"a known color came out wrong");
    check(alike(image.pixel(0,0),qRgb(234,51,35)) && image.pixel(3,0)==qRgb(255,255,255) && image.pixel(4,0)==qRgb(0,0,0),
          "red, white or black came out wrong");
    // Only the area that changed.
    QImage part(64,48,QImage::Format_RGB32);
    part.fill(qRgb(200,100,50));
    match.apply(part,QRect(10,20,30,5));
    match.apply(part,QRect());
    match.apply(part,QRect(500,500,10,10));
    check(part.pixel(10,20)==byTheBook(qRgb(200,100,50)) && part.pixel(39,24)==part.pixel(10,20) &&
          part.pixel(9,20)==qRgb(200,100,50) && part.pixel(40,24)==qRgb(200,100,50) && part.pixel(10,25)==qRgb(200,100,50),
          "conversion went outside the area");
    // Back from Display P3. Colors sRGB cannot show end at its edge.
    check(match.set(QColorSpace::DisplayP3,QColorSpace::SRgb),"no conversion from Display P3");
    QImage back(2,1,QImage::Format_RGB32);
    back.setPixel(0,0,byTheBook(qRgb(200,100,50)));back.setPixel(1,0,qRgb(255,0,0));
    match.apply(back);
    check(alike(back.pixel(0,0),qRgb(200,100,50)) && back.pixel(1,0)==qRgb(255,0,0),"Display P3 came back wrong");
    check(match.set(QColorSpace::DisplayP3,QColorSpace()) && !match.active(),"converted to unknown colors");
    qInfo()<<"sRGB and Display P3 conversions of known colors, areas and unknown colors passed";
}
struct Solid final : Capture {
    QImage image;
    int n=0;
    explicit Solid(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(200,100,50));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> solid(const flux::Display &d,int,Sound) {return std::make_unique<Solid>(d);}
struct Pair {
    Link host{&solid};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QMap<int,QByteArray> received;
    int profiles=0,frames=0;
    quint32 abilities=0;
    bool ended=false,abled=false;
    void connectAll(bool quic) {
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this]{ended=true;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&session,[this](quint32 a){abilities=a;abled=true;});
        QObject::connect(&viewer,&Link::colorProfile,&session,[this](int id,QByteArray icc){received[id]=icc;++profiles;});
        QObject::connect(&viewer,&Link::frame,&session,[this]{++frames;});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;
        cfg.screens.append({"one","One",{0,0,320,180},{320,180}});
        cfg.screens.append({"two","Two",{320,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:6000,[&]{return frames>2 && abled;}),"no picture or abilities");
    }
    QAction *menuItem(std::unique_ptr<QMenu> &menu) {
        menu=std::make_unique<QMenu>();
        emit session.windows().first()->sessionsRequested(menu.get());
        return menu->findChild<QAction *>("matchColors");
    }
    // The middle of what the window shows for a display.
    QRgb shown(int id) {
        for (auto *w:session.windows()) if (w->displayIndex()==id) {
            const auto image=w->findChild<QWidget *>("desktop")->grab().toImage();
            return image.pixel(image.width()/2,image.height()/2)&0xffffff;
        }
        return 0;
    }
    ~Pair() {viewer.stop();host.stop();}
};
void session(bool quic) {
    const auto real=calibrated(),large=calibrated(20000);
    const auto expected=profileColors(real).transformationToColorSpace(QColorSpace::SRgb).map(qRgb(200,100,50))&0xffffff;
    check(expected!=(qRgb(200,100,50)&0xffffff),"the test profile changes nothing");
    QSettings().setValue("matchColors",false);
    {
        Pair pair;
        int asked=0;
        pair.host.setProfileSource([&](const flux::Display &d){++asked;return d.id=="one"?real:large;});
        pair.connectAll(quic);
        check(pair.abilities&ColorProfiles,"profiles were not agreed");
        until(300,[]{return false;});
        check(!asked && !pair.profiles,"profiles travelled before anyone asked");
        std::unique_ptr<QMenu> menu;
        auto *item=pair.menuItem(menu);
        check(item && item->isCheckable() && !item->isChecked(),"no menu item, or on by itself");
        check(pair.shown(0)==0xc86432,"the picture is not as sent");
        item->trigger();
        check(until(quic?10000:5000,[&]{return pair.received.size()==2;}),"the profiles did not arrive");
        check(pair.received[0]==real && pair.received[1]==large && asked==2,"a profile changed on the way");
        check(until(3000,[&]{return pair.shown(0)==expected && pair.shown(1)!=0xc86432;}),"the colors were not matched");
        check(QSettings().value("matchColors").toBool() && pair.menuItem(menu)->isChecked(),"the choice was not kept");
        pair.menuItem(menu)->trigger();
        check(until(3000,[&]{return pair.shown(0)==0xc86432 && pair.shown(1)==0xc86432;}),"the colors stayed matched");
        // Asked again at once, the host sends nothing new. Later it reads its displays again.
        pair.session.setColorMatching(true);
        until(300,[]{return false;});
        check(asked==2 && pair.profiles==2,"a quick second request read the profiles again");
        pair.session.setColorMatching(false);
        until(1100,[]{return false;});
        pair.session.setColorMatching(true);
        check(until(5000,[&]{return asked==4 && pair.profiles==4;}),"the profiles did not come again");
        check(until(3000,[&]{return pair.shown(0)==expected;}) && !pair.ended,"no match the second time");
        pair.session.setColorMatching(false);
    }
    // Older versions on either side never see the new messages.
    for (const bool olderHost:{false,true}) {
        Pair pair;
        int asked=0;
        pair.host.setProfileSource([&](const flux::Display &){++asked;return real;});
        (olderHost?pair.host:pair.viewer).limitAbilities(~quint32(ColorProfiles));
        pair.connectAll(quic);
        std::unique_ptr<QMenu> menu;
        check(!(pair.abilities&ColorProfiles) && !pair.menuItem(menu),"offered without an agreement");
        pair.session.setColorMatching(true);
        pair.viewer.setColorMatching(true);
        until(400,[]{return false;});
        check(!asked && !pair.profiles && !pair.ended && pair.frames>3,"an earlier version was sent profiles");
        check(pair.shown(0)==0xc86432,"colors changed without a profile");
        pair.session.setColorMatching(false);
    }
    // A host that does not know the colors of a display says so.
    {
        Pair pair;
        pair.host.setProfileSource([&](const flux::Display &d){return d.id=="one"?QByteArray("not a profile"):QByteArray();});
        pair.connectAll(quic);
        pair.session.setColorMatching(true);
        check(until(5000,[&]{return pair.received.size()==2;}) && pair.received[0].isEmpty() && pair.received[1].isEmpty(),
              "unknown colors were not said");
        until(200,[]{return false;});
        check(pair.shown(0)==0xc86432 && !pair.ended,"unknown colors changed the picture");
        pair.session.setColorMatching(false);
    }
    qInfo()<<"Profiles only when asked, in pieces of the right size, matched and back, older versions and unknown colors passed"
           <<(quic?"over QUIC":"over TLS");
}
// Opt-in. What matching costs per picture on this computer, with the threads
// Qt gives it. A desktop with text and areas, and noise as the worst case.
void measure() {
    // Processor time of all threads, where the system tells it.
    const auto cpu=[]{
#ifdef Q_OS_UNIX
        rusage u{};getrusage(RUSAGE_SELF,&u);
        return (u.ru_utime.tv_sec+u.ru_stime.tv_sec)*1e3+(u.ru_utime.tv_usec+u.ru_stime.tv_usec)/1e3;
#else
        return 0.;
#endif
    };
    const QList<std::pair<const char *,QColorSpace>> sources{{"Display P3",QColorSpace::DisplayP3},{"calibrated",profileColors(calibrated())}};
    for (const QSize size:{QSize(1920,1080),QSize(3840,2160)}) for (const bool noise:{false,true}) {
        QImage picture(size,QImage::Format_RGB32);
        auto *random=QRandomGenerator::global();
        for (int y=0;y<size.height();++y) {
            auto *line=reinterpret_cast<QRgb *>(picture.scanLine(y));
            for (int x=0;x<size.width();++x)
                line[x]=noise ? 0xff000000|random->generate() : (y/40+x/300)%5 ? qRgb(30+x*200/size.width(),60,200-y*150/size.height()) :
                        (x/3+y)%7 ? qRgb(250,250,248) : qRgb(20,20,30);
        }
        for (const auto &[name,from]:sources) {
            ColorMatch match;
            match.set(from,QColorSpace::SRgb);
            QList<double> wall,used;
            for (int n=0;n<15;++n) {
                auto copy=picture.copy();
                QElapsedTimer clock;
                const double before=cpu();
                clock.start();
                match.apply(copy);
                wall.append(clock.nsecsElapsed()/1e6);used.append(cpu()-before);
            }
            std::sort(wall.begin(),wall.end());std::sort(used.begin(),used.end());
            qInfo().noquote()<<QString("%1x%2 %3 from %4: %5 ms (fastest %6), %7 ms of processor time")
                .arg(size.width()).arg(size.height()).arg(noise?"noise":"desktop",name).arg(wall[7],0,'f',2).arg(wall[0],0,'f',2).arg(used[7],0,'f',1);
        }
    }
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("ProfileTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    try {
        if (app.arguments().contains("--measure")) {measure();return 0;}
        profiles();pieces();transforms();
        session(app.arguments().contains("--quic"));
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
