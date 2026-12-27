// The host side of the browser guest protocol, and the native half of
// tests/watch.cjs and tests/chrome.cjs. Nothing here captures a screen, plays
// sound or moves the real pointer: every input event goes to a recorder.
#include "browser.h"
#include "clipboard.h"
#include "hostcontrol.h"
#include "localclipboard.h"
#include "recording.h"
#include "soundcodec.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtConcurrentRun>
#include <QtEndian>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <stdexcept>

using namespace flux;
namespace flux { struct BrowserTest; } // browser.h only names it as a friend.
// Polls as BrowserShare does, but without a screen to capture or a system
// dialog to answer. The workspace is on loopback.
struct flux::BrowserTest {
    BrowserShare &share;
    void begin(const QString &id,const QByteArray &key) {
        share.id=id;share.key=key;share.live=true;share.aim(flux::Display{});
    }
    void want(int bits) {share.wanted=bits;}
    void revoke() {share.wanted=0;share.stop(WebControl);}
    void poll(int allow,const QJsonArray &input={}) {share.relay({{"allow",allow},{"input",input}});}
    bool sharing() const {return share.clipboard.active();}
    bool busy() const {return share.clipBusy || share.granting;}
};
namespace {
const QByteArray key(32,'z');
const QString id="0123456789abcdef01234567";
void check(bool ok,const char *what) {if (!ok) throw std::runtime_error(what);}
struct Recorder {
    QVector<Input> events;
    Link::InputSink sink() {return [this](const flux::Display &,Input e){events.append(e);};}
};
QString line(const Input &e) {
    static const char *names[]={"move","down","up","wheel","keydown","keyup","release","text","security","pen"};
    auto text=QString::fromLatin1(names[int(e.action)]);
    if (e.action<=Action::Scroll) text+=QString(" %1 %2").arg(e.x).arg(e.y);
    if (e.action!=Action::Move && e.action!=Action::Release) text+=QString(" %1").arg(e.code);
    return text;
}
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
}
QByteArray input() {
    QFile in;
    return in.open(stdin,QIODevice::ReadOnly)?in.readAll():QByteArray();
}
// 200 ms of 48 kHz stereo, both channels alike.
QByteArray tone() {
    QByteArray pcm(48000*4/5,Qt::Uninitialized);
    for (int i=0;i<pcm.size()/4;++i) {
        const auto value=qint16(i*7%2000-1000);
        qToLittleEndian(value,pcm.data()+i*4);qToLittleEndian(value,pcm.data()+i*4+2);
    }
    return pcm;
}
QByteArray pattern(int size) {
    QByteArray bytes(size,Qt::Uninitialized);
    for (int i=0;i<size;++i) bytes[i]=char((i*31+7)&255);
    return bytes;
}
// A generated display for tests/chrome.cjs: four quarters whose colors turn with each frame.
QImage screen(int number) {
    static const QRgb colors[]={qRgb(214,40,40),qRgb(30,170,70),qRgb(30,80,220),qRgb(240,200,30)};
    QImage image(640,360,QImage::Format_RGB32);
    QPainter paint(&image);
    for (int q=0;q<4;++q) paint.fillRect(q%2*320,q/2*180,320,180,QColor(colors[(q+number+3)%4]));
    paint.end();
    return image;
}
// One second of a recording as the desktop writes it: ten pictures, each of
// its own color, over a 440 Hz tone.
bool movie(const QString &path,MovieFile::Kind kind) {
    auto file=MovieFile::make(kind);
    // A video as large as a display. Below 720 lines, newer versions of Windows convert to the colors of old television.
    const auto size=kind==MovieFile::Kind::AVI?QSize(320,180):QSize(1280,720);
    if (!file || !file->start({path,size,true})) return false;
    QByteArray pcm(192000,Qt::Uninitialized);
    for (int i=0;i<48000;++i) {
        const auto value=qint16(std::lround(8000*std::sin(i*2*std::numbers::pi*440/48000)));
        qToLittleEndian(value,pcm.data()+i*4);qToLittleEndian(value,pcm.data()+i*4+2);
    }
    for (int k=0;k<10;++k) {
        QImage picture(size,QImage::Format_RGB32);
        picture.fill(qRgb(20+k*24,230-k*22,90));
        if (!file->picture(picture,k*100000) || !file->sound(pcm.mid(k*19200,19200))) return false;
    }
    return file->finish(1000000);
}

