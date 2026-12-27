// The shared clipboard: what may leave a computer, how a copy is noticed when
// the system does not tell, and which session gets it. `--pair` runs a whole
// session between two processes, each with a clipboard of its own, and `--files`
// what happens to copied files, see sharedfiles.h and copiedfiles.h. Offscreen
// only, so the clipboard and input of this computer are never touched.
#include "clipboard.h"
#include "collaboration.h"
#include "localclipboard.h"
#include "transfer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QProcess>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QUrl>
#include <QtEndian>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace flux;
namespace {
void check(bool ok,const QByteArray &why) {if (!ok) throw std::runtime_error(why.toStdString());}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
void rest(int ms) {until(ms,[]{return false;});}
using Kept=ClipboardContents::Kept;
QImage photo(int w,int h,bool clear) {
    QImage image(w,h,clear?QImage::Format_ARGB32:QImage::Format_RGB32);
    for (int y=0;y<h;++y) for (int x=0;x<w;++x)
        image.setPixel(x,y,qRgba(x*255/w,y*255/h,(x*7^y*3)&255,clear?(x+y)&255:255));
    return image;
}
void contents() {
    Kept why;
    auto take=[&](const QMimeData &m,bool passOn=false,bool secrets=false){return ClipboardContents::take(&m,false,passOn,secrets,why);};
    const QString all=QString::fromUtf8("line one\nzwei – ₹ 🌍 あ\ttab ");
    QMimeData mime;mime.setText(all);
    auto back=ClipboardContents::unpack(take(mime).pack());
    check(back.text.text==all && why==Kept::No && !back.secret && back.image.isNull(),"text changed");
    mime.setText(all.repeated(30000));
    const auto large=take(mime).pack();
    check(large.size()>1000000 && ClipboardContents::unpack(large).text.text==mime.text(),"a long text changed");
    mime.setText(QString(ClipboardContents::maxText+1,'x'));
    check(take(mime).empty() && why==Kept::TooLarge,"a text without end");
    // Bold and the like come along only when asked, and only as runs made here.
    mime.setText("ab");mime.setHtml("<a href='x'><b>a</b></a>b");
    check(ClipboardContents::take(&mime,true,false,false,why).pack().contains(",[0,\"b\"]]") && !take(mime).pack().contains("[[") ,"emphasis");
    back=ClipboardContents::unpack(ClipboardContents::take(&mime,true,false,false,why).pack());
    check(back.text.html.contains("<b>a</b>") && !back.text.html.contains("href"),"markup");
    // A link from a browser. Safari and Firefox add it as a URL.
    QMimeData link;link.setUrls({QUrl("https://example.com/a?b=c")});link.setText("https://example.com/a?b=c");
    check(take(link).text.text=="https://example.com/a?b=c","a copied link stays behind");
    QMimeData bare;bare.setUrls({QUrl("https://example.com/")});
    check(take(bare).text.text=="https://example.com/","a link without text stays behind");
    QMimeData files;files.setUrls({QUrl::fromLocalFile("/tmp/report.pdf")});files.setText("report.pdf");
    check(take(files).empty() && why==Kept::Files,"a file's path left as text");
    // Invitations and workspace keys. Text that merely holds such a run of characters is no key.
    const QString key(43,'k');
    for (const auto &secret:{QString("flux://join/abc"),QString("see https://x/watch#1"),key," "+key+"\n"}) {
        mime.clear();mime.setText(secret);
        check(take(mime,true,true).empty() && why==Kept::Private,"an invitation left by itself");
        check(ClipboardText::encode(&mime,false,true).isEmpty(),"an invitation left by itself for an older version");
    }
    mime.setText("digest="+key+" ok");
    check(!take(mime).empty(),"code with a long word stays behind");
    // Password managers on Linux, on Windows in three ways, and what this app writes itself.
    for (const auto &[name,value]:std::initializer_list<std::pair<QString,QByteArray>>{{"x-kde-passwordManagerHint","secret"},
            {"application/x-qt-windows-mime;value=\"ExcludeClipboardContentFromMonitorProcessing\"","1"},
            {"application/x-qt-windows-mime;value=\"CanIncludeInClipboardHistory\"",QByteArray(4,0)},
            {"application/x-qt-windows-mime;value=\"CanUploadToCloudClipboard\"",QByteArray(4,0)}}) {
        QMimeData password;password.setText("hunter2");password.setData(name,value);
        check(take(password).empty() && why==Kept::Private && ClipboardText::encode(&password,false,true).isEmpty(),"a password left by itself");
        back=ClipboardContents::unpack(take(password,true,true).pack());
        check(back.text.text=="hunter2" && back.secret,"a pasted password lost its mark");
    }
    QMimeData history;history.setText("x");history.setData("application/x-qt-windows-mime;value=\"CanIncludeInClipboardHistory\"",QByteArray("\1\0\0\0",4));
    check(!take(history).empty(),"text that may be kept is no secret");
    // What another session placed goes on only when someone uses it.
    const auto placed=ClipboardText{"theirs",{}}.mime();
    check(take(*placed).empty() && take(*placed,true).text.text=="theirs","passed on by itself");
    // Images keep every pixel. A spreadsheet brings text and a picture of it.
    for (const bool clear:{false,true}) for (const auto size:{QSize(1,1),QSize(3,700),QSize(1920,1080),QSize(4000,3)}) {
        const auto image=photo(size.width(),size.height(),clear);
        QMimeData m;m.setImageData(image);
        const auto got=ClipboardContents::unpack(take(m).pack()).image;
        check(got.size()==size && got.convertToFormat(image.format())==image,"an image changed");
    }
    QMimeData sheet;sheet.setText("1\t2");sheet.setImageData(photo(20,20,false));
    check(take(sheet).image.isNull() && take(sheet).text.text=="1\t2","a sheet became a picture");
    QMimeData huge;huge.setImageData(QImage(9000,5000,QImage::Format_RGB32));
    check(take(huge).empty() && why==Kept::TooLarge,"an image without end");
    // Damaged and hostile contents. None may crash, and none may cost much memory.
    QMimeData m;m.setImageData(photo(300,200,true));
    const auto good=take(m).pack();
    auto *random=QRandomGenerator::global();
    for (int i=0;i<4000;++i) {
        auto bad=good;
        for (int n=random->bounded(1,4);n;--n) bad[random->bounded(i%2?int(bad.size()):40)]=char(random->bounded(256));
        if (i%3==0) bad.truncate(random->bounded(bad.size()));
        const auto got=ClipboardContents::unpack(bad);
        check(got.image.isNull() || qint64(got.image.width())*got.image.height()<=ClipboardContents::maxPixels,"a damaged image");
    }
    auto section=[](char kind,const QByteArray &body){QByteArray b(5,kind);qToBigEndian(quint32(body.size()),b.data()+1);return b+body;};
    // One band that claims 128 KiB and holds 100 MB of zeros.
    QByteArray bomb(5,0);qToBigEndian(quint16(400),bomb.data());qToBigEndian(quint16(100),bomb.data()+2);
    auto zeros=qCompress(QByteArray(100<<20,0),9);qToBigEndian(quint32(120000),zeros.data());
    QByteArray size(4,0);qToBigEndian(quint32(zeros.size()),size.data());
    check(ClipboardContents::unpack(section(3,bomb+size+zeros)).empty(),"a packed bomb");
    check(ClipboardContents::unpack(good+good).empty() && ClipboardContents::pictured(good) && !ClipboardContents::pictured(section(1,"ok")),"several images in one");
    check(ClipboardContents::unpack(section(1,"\xff\xfe")).empty() && ClipboardContents::unpack(section(1,QByteArray("a\0b",3))).empty() &&
          ClipboardContents::unpack("\1\xff\xff\xff\xff").empty() && ClipboardContents::unpack(section(1,"flux://join/x")).empty(),"bad text");
    check(ClipboardContents::unpack(section(1,"ok")+section(99,"later")).text.text=="ok","a later version's addition");
    check(ClipboardContents::unpack(section(1,"ok")+section(2,"[[1,\"other\"]]")).text.html.isEmpty(),"emphasis for another text");
}
// A Mac does not tell a program in the background that something was copied.
void watcher() {
    auto &clip=LocalClipboard::shared();
    qint64 count=5;int told=0;
    clip.setCounter([&]{return count;});
    QObject here;
    const auto link=QObject::connect(&clip,&LocalClipboard::changed,&here,[&]{++told;});
    QObject session;
    ++count;rest(300);
    check(!told,"looked without a session");
    clip.watch(&session);
    told=0;++count;
    check(until(400,[&]{return told==1;}),"a copy in another program went unnoticed");
    rest(300);check(told==1,"one copy counted twice");
    // Qt tells too when the app comes to the front. That is the same copy.
    qApp->clipboard()->setText("same");rest(50);
    check(told==1,"counted without the counter");
    const auto before=clip.revision();
    clip.place(ClipboardText{"theirs",{}}.mime(),&session);++count;rest(300);
    check(told==1 && clip.author()==&session && clip.revision()>before,"what a session placed counted as a copy here");
    ++count;qApp->clipboard()->setText("mine");rest(300);
    check(told==2 && !clip.author(),"a copy here after that");
    clip.unwatch(&session);++count;rest(300);
    check(told==2,"looked after the session ended");
    // Unless files are there that have to go with the next copy, also when no session is left.
    clip.setCounter([&]{return count;},150);
    auto folder=std::make_shared<int>(1);const std::weak_ptr<int> files=folder;
    clip.watch(&session);
    clip.place(ClipboardText{"theirs",{}}.mime(),&session);++count;clip.look();
    clip.keep(std::move(folder));clip.unwatch(&session);rest(500);
    check(!files.expired(),"the files went without a newer copy");
    // Another program copies something, and nobody tells: only the counter does.
    qApp->clipboard()->setText("mine again");
    check(!files.expired(),"noticed without the counter");
    ++count;
    check(until(3000,[&]{return files.expired();}),"the files stay after the last session");
    const int heard=told;++count;rest(500);
    check(told==heard,"looks although nothing is left to wait for");
    clip.setCounter({});QObject::disconnect(link);
}
// One side of a session, with the messages of the other made here.
struct Side {
    Link link;
    Collaboration tools;
    QList<QByteArray> sent;
    bool ready=false;
    explicit Side(bool host,int version):tools(&link,host) {
        QObject::connect(&tools,&Collaboration::outgoing,&tools,[this](const QByteArray &p){if (p[0]==char(Clipboard)) sent.append(p.mid(1));});
        QObject::connect(&tools,&Collaboration::pasteReady,&tools,[this]{ready=true;});
        link.extendedTools();tools.openTools(Clipboard);
        get("\xff?");
        if (version>1) get("\xffV\2");
        get("\xff+");
        rest(120);sent.clear();
    }
    void get(const QByteArray &m) {tools.deliver(char(Clipboard)+m);}
    QByteArray last(char kind) const {
        for (auto i=sent.size();i--;) if (sent[i].size()>1 && sent[i][0]=='\xff' && sent[i][1]==kind) return sent[i];
        return {};
    }
    static QString text(const QByteArray &m) {return ClipboardContents::unpack(m.mid(6)).text.text;}
    void placed(const QByteArray &m) {get("\xffK"+m.mid(2,4));}
    static QByteArray put(quint32 serial,const QByteArray &packed) {QByteArray b("\xffP\0\0\0\0",6);qToBigEndian(serial,b.data()+2);return b+packed;}
};
void sessions() {
    auto *clip=qApp->clipboard();
    auto text=[](const QString &s){ClipboardContents c;c.text.text=s;return c.pack();};
    {
        clip->setText("from before");
        Side host(true,2);
        check(host.sent.isEmpty(),"a host gave away what was there before the session");
        clip->setText("new here");
        check(until(400,[&]{return Side::text(host.last('P'))=="new here";}),"a copy at the host stays there");
        host.sent.clear();
        host.get(Side::put(7,text("theirs")));rest(200);
        check(clip->text()=="theirs" && host.sent.size()==1 && host.last('K')==QByteArray("\xffK\0\0\0\7",6),"theirs was not placed, or went back");
        // What cannot go is said, so that the viewer does not paste an older copy of its own over it.
        auto *files=new QMimeData;files->setUrls({QUrl::fromLocalFile("/tmp/x")});clip->setMimeData(files);
        check(until(400,[&]{return host.last('N').startsWith(QByteArray("\xffN\3",3)) && host.last('N').size()==7;}),"files on the host's clipboard");
        host.sent.clear();
        // An image that was overtaken by the text copied after it.
        ClipboardContents picture;picture.image=photo(900,700,false);
        host.get(Side::put(20,picture.pack()));host.get(Side::put(21,text("after the image")));
        rest(700);
        check(clip->text()=="after the image" && !clip->mimeData()->hasImage(),"an older image took the place of newer text");
        // Several images at once: one is unpacked at a time, and the newest stays.
        for (quint32 i=30;i<40;++i) {picture.image=photo(300+int(i),200,false);host.get(Side::put(i,picture.pack()));}
        check(until(3000,[&]{return clip->image().width()==339;}),"the newest of several images");
        rest(200);check(clip->image().width()==339,"an older image came last");
        host.sent.clear();
        host.get("\xff-");clip->setText("quiet");rest(200);
        host.get(Side::put(8,text("late")));
        check(host.sent.isEmpty() && clip->text()=="quiet","shared after the viewer turned it off");
        // A viewer who may only watch from now on.
        host.get("\xff+");host.sent.clear();
        emit host.link.controlRevoked();
        clip->setText("after control");rest(200);
        host.get(Side::put(50,text("theirs again")));rest(50);
        check(host.sent.isEmpty() && clip->text()=="after control","the clipboard outlived control");
    }
    {
        clip->setText("from before");
        Side viewer(false,2);
        check(viewer.sent.isEmpty(),"sent before anyone used it");
        // It is there to paste all the same, and the key waits for it.
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait && Side::text(viewer.last('P'))=="from before","a copy from before the session cannot be pasted");
        check(!viewer.ready,"did not wait");
        viewer.placed(viewer.last('P'));
        check(viewer.ready && viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Now,"kept waiting");
        viewer.sent.clear();clip->setText("new");
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait && Side::text(viewer.last('P'))=="new","a paste right after a copy");
        viewer.placed(viewer.last('P'));rest(200);
        check(viewer.sent.size()==1,"sent twice");
        // Newer contents over there that cannot come here.
        clip->setText("old here");rest(200);viewer.placed(viewer.last('P'));viewer.sent.clear();
        viewer.get(QByteArray("\xffN\1\0\0\0\2",7));
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Now && viewer.sent.isEmpty(),"pasted an older copy over a newer one");
        // Ctrl+C and Ctrl+V over there in one go, while this computer has a copy of its own that is not there yet.
        clip->setText("mine, older");viewer.sent.clear();
        viewer.tools.expectCopy();viewer.ready=false;
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait && viewer.sent.isEmpty(),"an older copy went over the one just made there");
        viewer.get(Side::put(3,text("fresh")));
        check(viewer.ready && !viewer.last('P').size() && clip->text()=="fresh","the paste did not go on after the copy");
        // Nothing was selected there, so this computer's copy is the one.
        clip->setText("mine again");viewer.sent.clear();
        viewer.tools.expectCopy();viewer.ready=false;
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait,"did not wait for the copy");
        check(until(900,[&]{return Side::text(viewer.last('P'))=="mine again";}) && !viewer.ready,"a copy without a selection stopped the paste");
        viewer.placed(viewer.last('P'));check(viewer.ready,"the paste after it");
        // The same text again, after something else was copied there.
        viewer.get(Side::put(4,text("twice")));viewer.get(QByteArray("\xffN\2\0\0\0\5",7));viewer.sent.clear();
        clip->setText("twice");
        check(until(400,[&]{return Side::text(viewer.last('P'))=="twice";}),"the same text again was taken for an echo");
        viewer.placed(viewer.last('P'));
        // A clipboard manager writes back what just came.
        viewer.get(Side::put(6,text("managed")));viewer.sent.clear();
        clip->setText("managed");rest(200);
        check(!viewer.last('P').size(),"a clipboard manager made an echo");
        // A password leaves with the paste, never with the copy.
        auto *password=new QMimeData;password->setText("hunter2");password->setData("x-kde-passwordManagerHint","secret");
        clip->setMimeData(password);rest(200);
        check(!viewer.last('P').size(),"a password left when it was copied");
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait && ClipboardContents::unpack(viewer.last('P').mid(6)).secret,"a password cannot be pasted");
        viewer.tools.openTools(0);
        check(viewer.ready,"a paste waits for a session that has no clipboard now");
    }
    {
        // An older version knows only new text, and nothing waits for it.
        clip->setText("from before");
        Side viewer(false,1);
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Now && viewer.sent.isEmpty(),"asked too much of an older version");
        clip->setText("new");
        check(viewer.tools.preparePaste(nullptr,{})==Collaboration::Paste::Now && viewer.sent==QList<QByteArray>{"\xffTnew"},"text for an older version");
    }
    {
        // Two computers. What is copied here goes to the one in use, and the other gets it when it is used.
        clip->setText("start");
        Side one(false,2),two(false,2);
        one.tools.setFront(true);rest(50);
        clip->setText("alpha");rest(200);
        check(Side::text(one.last('P'))=="alpha" && two.sent.isEmpty(),"a copy reached the wrong computer");
        // Only passed by on the way to another one, as with tabs: it gets nothing.
        one.tools.setFront(false);two.tools.setFront(true);rest(300);two.tools.setFront(false);
        rest(900);check(two.sent.isEmpty(),"a copy reached a computer that was only passed by");
        two.tools.setFront(true);rest(60);two.tools.setFront(false);rest(500);
        two.tools.setFront(true);rest(250);two.tools.setFront(false);
        rest(900);check(two.sent.isEmpty(),"a copy reached a computer that was passed by twice");
        two.tools.setFront(true);
        check(until(3000,[&]{return Side::text(two.last('P'))=="alpha";}),"the other session lacks the copy");
        // Copy on one computer, paste on the other.
        one.sent.clear();two.sent.clear();
        two.get(Side::put(1,text("beta")));
        check(clip->text()=="beta" && one.sent.isEmpty(),"passed on by itself");
        // Nobody waits for the moment that it takes: a paste and a click are for this computer.
        two.tools.setFront(false);one.tools.setFront(true);
        check(one.tools.preparePaste(nullptr,{})==Collaboration::Paste::Wait && Side::text(one.last('P'))=="beta" && !two.last('P').size(),"cannot paste between two computers");
        one.placed(one.last('P'));one.tools.setFront(false);one.sent.clear();
        two.get(Side::put(2,text("delta")));
        one.tools.clicked();check(one.sent.isEmpty(),"a click in a window behind");
        one.tools.setFront(true);one.tools.setFront(true); // Another window of the same computer.
        one.tools.clicked();
        check(Side::text(one.last('P'))=="delta","a click gets what was copied elsewhere");
        one.placed(one.last('P'));one.sent.clear();rest(900);one.tools.clicked();
        check(one.sent.isEmpty(),"sent twice after a click");
        // The first one to end does not turn off the second.
        one.tools.openTools(0);two.sent.clear();clip->setText("gamma");
        check(until(400,[&]{return Side::text(two.last('P'))=="gamma";}),"the end of one session stopped the other");
    }
    {
        // Longer contents go the way of a file, and a newer copy takes their place.
        Side host(true,2);
        Transfer peer;QByteArray got;QString name;
        peer.enableWindow();
        QObject::connect(&host.tools,&Collaboration::outgoing,&peer,[&](const QByteArray &p){if (p.startsWith(char(Clipboard)+QByteArray("\0\1",2))) peer.receive(p.mid(3));});
        QObject::connect(&peer,&Transfer::send,&peer,[&](const QByteArray &d){host.get(QByteArray("\0\2",2)+d);},Qt::QueuedConnection);
        QObject::connect(&peer,&Transfer::offered,&peer,[&]{name=peer.name();peer.acceptBytes(ClipboardContents::maxPacked);});
        QObject::connect(&peer,&Transfer::receivedBytes,&peer,[&](const QByteArray &d){got=d;});
        const auto book=QString("page ").repeated(400000);
        clip->setText(book.left(100000));rest(90);clip->setText(book);
        check(until(5000,[&]{return ClipboardContents::unpack(got).text.text==book;}),"a long text did not arrive");
        const auto image=photo(1600,900,false);
        clip->setImage(image);
        check(until(8000,[&]{return ClipboardContents::unpack(got).image.size()==image.size();}) &&
              ClipboardContents::unpack(got).image.convertToFormat(QImage::Format_RGB32)==image,"an image did not arrive");
    }
}
}
#include "sharedfiles.h"
#include "sharedpair.h"
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    // The folder for copied files is under the name of the app. Several of these tests run at the same time.
    app.setOrganizationName("FluxDesk");app.setApplicationName(QString("SharedTest%1").arg(app.applicationPid()));
    const auto gone=qScopeGuard([]{QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).removeRecursively();});
    const auto args=app.arguments();
    try {
        if (args.contains("--host")) return pairHost();
        if (args.contains("--pair")) {pairs(args.contains("--quic"));return 0;}
        if (args.contains("--files")) {copiedFiles();return 0;}
        contents();watcher();sessions();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