void crypto() {
    const auto aad=web::label(id,"input",1);
    check(aad==id.toLatin1()+".input.1" && web::label(id,"up",3,7)==id.toLatin1()+".up.3.7","labels");
    const auto sealed=web::seal("hello",key,aad,web::Guest);
    check(web::open(sealed,key,aad,web::Guest,16)=="hello","round trip");
    check(QByteArray::fromBase64(sealed).at(0)=='G' && QByteArray::fromBase64(web::seal("x",key,aad)).at(0)=='H',
          "the sender in the nonce");
    check(web::seal("x",key,aad)!=web::seal("x",key,aad),"fresh nonces");
    check(web::open(sealed,key,web::label(id,"input",2),web::Guest,16).isEmpty(),"another number");
    check(web::open(sealed,key,aad,web::Host,16).isEmpty(),"reflected to its sender");
    check(web::open(sealed,key,aad,web::Guest,4).isEmpty(),"longer than allowed");
    check(web::open(sealed,QByteArray(32,'y'),aad,web::Guest,16).isEmpty(),"another key");
    const auto raw=QByteArray::fromBase64(sealed);
    for (int i:{1,12,int(raw.size())-1}) {
        auto bad=raw;bad[i]=char(bad[i]^1);
        check(web::open(bad.toBase64(),key,aad,web::Guest,16).isEmpty(),"tampered");
    }
    check(web::open(raw.left(28).toBase64(),key,aad,web::Guest,16).isEmpty(),"nothing sealed");
    check(web::open(sealed.chopped(4),key,aad,web::Guest,16).isEmpty(),"truncated");
    check(web::open("*"+sealed,key,aad,web::Guest,16).isEmpty(),"not base64");
    check(web::open(sealed,key.left(31),aad,web::Guest,16).isEmpty() && web::seal("x",key.left(31),aad).isEmpty() &&
          web::seal({},key,aad).isEmpty(),"bad key or empty message");
    // Frames keep the associated data earlier guests expect.
    check(web::open(BrowserShare::seal("jpeg",key,id,5),key,id.toLatin1()+".5",web::Host,16)=="jpeg","frames");
}
void frames() {
    // Prepared on a worker thread, as the dialog does.
    QImage frame(480,270,QImage::Format_RGB32);frame.fill(Qt::green);
    const auto make=[&](const QImage &last,int seq){
        return QtConcurrent::run(&BrowserShare::prepare,frame,last,QString("Browser guest"),key,id,seq).result();
    };
    const auto first=make({},1);
    const auto still=make(first.marked,2);
    frame.setPixel(4,12,qRgb(230,19,5));
    const auto next=make(still.marked,2);
    check(!first.packet.isEmpty() && first.marked.pixel(1,260)!=frame.pixel(1,260),"watermarked frame");
    check(still.packet.isEmpty() && still.error.isEmpty(),"an unchanged frame is not sent again");
    check(!next.packet.isEmpty(),"a changed pixel is sent");
    const auto jpeg=web::open(first.packet,key,id.toLatin1()+".1",web::Host,294884);
    check(jpeg.startsWith("\xff\xd8") && QImage::fromData(jpeg).size()==QSize(480,270),"JPEG inside");
}
void keys() {
    const QList<std::pair<QString,int>> known{{"KeyA",Qt::Key_A},{"KeyZ",Qt::Key_Z},{"Digit0",Qt::Key_0},{"Digit9",Qt::Key_9},
        {"Numpad5",Qt::Key_5|keypadFlag},{"NumpadEnter",Qt::Key_Enter|keypadFlag},{"NumpadMultiply",Qt::Key_Asterisk|keypadFlag},
        {"F1",Qt::Key_F1},{"F12",Qt::Key_F12},{"F20",Qt::Key_F20},{"ControlLeft",Qt::Key_Control},{"MetaRight",Qt::Key_Meta},
        {"AltRight",Qt::Key_AltGr},{"Enter",Qt::Key_Return},{"Quote",Qt::Key_Apostrophe},{"Backquote",Qt::Key_QuoteLeft},
        {"ArrowLeft",Qt::Key_Left},{"Space",Qt::Key_Space},{"Escape",Qt::Key_Escape}};
    for (const auto &[code,value]:known) check(GuestInput::key(code)==value,"known key");
    for (const char *code:{"","Key","KeyAA","Keya","Digit","Digit10","F0","F01","F21","F1x","Fn","Numpad","IntlRo",
                           "AudioVolumeUp","escape","Escape ","ShiftLeft\n"})
        check(!GuestInput::key(QString::fromLatin1(code)),"unknown key");
}
void guestInput() {
    Recorder r;
    GuestInput guest(r.sink(),flux::Display{"1","Test",{0,0,800,600},{800,600}});
    const auto apply=[&](const QByteArray &text,qint64 ms=0){r.events.clear();return guest.apply(text,ms);};
    check(apply(R"([["move",0,65535],["down",10,20,1],["up",10,20,5],["wheel",1,2,-120],["keydown","KeyA"],)"
                R"(["keyup","IntlRo"],["keyup","KeyA"],["release"]])")==GuestInput::Applied,"valid batch");
    QStringList lines;
    for (const auto &e:std::as_const(r.events)) lines<<line(e);
    check(lines==QStringList{"move 0 65535","down 10 20 1","up 10 20 5","wheel 1 2 -120",QString("keydown %1").arg(Qt::Key_A),
                             QString("keyup %1").arg(Qt::Key_A),"release"},"events in order without unknown keys");
    for (const char *bad:{"","{}","[]","[[]]","[1]",R"(["move"])",R"([["move",1]])",R"([["move",1,2,3]])",R"([["move",-1,0]])",
            R"([["move",65536,0]])",R"([["move",1.5,0]])",R"([["move","1",0]])",R"([["move",null,0]])",R"([["move",1e400,2]])",
            R"([["down",1,2,0]])",R"([["down",1,2,6]])",R"([["down",1,2]])",R"([["wheel",1,2,0]])",R"([["wheel",1,2,1201]])",
            R"([["keydown",65]])",R"([["keydown","Key A"]])",R"([["keydown",""]])",R"([["keydown","KeyA","KeyB"]])",
            R"([["type","KeyA"]])",R"([["release",1]])",R"([["move",1,2],"move"])",R"([[["move",1,2]]])",
            R"([["move",1,2]] trailing)",R"([["paste","KeyV",1]])",R"([["paste","KeyV",1,""]])",R"([["paste","KeyV",1,7]])",
            R"([["paste","KeyV","1","a"]])",R"([["paste","KeyV",-1,"a"]])",R"([["paste","IntlRo",1,"a"]])",R"([["paste",86,1,"a"]])",
            R"([["paste","KeyV",1,"a\u0000b"]])",R"([["paste","KeyV",1,"a"],["release"]])",R"([["move",1,1],["paste","KeyV",1,"a"]])"})
        check(apply(bad)==GuestInput::Malformed && r.events.isEmpty(),"a malformed batch changes nothing");
    QByteArray many="[",burst="[";
    for (int i=0;i<=GuestInput::maxEvents;++i) many+=QByteArray(i?",":"")+R"(["move",1,1])";
    for (int i=0;i<60;++i) burst+=QByteArray(i?",":"")+R"(["move",1,1])";
    many+="]";burst+="]";
    check(apply(many)==GuestInput::Malformed && r.events.isEmpty(),"too many events");
    check(apply("[[\"keydown\",\""+QByteArray(3000,'A')+"\"]]")==GuestInput::Malformed,"too large");
    // Text comes before its key, as long as fits in one message, which other events never fill.
    QStringList order;
    GuestInput typed([&](const flux::Display &,Input e){order<<line(e);},flux::Display{});
    typed.paste=[&](QString text,qint64 seen){order<<QString("paste %1 %2").arg(seen).arg(text.size());};
    const auto text=[](int size){return R"([["paste","KeyV",7,")"+QByteArray(size,'a')+"\"]]";};
    const int room=web::maxCopied-int(text(0).size());
    check(typed.apply(text(room),0)==GuestInput::Applied && order==QStringList{QString("paste 7 %1").arg(room),"keydown 86"},
          "text before its key");
    order.clear();
    check(typed.apply(text(room+1),0)==GuestInput::Malformed && order.isEmpty(),"too much text");
    check(typed.apply(R"([["move",1,1])"+QByteArray(web::maxInput,' ')+"]",0)==GuestInput::Malformed && order.isEmpty(),
          "a batch without text stays small");
    hostQuestion(true);
    check(typed.apply(text(1),0)==GuestInput::Skipped && order==QStringList{"release"},"text while a question is open here");
    hostQuestion(false);
    // A burst beyond a human pace releases everything instead of typing on.
    GuestInput fresh(r.sink(),flux::Display{});
    r.events.clear();
    for (int i=0;i<4;++i) check(fresh.apply(burst,1000)==GuestInput::Applied,"within the burst");
    check(fresh.apply(burst,1000)==GuestInput::Throttled && r.events.last().action==Action::Release,"throttled");
    check(fresh.apply(burst,1600)==GuestInput::Applied,"refilled after a while");
    // Numbers only grow. An old number is skipped and a gap releases first.
    GuestInput numbered(r.sink(),flux::Display{});
    const auto receive=[&](qint64 n,const QByteArray &plain,qint64 sealedAs=-1,web::Sender from=web::Guest){
        r.events.clear();
        const auto label=web::label(id,"input",sealedAs<0?n:sealedAs);
        return numbered.receive(id,key,n,QString::fromLatin1(web::seal(plain,key,label,from)),0);
    };
    check(receive(1,R"([["move",5,5]])")==GuestInput::Applied && r.events.size()==1,"first batch");
    check(receive(1,R"([["move",6,6]])")==GuestInput::Skipped && r.events.isEmpty(),"replayed number");
    check(receive(3,R"([["move",7,7]])")==GuestInput::Applied && r.events.size()==2 &&
          r.events[0].action==Action::Release,"a gap releases first");
    check(receive(4,R"([["move",1,1]])",5)==GuestInput::Malformed && r.events.size()==1 &&
          r.events[0].action==Action::Release,"sealed for another number");
    check(receive(5,R"([["move",1,1]])",-1,web::Host)==GuestInput::Malformed,"sealed by the host");
    check(receive(6,R"([["move",-5,1]])")==GuestInput::Malformed && r.events.size()==1,"invalid inside");
}
void sharedInput() {
    // The dialog feeds SharedInput, which knows what each participant holds.
    Recorder r;
    auto group=std::make_shared<SharedInput>(r.sink());
    GuestInput guest(group->participant(),flux::Display{});
    check(guest.apply(R"([["down",100,200,1],["down",100,200,2]])",0)==GuestInput::Applied && r.events.size()==2,"pressed");
    r.events.clear();
    guest.release();
    check(r.events.size()==2 && r.events[0].action==Action::Up && r.events[1].action==Action::Up,"release lifts buttons");
    // X11 needs a display to know key codes.
    if (nativeKey(Qt::Key_A)>=0) {
        r.events.clear();
        guest.apply(R"([["keydown","KeyA"]])",10000);
        guest.release();
        check(r.events.size()==2 && r.events[1].action==Action::KeyUp && r.events[1].code==Qt::Key_A,"release lifts keys");
    }
}
// A question to the person at this computer holds a guest's input, as it does
// a viewer's, so that the guest cannot answer it.
void question() {
    Recorder r;
    GuestInput guest(r.sink(),flux::Display{});
    hostQuestion(true);
    const auto result=guest.apply(R"([["move",5,5],["down",5,5,1],["keydown","KeyY"]])",0);
    check(result==GuestInput::Skipped && std::all_of(r.events.begin(),r.events.end(),[](const Input &e){
        return e.action==Action::Release;}),"a guest could answer a question here");
    hostQuestion(false);
    r.events.clear();
    check(guest.apply(R"([["move",5,5]])",0)==GuestInput::Applied && r.events.size()==1,"guest input stayed held");
}
void files() {
    QTemporaryDir dir;
    check(dir.isValid(),"temporary folder");
    check(GuestFile::portable("report.pdf")=="report.pdf" && GuestFile::portable("Bericht ü.txt")=="Bericht ü.txt" &&
          GuestFile::portable("con.txt")=="download" && GuestFile::portable("name.")=="download","portable names");
    for (const auto &bad:QStringList{"","  ",".","..","a/b","a\\b","a:b","a\tb","a\nb","a*b","a<b",QString(241,'x')})
        check(GuestFile::portable(bad).isEmpty(),"refused names");
    const auto data=pattern(150001);
    const auto sum=QCryptographicHash::hash(data,QCryptographicHash::Sha256);
    GuestFile file;
    for (auto [name,size,digest,folder]:{std::tuple{"a.bin",qint64(0),sum,dir.path()},{"a.bin",web::maxFile+1,sum,dir.path()},
                                        {"a/b",qint64(10),sum,dir.path()},{"a.bin",qint64(10),sum.left(31),dir.path()},
                                        {"a.bin",qint64(10),sum,dir.filePath("missing")}})
        check(!file.begin(folder,name,size,digest).isEmpty() && !file.active(),"invalid offer");
    const auto save=[&](const QString &name,const QByteArray &bytes,const QByteArray &digest,QString &error){
        if (const auto e=file.begin(dir.path(),name,bytes.size(),digest);!e.isEmpty()) {error=e;return QString();}
        for (qint64 at=0;at<bytes.size();at+=web::chunk)
            if (const auto e=file.add(bytes.mid(at,web::chunk));!e.isEmpty()) {error=e;return QString();}
        return file.keep(error);
    };
    QString error;
    const auto first=save("data.bin",data,sum,error);
    check(QFileInfo(first).fileName()=="data.bin" && read(first)==data,"saved");
    const auto second=save("data.bin",data,sum,error);
    check(QFileInfo(second).fileName()=="data (1).bin" && read(first)==data,"never replaces a file");
    check(save("other.bin",data,QByteArray(32,'x'),error).isEmpty() && !error.isEmpty(),"checksum mismatch");
    // Every chunk but the last is full, so a short one means a missing part.
    check(file.begin(dir.path(),"short.bin",data.size(),sum).isEmpty() && !file.add(data.left(100)).isEmpty() &&
          !file.active(),"short chunk");
    check(file.begin(dir.path(),"long.bin",10,sum).isEmpty() && !file.add(QByteArray(11,'x')).isEmpty(),"more than offered");
    check(file.begin(dir.path(),"early.bin",data.size(),sum).isEmpty() && file.add(data.left(web::chunk)).isEmpty() &&
          file.keep(error).isEmpty(),"incomplete");
    check(QDir(dir.path()).entryList(QDir::Files|QDir::Hidden|QDir::System)==QStringList({"data (1).bin","data.bin"}),
          "no partial or unverified files are left");
    const auto offer=[](QJsonObject o,qint64 size){return GuestFile::parse(QJsonDocument(o).toJson(QJsonDocument::Compact),size);};
    const auto hex=QString::fromLatin1(sum.toHex());
    const auto good=offer({{"name","a.txt"},{"size",10},{"sha256",hex}},10);
    check(good.name=="a.txt" && good.size==10 && good.sha256==sum,"offer");
    for (const auto &[o,size]:std::initializer_list<std::pair<QJsonObject,qint64>>{
            {{{"name","a.txt"},{"size",11},{"sha256",hex}},10},{{{"name","a.txt"},{"size",10},{"sha256",hex.toUpper()}},10},
            {{{"name","../a.txt"},{"size",10},{"sha256",hex}},10},{{{"name","a.txt"},{"size",0},{"sha256",hex}},0},
            {{{"name","a.txt"},{"size",web::maxFile+1},{"sha256",hex}},web::maxFile+1},{{{"size",10},{"sha256",hex}},10},
            {{{"name","a.txt"},{"size","10"},{"sha256",hex}},10},{{{"name","a.txt"},{"size",10},{"sha256",hex.left(62)}},10}})
        check(offer(o,size).name.isEmpty(),"invalid offer meta");
    check(GuestFile::parse("not json",10).name.isEmpty() && GuestFile::parse({},10).name.isEmpty(),"unreadable offer");
}
void sound() {
    const auto pcm=tone();
    const auto chunk=BrowserShare::soundChunk(pcm);
    check(chunk.size()==1+3200*2 && chunk[0]=='\1',"16 kHz mono");
    check(qFromLittleEndian<qint16>(chunk.constData()+1)==-993,"averaged samples");
    check(BrowserShare::soundChunk(pcm.left(11)).isEmpty(),"less than one sample");
    if (!SoundEncoder::available()) return;
    SoundEncoder opus(64);
    const auto packed=BrowserShare::soundChunk(pcm,&opus);
    int count=0;
    for (qsizetype at=1;at+2<=packed.size();++count) at+=2+qFromBigEndian<quint16>(packed.constData()+at);
    check(packed[0]=='\2' && count==20,"Opus packets of 10 ms");
}
// The clipboard of the offscreen platform belongs to this process alone.
QClipboard *board() {
    check(qApp->platformName()=="offscreen","these checks must not touch a real clipboard");
    return qApp->clipboard();
}
void copiedText() {
    GuestClipboard guest;
    const auto next=[&]{return guest.take().plain;};
    board()->setText("before");
    check(next().isEmpty(),"nothing without control");
    guest.start();
    check(next()==QByteArray(1,GuestClipboard::Ready) && next().isEmpty(),"only a greeting for what was there before");
    board()->setText("one");board()->setText("zwei ü");
    const auto news=guest.take();
    check(news.plain=="\1zwei ü" && news.number==3 && next().isEmpty(),"the latest text once");
    // The guest's text comes here without an echo, unless something newer was copied here.
    guest.paste("theirs",3);
    check(board()->text()=="theirs" && next().isEmpty(),"no echo");
    board()->setText("newer");
    guest.paste("older",3);
    check(board()->text()=="newer" && next()=="\1newer","older text of the guest");
    guest.paste("theirs again",4);
    check(board()->text()=="theirs again" && next().isEmpty(),"text after the news");
    // What stays here. The guest hears only that there is something.
    QImage picture(4,4,QImage::Format_RGB32);picture.fill(Qt::red);
    board()->setImage(picture);
    check(next()==QByteArray(1,GuestClipboard::Other),"a picture");
    board()->setText("flux://10.0.0.2:4000/secret");
    check(next()==QByteArray(1,GuestClipboard::Other),"an invitation");
    auto secret=std::make_unique<QMimeData>();
    secret->setText("hunter2");secret->setData("x-kde-passwordManagerHint","secret");
    board()->setMimeData(secret.release());
    check(next()==QByteArray(1,GuestClipboard::Other),"a password");
    board()->setText(QString(web::maxCopied,'x'));
    check(next().size()==1+web::maxCopied,"the longest text");
    board()->setText(QString(web::maxCopied,'x')+"y");
    check(next()==QByteArray(1,GuestClipboard::TooLong),"too long");
    board()->clear();
    check(next()==QByteArray(1,GuestClipboard::Ready),"an emptied clipboard");
    QObject session;
    LocalClipboard::shared().place(ClipboardText{"from another session",{}}.mime(),&session);
    check(next()==QByteArray(1,GuestClipboard::Other),"text of another session");
    // Nothing that waits outlives control.
    board()->setText("waiting");
    guest.stop();
    board()->setText("after");
    guest.paste("theirs",1000);
    check(next().isEmpty() && board()->text()=="after","after control");
    guest.start();
    check(next()==QByteArray(1,GuestClipboard::Ready),"control again");
}
struct Workspace final : QTcpServer {
    int policy=int(Clipboard)|WebControl;
    QVector<std::pair<QString,QJsonObject>> asked;
    Workspace() {
        connect(this,&QTcpServer::newConnection,this,[this]{
            while (auto *socket=nextPendingConnection())
                connect(socket,&QTcpSocket::readyRead,socket,[this,socket,in=QByteArray()]() mutable {
                    in+=socket->readAll();
                    const auto end=in.indexOf("\r\n\r\n");
                    if (end<0) return;
                    const auto size=QRegularExpression("content-length: *(\\d+)",QRegularExpression::CaseInsensitiveOption)
                                        .match(QString::fromLatin1(in.left(end))).captured(1).toInt();
                    if (in.size()<end+4+size) return;
                    const auto method=QString::fromLatin1(in.mid(9,in.indexOf(' ',9)-9)); // After "POST /v1/".
                    asked.append({method,QJsonDocument::fromJson(in.mid(end+4,size)).object()});
                    in.clear();
                    const auto body=QJsonDocument(answer(method)).toJson(QJsonDocument::Compact);
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "+
                                  QByteArray::number(body.size())+"\r\n\r\n"+body);
                });
        });
        check(listen(QHostAddress::LocalHost,0),"no workspace");
    }
    QJsonObject answer(const QString &method) const {
        if (method=="login") return {{"session",QString(43,'s')}};
        if (method=="directory") return {{"me",1},{"title","Test"},
            {"policy",QJsonObject{{"allow",policy},{"duration",60},{"idle",0},{"displays",1}}},
            {"members",QJsonArray{QJsonObject{{"id",1},{"role","owner"},{"allow",511}}}}};
        return {{"state","approved"},{"allow",asked.last().second["control"].toBool()?int(WebControl):0},{"seconds",60}};
    }
    // The messages on copied text since the last call, opened as the guest's page does.
    QByteArrayList clips() {
        QByteArrayList out;
        for (const auto &[method,body]:std::as_const(asked)) if (method=="web-clip")
            out<<web::open(body["data"].toString().toLatin1(),key,web::label(id,"clip",body["seq"].toInteger()),web::Host,web::maxCopied+1);
        asked.clear();
        return out;
    }
};
bool until(int ms,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done() && clock.elapsed()<ms) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,20);
    return done();
}
void grants() {
    const auto ready=QByteArray(1,GuestClipboard::Ready);
    for (const int policy:{int(Clipboard)|WebControl,int(WebControl)}) {
        const bool copies=policy&Clipboard;
        Workspace workspace;
        workspace.policy=policy;
        Team team(nullptr,QString());
        bool in=false;
        team.signIn(QUrl(QString("http://127.0.0.1:%1").arg(workspace.serverPort())),QByteArray(43,'k'),
                    [&](QJsonObject,QString error){in=error.isEmpty();});
        check(until(5000,[&]{return in;}),"no sign-in");
        // What the clipboard holds at the moment a key is pressed is what it pastes.
        QStringList pressed;
        BrowserShare share(&team,nullptr,[&](const flux::Display &,Input e){
            if (e.action==Action::KeyDown) pressed<<board()->text();});
        check(share.findChildren<QCheckBox *>().first()->text().contains("copied text")==copies,"the host's checkbox");
        BrowserTest test{share};
        test.begin(id,key);
        int number=0;
        const auto paste=[&](const char *text,int seen){
            // As a value, because some compilers take an array alone in these braces for a copy of it.
            const auto plain=QJsonDocument(QJsonArray{QJsonValue(QJsonArray{"paste","KeyV",seen,text})}).toJson(QJsonDocument::Compact);
            ++number;
            return QJsonArray{QJsonObject{{"seq",number},{"data",QString::fromLatin1(
                web::seal(plain,key,web::label(id,"input",number),web::Guest))}}};
        };
        const auto poll=[&](int allow,const QJsonArray &input={}){
            test.poll(allow,input);
            check(until(5000,[&]{return !test.busy();}),"no answer");
            return workspace.clips();
        };
        // X11 needs a display to know key codes, and without one no key is pressed.
        const auto keyed=[&](const QStringList &texts){
            const auto got=std::exchange(pressed,{});
            return nativeKey(Qt::Key_V)<0 || got==texts;
        };
        board()->setText("before");
        workspace.asked.clear();
        check(poll(0).isEmpty() && poll(0,paste("view only",0)).isEmpty() && keyed({}),"view only");
        test.want(WebControl);
        check(poll(0,paste("not yet",0)).isEmpty() && keyed({}) && board()->text()=="before","before the workspace agreed");
        check(poll(WebControl)==(copies?QByteArrayList{ready}:QByteArrayList{}),"control starts");
        check(poll(WebControl,paste("from the guest",1)).isEmpty() && keyed({copies?"from the guest":"before"}),
              "the text is here before its key");
        board()->setText("copied here");
        check(poll(WebControl)==(copies?QByteArrayList{"\1copied here"}:QByteArrayList{}),"copied here");
        // A settings profile can turn it off at any time. The key alone still arrives.
        QSettings().setValue("managed/locked",QStringList{"clipboardSync"});
        QSettings().setValue("managed/settings",R"({"clipboardSync":false})");
        board()->setText("managed");
        check(poll(WebControl,paste("refused",9)).isEmpty() && keyed({"managed"}) && board()->text()=="managed","turned off");
        QSettings().remove("managed");
        check(poll(WebControl)==(copies?QByteArrayList{ready}:QByteArrayList{}),"allowed again");
        board()->setText("on its way");
        check(test.sharing()==copies,"copied text goes with control");
        test.revoke();
        check(!test.sharing(),"copied text ends at once");
        board()->setText("after control");
        // An answer the workspace gave before it heard of this.
        check(poll(WebControl,paste("late",99)).isEmpty() && poll(0).isEmpty() && keyed({}) && board()->text()=="after control",
              "after control");
    }
}
void dialog() {
    // Without a workspace policy that allows them, each grant is off and unavailable.
    Team team(nullptr,QString());
    Recorder r;
    {
        BrowserShare share(&team,nullptr,r.sink());
        const auto boxes=share.findChildren<QCheckBox *>();
        check(boxes.size()==3 && std::none_of(boxes.begin(),boxes.end(),[](QCheckBox *b){
            return b->isChecked() || b->isEnabled();}),"grants are off");
    }
    check(r.events.isEmpty(),"no input without control");
}
int tool(const QStringList &args) {
    const auto mode=args.value(1),session=args.value(2);
    // An AVI, or what this edition records if the name says so.
    if (mode=="--movie") {
        auto kind=MovieFile::Kind::AVI;
        for (const auto k:MovieFile::kinds()) if (args.value(2).endsWith("."+MovieFile::suffix(k))) kind=k;
        if (!args.value(2).endsWith("."+MovieFile::suffix(kind))) return 77;
        if (movie(args.value(2),kind)) return 0;
        // A computer without a graphics card and without OpenH264 has no encoder for MP4. The other kinds always work.
        QFile::remove(args.value(2));
        return kind==MovieFile::Kind::MP4?77:1;
    }
    if (!QRegularExpression("^[a-f0-9]{24}$").match(session).hasMatch()) return 2;
    if (mode=="--screen") {
        const int number=args.value(3).toInt();
        const auto frame=BrowserShare::prepare(screen(number),{},"Browser guest",key,session,number);
        if (number<1 || frame.packet.isEmpty()) return 1;
        std::puts(frame.packet.constData());
        return 0;
    }
    if (mode=="--opus") {
        // Only the full edition has the codec. The test then hears PCM alone.
        if (!SoundEncoder::available()) return 3;
        SoundEncoder opus(64);
        const auto number=args.value(3).toLongLong();
        const auto chunk=BrowserShare::soundChunk(tone(),&opus);
        if (number<1 || chunk.isEmpty()) return 1;
        std::puts(web::seal(chunk,key,web::label(session,"sound",number)).constData());
        return 0;
    }
    if (mode=="--frame") {
        QImage frame(480,270,QImage::Format_RGB32);frame.fill(Qt::green);
        const auto first=BrowserShare::prepare(frame,{},"Browser guest",key,session,1);
        const auto still=BrowserShare::prepare(frame,first.marked,"Browser guest",key,session,2);
        if (first.packet.isEmpty() || !still.packet.isEmpty() || !still.error.isEmpty()) return 1;
        std::puts(first.packet.constData());
        return 0;
    }
    if (mode=="--input") {
        // Batches as the host's poll returns them. The dialog applies them the same way.
        QStringList lines;
        GuestInput guest([&](const flux::Display &,Input e){lines<<line(e);},flux::Display{});
        guest.paste=[&](QString text,qint64 seen){lines<<QString("paste %1 ").arg(seen)+text.replace('\n',"\\n");};
        for (const auto &item:QJsonDocument::fromJson(input()).array()) {
            const auto m=item.toObject();
            if (guest.receive(session,key,m["seq"].toInteger(-1),m["data"].toString(),0)!=GuestInput::Applied) return 1;
        }
        for (const auto &l:std::as_const(lines)) std::puts(l.toUtf8().constData());
        return 0;
    }
    if (mode=="--clip") {
        // A message on what was copied here: its kind, and the text from standard input.
        const auto number=args.value(3).toLongLong();
        const int kind=args.value(4).toInt();
        std::puts(web::seal(char(kind)+(kind==GuestClipboard::Text?input():QByteArray()),key,web::label(session,"clip",number)).constData());
        return number>0?0:2;
    }
    if (mode=="--sound") {
        const auto number=args.value(3).toLongLong();
        std::puts(web::seal(BrowserShare::soundChunk(tone()),key,web::label(session,"sound",number)).constData());
        return number>0?0:2;
    }
    if (mode=="--offer") {
        const int number=args.value(3).toInt();
        const auto data=pattern(150001);
        const QString name="Report ü.txt";
        const auto sum=QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
        const auto meta=QJsonDocument(QJsonObject{{"name",name},{"size",data.size()},{"sha256",sum}}).toJson(QJsonDocument::Compact);
        QJsonArray chunks;
        for (int i=0;i*web::chunk<data.size();++i)
            chunks.append(QString::fromLatin1(web::seal(data.mid(i*web::chunk,web::chunk),key,web::label(session,"down",number,i))));
        std::puts(QJsonDocument(QJsonObject{{"name",name},{"size",data.size()},{"sha256",sum},{"chunks",chunks},
            {"meta",QString::fromLatin1(web::seal(meta,key,web::label(session,"offer",number)))}}).toJson(QJsonDocument::Compact).constData());
        return 0;
    }
    if (mode=="--save") {
        // An upload as the host's polls return it, checked and saved like the dialog does.
        const auto upload=QJsonDocument::fromJson(input()).object();
        const int number=upload["file"].toInt();
        const auto offer=GuestFile::parse(web::open(upload["meta"].toString().toLatin1(),key,web::label(session,"upload",number),
                                                    web::Guest,1024),upload["size"].toInteger());
        GuestFile file;
        if (offer.name.isEmpty() || !file.begin(args.value(3),offer.name,offer.size,offer.sha256).isEmpty()) return 1;
        int next=0;
        for (const auto &item:upload["chunks"].toArray()) {
            const auto chunk=item.toObject();
            const auto bytes=web::open(chunk["data"].toString().toLatin1(),key,web::label(session,"up",number,next),web::Guest,web::chunk);
            if (chunk["index"].toInt(-1)!=next++ || bytes.isEmpty() || !file.add(bytes).isEmpty()) return 1;
        }
        QString error;
        const auto path=file.keep(error);
        if (path.isEmpty()) return 1;
        std::puts(QDir::toNativeSeparators(path).toUtf8().constData());
        return 0;
    }
    return 2;
}
}
int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    if (app.arguments().size()>2) return tool(app.arguments());
    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    app.setOrganizationName("FluxDesk");app.setApplicationName("BrowserTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    try {
        crypto();frames();keys();guestInput();sharedInput();question();files();sound();dialog();copiedText();grants();
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        return 1;
    }
    qInfo()<<"Browser guest sealing, frames, input checks, files, sound, copied text and default grants passed";
    return 0;
}
