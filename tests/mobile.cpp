// The phone app without a phone. Built with -DFLUX_MOBILE=ON on a Mac and run
// with the offscreen platform, each part by itself:
//   --session  joins a host in this process: touches, keys, files, messages
//              and the clipboard
//   --home     the saved computers, the Back key and Teams, without a network
//   --address  a typed address leads through a password to a session
//   --return   a visit that the host leaves comes back by itself
//   --video    the headers and colors of H.264. With a real platform it also
//              draws with OpenGL.
//   --rewrite <in> <out>  a stream as a phone's decoder gets it, for checks
//              with other decoders
#include "avcheader.h"
#include "chatview.h"
#include "clipboard.h"
#include "code.h"
#include "language.h"
#include "collaboration.h"
#include "computers.h"
#include "connect.h"
#include "stats.h"
#include "connectpages.h"
#include "design.h"
#include "link.h"
#include "phone.h"
#include "phoneplanes.h"
#include "phonewidgets.h"
#include "quickkeys.h"
#include "presence.h"
#include "reception.h"
#include "sessionmenu.h"
#include "sheet.h"
#include "team.h"
#include "touch.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QOffscreenSurface>
#include <QOpenGLFramebufferObject>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <thread>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class F> bool until(int ms,F done) {return QTest::qWaitFor(done,ms);}
std::atomic<int> captured{0};
struct Pattern final : Capture {
    QImage image;
    explicit Pattern(const Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++captured%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
CaptureFactory pattern() {
    return +[](const Display &d,int,Sound){return std::unique_ptr<Capture>(std::make_unique<Pattern>(d));};
}
template<class T> T *shown() {
    for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<T *>(w);v && v->isVisible()) return v;
    return nullptr;
}
template<class T> T *top() {
    for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<T *>(w)) return v;
    return nullptr;
}
Config basics() {
    Config cfg;cfg.mode=Mode::Weave;cfg.control=cfg.liveControls=true;cfg.fps=30;
    cfg.screens.append({"pattern","Pattern",{0,0,640,360},{640,360}});
    return cfg;
}
// The parts of the connect screen that a person uses.
struct Screen {
    Connect window;
    QStackedWidget *pages=window.findChild<QStackedWidget *>();
    QPlainTextEdit *field=window.findChild<QPlainTextEdit *>("invitation");
    QPushButton *go=window.findChild<QPushButton *>("connectInvitation"),*cancel=window.findChild<QPushButton *>("cancelConnection");
    // How a connection goes, and why an invitation cannot work.
    QLabel *state=window.findChild<QLabel *>("connectTitle"),*problem=window.findChild<QLabel *>("problem");
    Screen() {
        window.show();
        check(field && go && cancel && state && problem,"no connect screen");
    }
    void join(const QString &text) {field->setPlainText(text);go->click();}
};
void back(QWidget *w) {QTest::keyClick(w,Qt::Key_Back);}

void session() {
    QTemporaryDir downloads;Phone::setDownloads(downloads.path());
    auto *finger=QTest::createTouchDevice();
    QList<Input> received;
    Link host(pattern(),{},[&](const Display &,Input e){received.append(e);});
    // The host's tools, as raw messages.
    QList<QByteArray> chat,clip;
    Transfer files;
    int granted=0;
    QList<QByteArray> arrived;
    files.enableWindow(); // As every host with extended tools does.
    const auto say=[&](Tool kind,const QByteArray &body){host.sendTool(QByteArray(1,char(kind))+body);};
    QObject::connect(&files,&Transfer::send,&host,[&](const QByteArray &data){say(Files,data);});
    QObject::connect(&files,&Transfer::receivedBytes,&host,[&](const QByteArray &data){arrived.append(data);});
    QObject::connect(&files,&Transfer::offered,&host,[&]{files.acceptBytes(1<<20);});
    QObject::connect(&host,&Link::toolsChanged,&host,[&](int mask){granted=mask;});
    QObject::connect(&host,&Link::toolReceived,&host,[&](const QByteArray &data){
        if (data[0]==Files) files.receive(data.mid(1));
        else (data[0]==Chat?chat:clip).append(data.mid(1));
        host.toolConsumed();
    });
    Screen phone;
    phone.join("flux://nothing");
    if (phone.problem->text()!="Check the invitation" || !phone.problem->isVisible()) throw std::runtime_error(("a broken invitation gave: "+phone.problem->text()+" / "+phone.field->toPlainText()).toStdString());
    // The host approves, as the person there would after checking.
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&phone.window,[&](const QString &text){phone.join(text);});
    auto cfg=basics();cfg.options.tools=Chat|Clipboard|Files;cfg.unicodeInput=true;cfg.keyboardHost=KeyboardHost::Windows;
    host.host(cfg,QHostAddress::LocalHost,0);
    check(until(10000,[]{return shown<Viewer>()!=nullptr;}) && phone.window.isHidden(),"the session did not open");
    auto *viewer=shown<Viewer>();
    viewer->resize(640,360);QTest::qWait(100);
    auto *canvas=viewer->findChild<QWidget *>("desktop");
    auto *touch=canvas->findChild<TouchControl *>();
    auto *bar=viewer->findChild<TouchBar *>();
    check(touch && bar,"the session has no touch controls");
    // A tap on the picture is a click over there, in the same place.
    touch->setMode(TouchControl::Direct);
    {
        auto f=QTest::touchEvent(canvas,finger,false);
        f.press(0,{320,180}).commit();f.release(0,{320,180}).commit();
    }
    check(until(5000,[&]{return std::any_of(received.begin(),received.end(),[](const Input &e){
        return e.action==Action::Up && e.code==1 && qAbs(int(e.x)-32768)<300 && qAbs(int(e.y)-32768)<300;});}),"a tap did not click on the host");
    // The other keys take the place of the arrows, and fit.
    bar->show();
    const auto key=[&](const char *name){auto *k=bar->findChild<QAbstractButton *>(name);check(k,"a touch key is missing");return k;};
    check(key("touchLeft")->isVisible() && !key("touchF4")->isVisible(),"the usual touch keys do not show");
    key("touchMore")->click();
    check(!key("touchLeft")->isVisible() && key("touchF4")->isVisible() && key("touchCtrl")->isVisible(),"Fn does not change the keys");
    for (auto *k:bar->findChildren<QAbstractButton *>()) if (k->isVisible()) check(bar->rect().contains(k->geometry()),"a touch key is outside the bar");
    check(viewer->rect().contains(bar->geometry()),"the touch keys do not fit the window");
    key("touchAlt")->click();key("touchF4")->click();
    check(until(5000,[&]{return std::any_of(received.begin(),received.end(),[](const Input &e){
        return e.action==Action::KeyDown && e.code==Qt::Key_F4;});}),"F4 did not reach the host");
    key("touchMore")->click();
    check(key("touchLeft")->isVisible() && !key("touchF4")->isVisible(),"the usual touch keys did not come back");
    // An on-screen keyboard of a phone: what it types, and what it deletes.
    key("touchKeyboard")->click();
    QInputMethodQueryEvent asks(Qt::ImTextBeforeCursor|Qt::ImCursorPosition);
    QApplication::sendEvent(viewer,&asks);
    const int place=asks.value(Qt::ImCursorPosition).toInt();
    check(place>0 && asks.value(Qt::ImTextBeforeCursor).toString().size()==place,"a keyboard sees nothing that it could delete");
    received.clear();
    {
        QInputMethodEvent typed;typed.setCommitString("a");QApplication::sendEvent(viewer,&typed);
        QInputMethodEvent deleted;deleted.setCommitString({},-1,1);QApplication::sendEvent(viewer,&deleted);
    }
    const auto pressed=[&](int code){return std::any_of(received.begin(),received.end(),[&](const Input &e){
        return (e.action==Action::KeyDown && e.code==code) || (e.action==Action::Text && QChar(e.code).toUpper()==QChar(code));});};
    check(until(5000,[&]{return pressed(Qt::Key_A) && pressed(Qt::Key_Backspace);}),"the on-screen keyboard did not reach the host");
    key("touchKeyboard")->click();
    // Back opens and closes the session menu, and never ends the session.
    auto *menu=viewer->findChild<SessionMenu *>();
    back(viewer);check(menu->isOpen(),"Back does not open the session menu");
    back(viewer);check(!menu->isOpen() && shown<Viewer>(),"Back does not close the session menu");

    // A submenu opens in the panel. Its switches work there, and Back goes up.
    menu->open(false);
    menu->findChild<QPushButton *>("zoom")->click();
    auto *fill=menu->findChild<QPushButton *>("scale1");
    check(fill && fill->isVisible() && !QApplication::activePopupWidget(),"a submenu is not a page of the panel");
    back(viewer);check(menu->isOpen() && !fill->isVisible(),"Back did not leave the submenu");
    menu->findChild<QPushButton *>("zoom")->click();menu->findChild<QPushButton *>("scale1")->click();
    check(!menu->isOpen(),"a choice did not close the menu");
    menu->open(false);menu->findChild<QPushButton *>("zoom")->click();
    auto *drag=menu->findChild<QCheckBox *>("pan");
    check(drag && drag->isEnabled() && !drag->isChecked(),"filling the window did not reach the viewer");
    drag->click();check(drag->isChecked() && menu->isOpen(),"a switch of a submenu does nothing");drag->click();
    menu->dismiss();menu->open(false);menu->findChild<QPushButton *>("zoom")->click();menu->findChild<QPushButton *>("scale0")->click();
    // What the home screen keeps of it: the whole picture, before it is made small.
    const auto seen=viewer->snapshot()();
    check(seen.size()==QSize(640,360),"the session gives no picture of the screen");
    // A display that is added takes the place of the one in front, and gives it back.
    {
        auto *run=phone.window.findChild<ViewingSession *>();
        check(run,"there is no session");
        Display extra{"virtual","Virtual screen",{640,0,640,360},{640,360}};extra.virtualScreen=true;
        emit run->transport->displayAdded(1,extra);
        check(until(3000,[&]{return viewer->isHidden() && shown<Viewer>();}),"a new display did not take the place of the old one");
        emit run->transport->displayRemoved(1);
        check(until(3000,[&]{return viewer->isVisible();}),"no display is left on the screen");
        QTest::qWait(100);
    }
    // What a Windows PC asks: who has the password of an administrator, and whose screen to see. Each on a panel.
    {
        auto *run=phone.window.findChild<ViewingSession *>();
        QStringList accounts;
        QObject::connect(&host,&Link::elevationRequested,&host,[&](const QString &account){accounts.append(account);});
        host.enableElevation([](std::function<void(Elevation::Event)>,AdminAccountPtr){return std::unique_ptr<Elevation>();},true);
        QPushButton *row=nullptr;
        // It is among the options, which are filled each time they open.
        check(until(5000,[&]{
            menu->dismiss();menu->open(false);menu->findChild<QPushButton *>("sessions")->click();row=nullptr;
            for (auto *b:menu->findChildren<QPushButton *>("administratorAccess")) if (b->isVisible()) row=b;
            return row!=nullptr;
        }),"the menu does not offer administrator access");
        row->click();
        auto *panel=Sheet::shown(viewer);
        check(panel && panel->findChild<QPushButton *>("administratorThere"),"nothing asks who has the password");
        auto *name=panel->findChild<QLineEdit *>("administratorName"),*password=panel->findChild<QLineEdit *>("administratorPassword");
        auto *ask=panel->findChild<QPushButton *>("administratorAsk");
        check(name && password && ask && password->echoMode()==QLineEdit::Password,"there is no place for the account");
        name->setText("a\\b\\c");password->setText("x");ask->click();
        check(Sheet::shown(viewer)==panel,"a name that is none was sent");
        name->setText("OFFICE\\admin");ask->click();
        check(until(5000,[&]{return accounts==QStringList{"OFFICE\\admin"};}) && password->text().isEmpty(),"the host does not read which account it is");
        host.answerElevation(false);host.enableElevation({});
        check(until(3000,[&]{return !Sheet::shown(viewer);}),"the panel stayed");
        emit run->transport->signedInTold({{1,"anna",true,true,true},{2,"ben",false,true,false}});
        check(until(3000,[&]{return Sheet::shown(viewer);}),"nothing asks whose screen to see");
        QPushButton *ben=nullptr;
        for (auto *b:Sheet::shown(viewer)->findChildren<QPushButton *>()) if (b->text().startsWith("ben") || b->accessibleName().startsWith("ben")) ben=b;
        check(ben,"the panel does not name everyone");
        ben->click();
        check(until(3000,[&]{return !Sheet::shown(viewer);}),"a choice does not close the panel");
    }
    // The keys behind the app icon. Each one closes the menu.
    auto *quick=viewer->findChild<QuickKeys *>();
    check(quick,"the menu has no keys");
    const auto press=[&](const char *name){
        menu->open(false);received.clear();
        for (auto *b:menu->findChildren<QPushButton *>()) if (b->property("key")==name || b->objectName()==name) {
            check(b->isVisible() && b->width()>=60 && b->height()>=44,"a key of the menu is too small for a finger");
            b->click();check(!menu->isOpen(),"the menu stayed open");return;
        }
        throw std::runtime_error("a key of the menu is missing");
    };
    const auto chord=[&](std::initializer_list<int> keys){
        QList<std::pair<Action,int>> want,got;
        for (int k:keys) want.append({Action::KeyDown,k});
        for (auto it=std::rbegin(keys);it!=std::rend(keys);++it) want.append({Action::KeyUp,*it});
        const bool same=until(5000,[&]{
            got.clear();
            for (const auto &e:received) if (e.action==Action::KeyDown || e.action==Action::KeyUp) got.append({e.action,e.code});
            return got==want;
        });
        if (!same) for (const auto &[action,code]:std::as_const(got)) qWarning()<<"The host got"<<int(action)<<Qt::hex<<code;
        return same;
    };
    press("copy");check(chord({Qt::Key_Control,Qt::Key_C}),"Copy did not reach the host");
    // The host is this Mac, where Qt calls Command Control.
    press("switch");check(chord({Qt::Key_Control,Qt::Key_Tab}),"Switch app did not reach the host");
    press("escape");check(chord({Qt::Key_Escape}),"Esc did not reach the host");
    // Without a shared clipboard, Paste types the text.
    QApplication::clipboard()->setText("hi");
    press("paste");
    check(until(5000,[&]{return pressed(Qt::Key_H) && pressed(Qt::Key_I) && !pressed(Qt::Key_V);}),"Paste typed nothing without a shared clipboard");
    // Longer text, written with everything the phone's keyboard can do.
    press("write");
    auto *composer=viewer->findChild<QDialog *>("composer");
    check(composer && composer->isVisible(),"there is no place to write text");
    received.clear();
    composer->findChild<QPlainTextEdit *>("composed")->setPlainText("ok\n");
    composer->findChild<QPushButton *>("typeIt")->click();
    check(until(5000,[&]{return pressed(Qt::Key_O) && pressed(Qt::Key_K) && pressed(Qt::Key_Return);}),"written text did not reach the host");

    auto *tools=top<Collaboration>();
    check(tools && until(5000,[&]{return tools->enabled() && granted;}),"the session tools did not start");
    check(tools->fileAction().startsWith("Send file"),"files cannot be sent");
    tools->present();
    // Messages, both ways.
    auto *log=tools->findChild<ChatView *>("messages");
    say(Chat,"Hello phone");
    check(until(5000,[&]{return log->messages().contains("Hello phone");}),"a message did not arrive");
    tools->findChild<QLineEdit *>("message")->setText(QString::fromUtf8("Grüße"));
    tools->findChild<QPushButton *>("sendMessage")->click();
    check(until(5000,[&]{return chat.contains(QString::fromUtf8("Grüße").toUtf8());}),"a message did not reach the host");
    // A file from the host lands in Downloads, and never over another one.
    QByteArray letter(300000,Qt::Uninitialized);
    for (int i=0;i<letter.size();++i) letter[i]=char(i*7+i/251);
    QDir saved(downloads.path()+"/FluxDesk");
    for (const QString name:{"letter.txt","letter (2).txt"}) {
        check(until(5000,[&]{return !files.busy();}) && files.offerBytes("letter.txt",letter),"the host could not offer a file");
        check(until(10000,[&]{return saved.exists(name);}),"a file did not arrive");
        QFile file(saved.filePath(name));
        check(file.open(QIODevice::ReadOnly) && file.readAll()==letter,"a file changed on its way");
    }
    // Two files to the host, one after the other.
    QTemporaryDir own;
    QList<QUrl> chosen;
    for (const QString name:{"one.bin","two.bin"}) {
        QFile file(own.filePath(name));
        check(file.open(QIODevice::WriteOnly) && file.write(name.toUtf8()+letter)>0,"no file to send");
        chosen.append(QUrl::fromLocalFile(file.fileName()));
    }
    tools->sendDocuments(chosen);
    check(until(15000,[&]{return arrived.size()==2;}) && arrived[0]=="one.bin"+letter && arrived[1]=="two.bin"+letter,"files did not reach the host");
    // The clipboard, as a current host does it.
    auto *mine=QApplication::clipboard();
    mine->setText("from before");
    say(Clipboard,QByteArray("\xff?",2));say(Clipboard,QByteArray("\xffV\2",3));say(Clipboard,QByteArray("\xff+",2));
    check(until(5000,[&]{return clip.contains(QByteArray("\xff?",2)) && clip.contains(QByteArray("\xffV\2",3)) && clip.contains(QByteArray("\xff+",2));}),
          "the phone does not share its clipboard");
    QTest::qWait(300);
    const auto packets=[&]{
        QList<ClipboardContents> list;
        for (const auto &c:clip) if (c.startsWith(QByteArray("\xffP",2))) list.append(ClipboardContents::unpack(c.mid(6)));
        return list;
    };
    check(packets().isEmpty(),"what was copied before the session went by itself");
    ClipboardContents there;there.text.text=QString::fromUtf8("from there ✓");
    const auto offer=[&](quint32 serial,const ClipboardContents &c){
        QByteArray head("\xffP\0\0\0\0",6);qToBigEndian(serial,head.data()+2);say(Clipboard,head+c.pack());
    };
    offer(1,there);
    check(until(5000,[&]{return mine->text()==there.text.text;}) && until(5000,[&]{return clip.contains(QByteArray("\xffK\0\0\0\1",6));}),
          "text from the host is not on the clipboard");
    QTest::qWait(300);
    check(packets().isEmpty(),"text from the host went back to it");
    QImage picture(40,30,QImage::Format_RGB32);picture.fill(qRgb(200,10,60));
    ClipboardContents image;image.image=picture;
    offer(2,image);
    check(until(5000,[&]{return mine->image().size()==picture.size();}) && mine->image().pixelColor(5,5)==QColor(200,10,60),"an image from the host is not on the clipboard");
    mine->setText("from the phone");
    check(until(5000,[&]{return !packets().isEmpty();}) && packets().last().text.text=="from the phone","text from the phone did not reach the host");
    back(tools);
    check(!tools->isVisible() && shown<Viewer>(),"Back did not leave the session tools");
    // Another app is in front, so the host stops sending pictures.
    viewer->setAway(true);QTest::qWait(500);
    const int before=captured;QTest::qWait(500);
    check(captured-before<=2,"pictures go on while another app is in front");
    viewer->setAway(false);
    check(until(5000,[&]{return captured>before+5;}),"pictures did not come back");
    // Disconnecting brings back the connect screen.
    viewer->findChild<QPushButton *>("disconnect")->click();
    check(until(10000,[&]{return phone.window.isVisible() && !shown<Viewer>();}),"the connect screen did not come back");
    check(phone.go->isEnabled() && phone.field->isEnabled(),"the connect screen stayed busy");
    host.stop();
}

void home() {
    Saved::Device office;
    office.key=QByteArray(32,'k');office.routes=QByteArray::fromHex("c0a801140000");qToBigEndian(Saved::port(office.key),office.routes.data()+4);office.name="Office";office.local=true;office.control=true;
    Saved::Device old;old.name="Old laptop";
    check(Saved::save(old,false) && Saved::save(office,false),"no computers to show");
    Screen phone;
    const auto cards=[&]{
        QList<ComputerCard *> list;
        for (auto *b:phone.window.findChildren<ComputerCard *>()) if (b->isVisibleTo(&phone.window)) list.append(b);
        return list;
    };
    check(cards().size()==2 && cards()[0]->accessibleName()=="Connect to Office" && cards()[1]->accessibleName()=="Old laptop","the saved computers do not show");
    for (const auto size:{QSize(412,892),QSize(360,640),QSize(892,412)}) {
        phone.window.resize(size);QTest::qWait(60);
        auto *first=cards()[0],*second=cards()[1];
        check(first->height()>200 && first->width()>300 && second->height()>=60 && !first->geometry().isEmpty(),"the last computer is not the large one");
        const QRect all=first->rect().translated(first->mapTo(&phone.window,QPoint()));
        check(phone.window.rect().contains(all),"the large computer does not fit the window");
    }
    auto *presence=phone.window.findChild<QLabel *>("presence");
    check(presence && !presence->text().isEmpty(),"a saved computer says nothing about whether it answers");
    // Teams opens beside it, and Back returns.
    auto *pages=phone.pages;
    const auto tab=[&](const char *name){phone.window.findChild<QAbstractButton *>(name)->click();};
    tab("openTeams");
    check(pages->currentIndex()==1,"Teams did not open");
    auto *server=phone.window.findChild<QLineEdit *>("teamOrigin"),*secret=phone.window.findChild<QLineEdit *>("teamKey");
    server->setText("http://team.example.com");secret->setText("key");
    QTest::keyClick(secret,Qt::Key_Return);
    check(QSettings().value("teamOrigin").toString().isEmpty() && !secret->text().isEmpty(),"a team server without encryption was accepted");
    back(&phone.window);
    check(pages->currentIndex()==0,"Back did not leave Teams");
    // A finger that scrolls must not press what it started on.
    {
        auto *finger=QTest::createTouchDevice();
        phone.window.resize(412,480);QTest::qWait(80);
        auto *area=qobject_cast<QScrollArea *>(pages->currentWidget());check(area && area->verticalScrollBar()->maximum()>40,"the home screen has nothing to scroll");
        auto *first=cards()[0];
        int pressed=0,offered=0;
        const auto counts=QObject::connect(first,&QPushButton::clicked,first,[&]{++pressed;});
        const auto asks=QObject::connect(first,&ComputerCard::moreRequested,first,[&]{++offered;});
        // At once, and after it rested for longer than a long touch takes.
        const auto top=[&]{
            // A touch while it glides on only stops it.
            check(until(6000,[&]{return QScroller::scroller(area->viewport())->state()==QScroller::Inactive;}),"scrolling does not end");
            area->verticalScrollBar()->setValue(0);QTest::qWait(50);
        };
        for (const int rest:{0,600}) {
            top();
            const auto start=first->mapTo(&phone.window,QPoint(120,150));
            auto f=QTest::touchEvent(&phone.window,finger,false);
            f.press(0,start).commit();
            for (int i=1;i<=12;++i) {QTest::qWait(12);f.move(0,start-QPoint(0,i*10)).commit();}
            QTest::qWait(rest);f.release(0,start-QPoint(0,120)).commit();
            QTest::qWait(400);
            check(area->verticalScrollBar()->value()>40,"a finger does not scroll the home screen");
            check(!pressed && !offered && pages->currentIndex()==0 && !Sheet::shown(&phone.window) && !first->isDown(),"scrolling pressed a computer");
        }
        // Held still it still shows what else there is, and that is no click.
        top();
        const auto spot=first->mapTo(&phone.window,QPoint(120,150));
        auto f=QTest::touchEvent(&phone.window,finger,false);
        f.press(0,spot).commit();
        check(until(3000,[&]{return offered==1;}),"a long touch shows nothing");
        f.release(0,spot).commit();QTest::qWait(100);
        check(!pressed && Sheet::shown(&phone.window),"a long touch also clicked");
        back(&phone.window);check(until(3000,[&]{return !phone.window.findChild<Sheet *>();}),"a sheet stayed");
        // And a tap is a tap.
        QObject::disconnect(first,&QPushButton::clicked,phone.window.findChild<ComputerList *>(),nullptr);
        top();f.press(0,spot).commit();QTest::qWait(30);f.release(0,spot).commit();
        check(until(3000,[&]{return pressed==1;}),"a tap does not press a computer");
        QObject::disconnect(counts);QObject::disconnect(asks);
        area->verticalScrollBar()->setValue(0);phone.window.resize(412,892);QTest::qWait(80);
    }
    // Forgetting asks first.
    const auto answer=[&](const char *name){
        cards()[0]->findChild<QPushButton *>("more")->click();
        auto *sheet=Sheet::shown(&phone.window);
        check(sheet && sheet->findChild<QPushButton *>("forgetSaved"),"the dots show nothing");
        sheet->findChild<QPushButton *>("forgetSaved")->click();
        sheet=Sheet::shown(&phone.window);
        check(sheet && sheet->accessibleName().contains("Office") && sheet->findChild<QPushButton *>(name),"forgetting does not ask");
        sheet->findChild<QPushButton *>(name)->click();
        check(until(3000,[&]{return !phone.window.findChild<Sheet *>();}),"a sheet did not go away");
    };
    answer("forgetNo");
    check(Saved::devices(false).size()==2,"a computer was forgotten without a yes");
    // Back closes what is in front, and nothing else.
    cards()[0]->findChild<QPushButton *>("more")->click();back(&phone.window);
    check(!Sheet::shown(&phone.window) && pages->currentIndex()==0,"Back did not close a sheet");
    check(until(3000,[&]{return !phone.window.findChild<Sheet *>();}),"a sheet stayed");
    // What the home screen knows of a computer goes with it.
    LastSeen::used(office.key,KeyboardHost::Windows);
    LastSeen::keep(office.key,[]{QImage big(1920,1080,QImage::Format_RGB32);big.fill(Qt::darkGreen);return big;});
    check(until(5000,[&]{return !LastSeen::of(office.key).picture.isNull();}),"no picture was kept");
    check(LastSeen::of(office.key).picture.width()==640 && LastSeen::of(office.key).system=="Windows" && LastSeen::of(office.key).used.isValid(),"the last visit is wrong");
    answer("forgetYes");
    check(Saved::devices(false).size()==1 && cards().size()==1,"a computer was not forgotten");
    check(LastSeen::of(office.key).picture.isNull() && !LastSeen::of(office.key).used.isValid(),"a picture of a forgotten computer stayed");
    // A computer that lost its key needs an invitation, not a crash.
    phone.window.connectTo(Saved::devices(false)[0]);
    cards()[0]->click();
    check(phone.go->isEnabled() && phone.problem->text()=="Old laptop needs a new invitation" && phone.field->isVisible(),"a computer without a key was dialed");
    back(&phone.window);check(pages->currentIndex()==0,"Back did not leave the new connection");
    // What is chosen in Settings stays, and About returns to it.
    tab("navSettings");
    for (const auto &[name,key]:{std::pair("touchKeys","touchKeys"),std::pair("vibrate","vibrate"),
                                 std::pair("shareClipboardAlways","shareClipboard"),std::pair("keepScreenOn","keepScreenOn"),std::pair("publicRelays","publicRelays")}) {
        auto *s=phone.window.findChild<QCheckBox *>(name);
        check(s && s->isChecked() && !QSettings().contains(key),"a setting does not start as it should");
        s->click();
        check(QSettings().value(key).toString()=="false","a setting was not kept");
    }
    auto *touch=phone.window.findChild<Segments *>("touchMode"),*theme=phone.window.findChild<Segments *>("theme");
    check(touch && touch->current()==0 && theme && theme->current()==1 && !ui::darkMode() && !QSettings().contains("darkMode"),"a choice does not start as it should");
    touch->part(1)->click();theme->part(2)->click();
    check(QSettings().value("touchMode")=="direct" && ui::darkMode(),"a choice was not kept");
    theme->part(0)->click();
    check(!QSettings().contains("darkMode") && ui::followsSystem(),"the theme does not follow the phone again");
    // A session changes some of it as well.
    tab("navComputers");QSettings().setValue("touchMode","trackpad");QSettings().setValue("touchKeys",true);tab("navSettings");
    check(touch->current()==0 && phone.window.findChild<QCheckBox *>("touchKeys")->isChecked(),"Settings shows what was true before");
    tab("openAbout");check(pages->currentIndex()==3,"About did not open");
    back(&phone.window);check(pages->currentIndex()==2,"Back did not leave About");
    back(&phone.window);check(pages->currentIndex()==0,"Back did not leave Settings");
    // Paste takes a whole invitation at once, and explains anything else.
    tab("addComputer");check(phone.field->isVisible() && phone.pages->currentIndex()==4,"there is no place for an invitation");
    auto *paste=phone.window.findChild<QPushButton *>("pasteInvitation");
    QApplication::clipboard()->clear();paste->click();
    check(phone.problem->text()=="Nothing to paste","an empty clipboard was not explained");
    QApplication::clipboard()->setText("flux://broken");paste->click();
    check(phone.problem->text()=="Check the invitation" && phone.go->isVisible() && !paste->isVisible(),"Paste did not connect by itself");
    phone.window.findChild<QPushButton *>("clearInvitation")->click();
    check(phone.field->toPlainText().isEmpty() && paste->isVisible() && !phone.problem->isVisible(),"Clear left something behind");
    // One computer alone fits a phone held sideways. A link from another app
    // takes the place of whatever was asked before.
    for (const auto &d:Saved::devices(false)) Saved::remove(d,false);
    check(Saved::save(office,false),"no computer to show");
    Screen other;other.window.resize(800,360);QTest::qWait(150);
    auto *open=other.window.findChild<QPushButton *>("connectLast");
    check(open && other.window.size()==QSize(800,360) && other.window.rect().contains(QRect(open->mapTo(&other.window,QPoint()),open->size())),"Connect is out of sight on a phone held sideways");
    other.window.findChild<QPushButton *>("more")->click();check(Sheet::shown(&other.window) && !other.pages->isEnabled(),"what is behind a sheet still answers");
    other.window.open(QUrl("flux://broken"));
    check(!Sheet::shown(&other.window) && other.pages->isEnabled() && other.problem->isVisible(),"a link opened behind a sheet");
}

// A team server that knows one person, three computers and an invitation.
class Office final : public QTcpServer {
public:
    bool silent=false; // Takes requests and never answers.
    QString visit;     // Where a computer that answers by itself leads.
    int asked=0;       // How often someone wanted to go there.
    Office() {
        connect(this,&QTcpServer::newConnection,this,[this]{
            auto *s=nextPendingConnection();
            connect(s,&QTcpSocket::readyRead,s,[s,this]{
                if (silent) return;
                const auto ask=s->property("ask").toByteArray()+s->readAll();s->setProperty("ask",ask);
                const auto head=ask.indexOf("\r\n\r\n");
                if (head<0) return;
                static const QRegularExpression size("content-length: *(\\d+)",QRegularExpression::CaseInsensitiveOption);
                if (ask.size()-head-4<size.match(QString::fromLatin1(ask.left(head))).captured(1).toInt()) return;
                const auto person=[](int id,const char *name){return QJsonObject{{"id",id},{"name",name},{"role","member"}};};
                const auto computer=[](int id,const char *name,int owner,bool online,bool control){
                    return QJsonObject{{"id",id},{"name",name},{"owner",owner},{"online",online},{"control",control}};};
                const QJsonObject all{{"session",QString(43,'s')},{"me",1},{"title","Northwind Support"},{"members",QJsonArray{person(1,"Sam"),person(2,"Ada Brandt"),person(3,"Jonas Weber")}},
                    {"policy",QJsonObject{{"allow",0},{"duration",60},{"idle",0},{"displays",4}}},
                    {"features",QJsonObject{{"unattended",QJsonObject{{"computers",QJsonArray{computer(1,"Reception",2,true,true),computer(2,"Accounting",3,true,false),computer(3,"Warehouse",3,false,true)}}}}}},
                    {"inbox",QJsonArray{QJsonObject{{"id","a"},{"host",2},{"flags",32+Chat+Files},{"until",QDateTime::currentSecsSinceEpoch()+1500}}}}};
                auto reply=all;
                if (!visit.isEmpty() && ask.contains("/v1/unattended-connect ")) {++asked;reply=QJsonObject{{"id",QString(16,'a')}};}
                if (!visit.isEmpty() && ask.contains("/v1/unattended-status ")) reply=QJsonObject{{"state","ready"},{"session","s"}};
                if (!visit.isEmpty() && ask.contains("/v1/claim ")) reply=QJsonObject{{"link",visit}};
                const auto body=QJsonDocument(reply).toJson(QJsonDocument::Compact);
                s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body);
                s->disconnectFromHost();
            });
        });
        check(listen(QHostAddress::LocalHost),"no team server");
    }
    void enter(Screen &phone) {
        phone.window.findChild<QAbstractButton *>("openTeams")->click();
        phone.window.findChild<QLineEdit *>("teamOrigin")->setText(QString("http://127.0.0.1:%1").arg(serverPort()));
        phone.window.findChild<QLineEdit *>("teamKey")->setText(QString(43,'k'));
        phone.window.findChild<QPushButton *>("teamEnter")->click();
        check(until(5000,[&]{return !phone.window.findChildren<Row *>("teamComputer").isEmpty();}),"the team's computers do not show");
    }
};
void team() {
    Office office;Screen phone;office.enter(phone);
    const auto computers=phone.window.findChildren<Row *>("teamComputer");
    check(computers.size()==3 && computers[0]->isEnabled() && computers[1]->isEnabled() && !computers[2]->isEnabled(),"the computers of the team are wrong");
    check(phone.window.findChildren<Row *>("inboxConnect").size()==1,"the invitation is missing");
    // What a computer allows is asked before anyone there hears of it.
    const auto offers=[&](int i){
        computers[i]->click();
        auto *sheet=Sheet::shown(&phone.window);check(sheet,"a computer of the team offers nothing");
        const std::pair has(sheet->findChild<QPushButton *>("visitControl")!=nullptr,sheet->findChild<QPushButton *>("visitView")!=nullptr);
        back(&phone.window);check(until(3000,[&]{return !phone.window.findChild<Sheet *>();}),"a sheet stayed");
        return has;
    };
    check(offers(0)==std::pair(true,true) && offers(1)==std::pair(false,true),"a team computer offers the wrong ways in");
    // Signing out while the server still thinks must not lock the form.
    office.silent=true;phone.window.findChild<Row *>("inboxConnect")->click();
    phone.window.findChild<QPushButton *>("teamMore")->click();
    Sheet::shown(&phone.window)->findChild<QPushButton *>("teamLeave")->click();
    check(until(3000,[&]{return phone.window.findChild<QLineEdit *>("teamOrigin")->isVisible();}),"signing out did not work");
    check(until(3000,[&]{return phone.window.findChild<QLineEdit *>("teamOrigin")->isEnabled();}),"nobody can sign in again");
    check(!Team::remembered(QUrl(QString("http://127.0.0.1:%1").arg(office.serverPort()))),"signing out kept the sign-in");
    // Whoever stayed signed in is asked for nothing at the next start, and Personal keeps it.
    office.silent=false;office.enter(phone);
    const auto sheetOf=[](Screen &s,const char *name){
        auto *more=s.window.findChild<QPushButton *>("teamMore");
        check(until(5000,[&]{return more->isVisible() && !s.window.findChild<Sheet *>();}),"the team does not show");
        more->click();
        auto *sheet=Sheet::shown(&s.window);check(sheet && sheet->findChild<QPushButton *>(name),"the team offers too little");
        sheet->findChild<QPushButton *>(name)->click();
    };
    sheetOf(phone,"teamPersonal");
    check(until(3000,[&]{return phone.window.findChild<QLineEdit *>("teamOrigin")->isVisible();}),"going back to Personal did not work");
    QTest::qWait(400);
    check(phone.window.findChild<QLineEdit *>("teamOrigin")->isVisible(),"it signed in again by itself");
    Screen next;next.window.findChild<QAbstractButton *>("openTeams")->click();
    check(until(5000,[&]{return !next.window.findChildren<Row *>("teamComputer").isEmpty();}),"the sign-in was not kept");
    sheetOf(next,"teamLeave");
    check(until(3000,[&]{return next.window.findChild<QLineEdit *>("teamOrigin")->isVisible();}),"signing out did not work the second time");
    Screen last;last.window.findChild<QAbstractButton *>("openTeams")->click();QTest::qWait(600);
    check(last.window.findChild<QLineEdit *>("teamOrigin")->isVisible() && last.window.findChildren<Row *>("teamComputer").isEmpty(),"a sign-in came back after signing out");
}

// A computer of the team that answers by itself restarts, and the visit comes back.
void teamReturn() {
    Office office;Screen phone;office.enter(phone);
    const auto host=[&]{
        auto link=std::make_unique<Link>(pattern(),Microphones::Factory{},[](const Display &,Input){});
        QObject::connect(link.get(),&Link::pending,link.get(),&Link::approve);
        QObject::connect(link.get(),&Link::invitation,&phone.window,[&](const QString &text){office.visit=text;});
        auto cfg=basics();cfg.relays=RelayAccess::Disabled;
        link->hostInternet(cfg);
        return link;
    };
    auto first=host();
    check(until(15000,[&]{return !office.visit.isEmpty();}),"no invitation");
    phone.window.findChildren<Row *>("teamComputer")[0]->click();
    Sheet::shown(&phone.window)->findChild<QPushButton *>("visitControl")->click();
    check(until(20000,[]{return shown<Viewer>()!=nullptr;}) && office.asked==1,"the visit did not start");
    office.visit.clear();
    first->leave();
    check(until(10000,[&]{return !shown<Viewer>() && phone.window.isVisible();}) && phone.state->text()=="Reconnecting to Reception","the phone does not wait for the computer");
    auto second=host();
    check(until(40000,[]{return shown<Viewer>()!=nullptr;}) && office.asked>=2,"the visit did not come back");
    second->stop();
    check(until(10000,[&]{return !shown<Viewer>() && phone.window.isVisible();}),"the end");
    QTest::qWait(1500);check(phone.state->text()!="Reconnecting to Reception","it came back although it was ended");
}

void comeBack() {
    auto host=std::make_unique<Link>(pattern(),Microphones::Factory{},[](const Display &,Input){});
    QObject::connect(host.get(),&Link::pending,host.get(),&Link::approve);
    Screen phone;
    QObject::connect(host.get(),&Link::invitation,&phone.window,[&](const QString &text){phone.join(text);});
    host->allowResume(60);
    auto cfg=basics();cfg.relays=RelayAccess::Disabled;
    host->hostInternet(cfg);
    check(until(20000,[]{return shown<Viewer>()!=nullptr;}),"the session did not open");
    QTest::qWait(1500); // The secret for the way back crosses once.
    bool ended=false;
    QObject::connect(host.get(),&Link::finished,host.get(),[&]{ended=true;});
    host->leave();
    check(until(10000,[&]{return ended && !shown<Viewer>() && phone.window.isVisible();}),"the phone did not notice the loss");
    check(phone.state->text()=="Reconnecting" && phone.cancel->isVisible() && !phone.go->isEnabled(),"the phone does not try to come back");
    const auto ticket=host->resumption();
    check(ticket.valid(),"the host does not wait for the phone");
    Link next(pattern(),{},[](const Display &,Input){});
    bool asked=false;
    QObject::connect(&next,&Link::pending,&next,[&]{asked=true;});
    next.awaitResume(ticket);
    check(until(30000,[]{return shown<Viewer>()!=nullptr;}) && !asked,"the visit did not come back by itself");
    check(phone.window.isHidden(),"the connect screen stayed in front");
    // Trying can be stopped.
    QTest::qWait(1500);next.leave();
    check(until(10000,[&]{return phone.window.isVisible() && phone.cancel->isVisible();}),"the phone does not try to come back again");
    phone.cancel->click();
    check(until(10000,[&]{return phone.go->isEnabled() && phone.field->isEnabled();}),"trying to come back did not stop");
    QTest::qWait(2500);
    check(phone.go->isEnabled() && !shown<Viewer>(),"it went on after it was stopped");
    next.stop();host->stop();
}

void video() {
    // Headers of VideoToolbox without any limits, of x264 with them, and of
    // x264 with buffering, other colors and the full range.
    struct Sample {const char *hex;int width,height;bool full,older;};
    for (const Sample &s:{Sample{"2764001fac56805005b9",1280,720,false,false},Sample{"6764001facb602802dd80880000003008000001e478c1970",1280,720,false,false},
                          Sample{"6742c028d900780227e5c05b8101032000000300200000078c4c0005b8d8000b71b498600f183248",1920,1080,true,true}}) {
        const auto unit=QByteArray::fromHex(s.hex);
        const auto h=readAvcHeader(unit);
        check(h.valid && h.width==s.width && h.height==s.height && h.chroma==1 && h.depth==8,"a header was misread");
        check(h.fullRange==s.full && h.older==s.older,"the colors of a header were misread");
        check(h.prompt!=unit && h.prompt[0]==unit[0] && !h.prompt.contains(QByteArray("\0\0\1",3)),"a header was not written again");
        const auto again=readAvcHeader(h.prompt);
        check(again.valid && again.prompt==h.prompt && again.width==h.width && again.fullRange==h.fullRange,"the new header is different");
        for (int i=0;i<unit.size();++i) check(!readAvcHeader(unit.left(i)).valid || i>8,"a short header was read");
    }
    check(!readAvcHeader(QByteArray::fromHex("68ce3c80")).valid && !readAvcHeader(QByteArray(200,'\xff')).valid,"something else was read as a header");
    const auto stream=QByteArray::fromHex("0000000127640000010168ff000000016500");
    const auto units=avcUnits(stream);
    check(units.size()==3 && units[0].type()==AvcUnit::Sequence && units[0].data.size()==2 && units[1].data.size()==3 && units[2].type()==AvcUnit::Picture &&
          units[2].data.size()==1,"a stream was not divided");
    check(avcUnits({}).isEmpty() && avcUnits(QByteArray(9,'\0')).isEmpty(),"nothing was divided");
    // Colors, in both layouts and with odd sizes.
    const auto make=[](bool paired,bool full,bool older,int w,int h){
        PhoneFrame f;f.width=w;f.height=h;f.paired=paired;f.fullRange=full;f.older=older;
        const int across=(w+1)/2,down=(h+1)/2;
        f.lineY=w+5;f.lineC=paired?2*across+4:across+3;f.atU=qsizetype(f.lineY)*h;f.atV=paired?f.atU+1:f.atU+qsizetype(f.lineC)*down;
        f.data=QByteArray(f.atU+qsizetype(f.lineC)*down*(paired?1:2),'\x55');
        // Quarters: black, white, red and blue.
        const struct {double r,g,b;} color[]{{0,0,0},{1,1,1},{1,0,0},{0,0,1}};
        const double kr=older?0.299:0.2126,kb=older?0.114:0.0722;
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const auto &c=color[(y>=h/2/2*2?2:0)+(x>=w/2/2*2?1:0)];
            const double l=kr*c.r+(1-kr-kb)*c.g+kb*c.b,u=(c.b-l)/(2*(1-kb)),v=(c.r-l)/(2*(1-kr));
            f.data[qsizetype(y)*f.lineY+x]=char(qRound(full?l*255:16+l*219));
            const auto row=qsizetype(y/2)*f.lineC,at=qsizetype(x/2)*(paired?2:1);
            f.data[f.atU+row+at]=char(qMin(255,qRound(128+u*(full?255:224))));f.data[f.atV+row+at]=char(qMin(255,qRound(128+v*(full?255:224))));
        }
        return f;
    };
    const auto near=[](QRgb a,QRgb b,int by){return qAbs(qRed(a)-qRed(b))<=by && qAbs(qGreen(a)-qGreen(b))<=by && qAbs(qBlue(a)-qBlue(b))<=by;};
    const auto right=[&](const QImage &image,int by,const char *why){
        const int w=image.width(),h=image.height();
        check(near(image.pixel(w/8,h/8),qRgb(0,0,0),by) && near(image.pixel(w*7/8,h/8),qRgb(255,255,255),by) &&
              near(image.pixel(w/8,h*7/8),qRgb(255,0,0),by) && near(image.pixel(w*7/8,h*7/8),qRgb(0,0,255),by),why);
    };
    for (int how=0;how<16;++how) {
        const auto f=make(how&1,how&2,how&4,how&8?63:64,how&8?47:48);
        check(f.valid(),"a picture is not valid");
        right(f.image(),3,"a picture has the wrong colors");
        auto less=f;less.data.chop(f.lineC);
        check(!less.valid() && less.image().isNull(),"an incomplete picture was drawn");
    }
    QSurfaceFormat format;format.setVersion(3,2);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);
    QOffscreenSurface surface;surface.setFormat(format);surface.create();
    if (QGuiApplication::platformName()=="offscreen" || !gl.create() || !gl.makeCurrent(&surface)) {
        qInfo()<<"Drawing with OpenGL was left out. This platform has none.";
        return;
    }
    {
        PhonePainter painter;
        const auto why=painter.prepare();
        if (!why.isEmpty()) throw std::runtime_error(why.toStdString());
        for (int how=0;how<16;++how) {
            const auto f=make(how&1,how&2,how&4,how&8?63:64,how&8?47:48);
            QOpenGLFramebufferObject target(f.width,f.height);
            target.bind();gl.functions()->glViewport(0,0,f.width,f.height);
            painter.paint(f,{0,0,1,1},true);
            right(target.toImage().convertToFormat(QImage::Format_RGB32),4,"OpenGL draws the wrong colors");
            // Zoomed to the lower right quarter, which is blue.
            painter.paint(f,{0.6,0.6,0.3,0.3},false);
            const auto part=target.toImage();
            check(near(part.pixel(2,2),qRgb(0,0,255),4) && near(part.pixel(f.width-3,f.height-3),qRgb(0,0,255),4),"OpenGL shows the wrong part");
            target.release();
        }
        painter.release();
    }
    gl.doneCurrent();
    qInfo()<<"Drew with OpenGL"<<gl.format().majorVersion()<<gl.format().minorVersion();
}
// Every screen at the size of a phone, as pictures to look at.
void shots(const QString &folder) {
    QDir().mkpath(folder);
    QTest::createTouchDevice();
    const auto keep=[&](QWidget *w,const QString &name){
        QTest::qWait(300); // Pages slide in.
        if (!w->grab().save(folder+"/"+name+".png")) throw std::runtime_error("no picture saved");
    };
    const QSize tall(412,892),wide(892,412);
    int n=0;
    for (const auto *name:{"Office PC","MacBook Pro","Home server"}) {
        Saved::Device d;d.key=QByteArray(32,char('a'+n++));d.name=name;d.control=true;d.local=true;
        d.routes=QByteArray::fromHex("c0a801140000");qToBigEndian(Saved::port(d.key),d.routes.data()+4);
        Saved::save(d,false);
    }
    Link host(+[](const Display &d,int,Sound){
        auto p=std::make_unique<Pattern>(d);
        QPainter g(&p->image);QLinearGradient sky(0,0,d.pixels.width(),d.pixels.height());
        sky.setColorAt(0,QColor(38,70,140));sky.setColorAt(1,QColor(120,60,150));g.fillRect(p->image.rect(),sky);
        g.fillRect(QRect(0,d.pixels.height()-48,d.pixels.width(),48),QColor(20,24,32));
        g.fillRect(QRect(240,140,900,560),QColor(250,250,252));g.fillRect(QRect(240,140,900,40),QColor(225,228,235));
        g.setPen(QColor(40,40,50));auto f=g.font();f.setPixelSize(28);g.setFont(f);g.drawText(270,240,"A document on the other computer");
        g.end();
        return std::unique_ptr<Capture>(std::move(p));
    });
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    // Screens as they could look, and one computer that has none yet.
    const auto desktop=[](QColor from,QColor to,bool bottom,QColor window){
        QImage i(1920,1200,QImage::Format_RGB32);QPainter g(&i);QLinearGradient sky(0,0,1200,1200);sky.setColorAt(0,from);sky.setColorAt(1,to);g.fillRect(i.rect(),sky);
        g.fillRect(QRect(0,bottom?1140:0,1920,bottom?60:40),QColor(16,20,28));
        g.fillRect(QRect(180,150,1080,760),window);g.fillRect(QRect(180,150,1080,56),window.darker(112));
        for (int y=0;y<13;++y) g.fillRect(QRect(240,250+y*46,300+(y*197)%560,14),QColor(120,130,150));
        g.fillRect(QRect(1330,300,420,520),window.lighter(104));g.end();
        return i;
    };
    const auto put=[](const QByteArray &key,KeyboardHost host,const QImage &image){LastSeen::used(key,host);LastSeen::keep(key,[image]{return image;});};
    Screen empty;empty.window.resize(tall);
    for (const auto &d:Saved::devices(false)) if (!d.key.isEmpty() && d.name!="Office PC")
        put(d.key,d.name=="Home server"?KeyboardHost::X11:KeyboardHost::Apple,d.name=="Home server"?desktop({96,40,72},{36,20,60},false,{30,30,36}):desktop({30,84,120},{190,120,90},false,{250,250,252}));
    QTest::qWait(600);
    Screen phone;
    const auto online=[&]{
        int n=0;
        for (auto *c:phone.window.findChildren<ComputerCard *>()) c->setState(n++==2?Presence::Offline:Presence::Online);
    };
    const auto keepHome=[&](const QString &name){QTest::qWait(300);online();QApplication::processEvents();QTest::qWait(30);phone.window.grab().save(folder+"/"+name+".png");};
    phone.window.resize(tall);keepHome("home");
    phone.window.resize(wide);keepHome("home-wide");phone.window.resize(tall);
    QTest::qWait(100);phone.window.findChild<QPushButton *>("more")->click();keepHome("sheet");back(&phone.window);QTest::qWait(300);
    phone.window.findChild<QAbstractButton *>("addComputer")->click();keep(&phone.window,"join");
    phone.join("flux://nothing");keep(&phone.window,"join-error");
    phone.window.findChild<QAbstractButton *>("openTeams")->click();keep(&phone.window,"teams");
    back(&phone.window);
    {
        Office office;Screen other;other.window.resize(tall);office.enter(other);keep(&other.window,"team-in");
        other.window.findChild<Row *>("teamComputer")->click();keep(&other.window,"team-sheet");
        other.window.findChild<QAbstractButton *>("navComputers")->click();back(&other.window);QTest::qWait(300);keep(&other.window,"team-home");
    }
    phone.window.findChild<QAbstractButton *>("navSettings")->click();keep(&phone.window,"settings");
    phone.window.findChild<QScrollArea *>()->verticalScrollBar()->setValue(0);
    phone.window.findChild<QPushButton *>("openAbout")->click();keep(&phone.window,"about");back(&phone.window);back(&phone.window);
    {
        const auto all=Saved::devices(false);
        for (const auto &d:all) Saved::remove(d,false);
        Screen first;first.window.resize(tall);keep(&first.window,"welcome");
        for (auto it=all.crbegin();it!=all.crend();++it) Saved::save(*it,false);
    }
    auto *page=phone.window.findChild<ProgressPage *>();
    phone.window.findChild<QFrame *>("navBar")->hide();phone.pages->setCurrentIndex(5);
    page->aim(desktop({30,84,120},{190,120,90},false,{250,250,252}));page->tell("Connecting to MacBook Pro","Checking saved access…",{},"Cancel");keep(&phone.window,"connecting");
    page->aim({});page->tell("Do the digits match?","Read them to the person there. They allow the connection if they see the same.","482913","Cancel");keep(&phone.window,"digits");
    page->fail("Could not connect to Office PC","The other computer did not answer. It may be off or asleep.","Try again");keep(&phone.window,"failed");
    phone.window.resize(QSize(640,360));keep(&phone.window,"failed-wide");
    page->tell("Do the digits match?","Read them to the person there. They allow the connection if they see the same.","482913","Cancel");keep(&phone.window,"digits-wide");
    check(phone.window.size()==QSize(640,360) && phone.window.rect().contains(QRect(phone.cancel->mapTo(&phone.window,QPoint()),phone.cancel->size())),"Cancel is out of reach on a phone held sideways");
    phone.pages->setCurrentIndex(0);phone.window.findChild<QFrame *>("navBar")->show();
    // The smallest phones.
    phone.window.resize(320,568);keepHome("home-small");
    phone.window.findChild<QAbstractButton *>("navSettings")->click();QTest::qWait(250);
    for (auto *s:phone.window.findChildren<QScrollArea *>()) if (s->isVisible()) s->verticalScrollBar()->setValue(s->verticalScrollBar()->maximum());
    keep(&phone.window,"settings-small");back(&phone.window);
    phone.window.findChild<QAbstractButton *>("addComputer")->click();keep(&phone.window,"join-small");back(&phone.window);phone.window.resize(tall);
    QObject::connect(&host,&Link::invitation,&phone.window,[&](const QString &text){phone.join(text);});
    auto cfg=basics();cfg.options.tools=Chat|Clipboard|Files;cfg.audio=true;cfg.keyboardHost=KeyboardHost::Windows;cfg.securityKeys=true;
    cfg.screens[0]={"pattern","Main display",{0,0,1920,1080},{1920,1080}};
    cfg.screens.append({"second","Second display",{1920,0,1920,1080},{1920,1080}});
    host.host(cfg,QHostAddress::LocalHost,0);
    check(until(10000,[]{return shown<Viewer>()!=nullptr;}),"the session did not open");
    auto *viewer=shown<Viewer>();
    auto *bar=viewer->findChild<TouchBar *>();bar->show();
    auto *menu=viewer->findChild<SessionMenu *>();
    QTest::qWait(1500);
    for (const auto &[size,name]:{std::pair(tall,QString("tall")),std::pair(wide,QString("wide"))}) {
        viewer->resize(size);QTest::qWait(200);keep(viewer,"session-"+name);
        menu->open(false);keep(viewer,"menu-"+name);
        menu->findChild<QPushButton *>("sessions")->click();keep(viewer,"options-"+name);menu->back();
        menu->findChild<QPushButton *>("picture")->click();keep(viewer,"picture-"+name);menu->back();
        menu->findChild<QPushButton *>("displays")->click();keep(viewer,"displays-"+name);menu->dismiss();
        if (auto *more=bar->findChild<QAbstractButton *>("touchMore")) {more->click();keep(viewer,"keys-"+name);more->click();}
    }
    viewer->resize(340,568);QTest::qWait(200);menu->open(false);keep(viewer,"menu-small");menu->dismiss();keep(viewer,"session-small");
    viewer->resize(tall);menu->open(false);menu->findChild<QPushButton *>("stats")->click();keep(viewer,"performance");
    menu->open(false);menu->findChild<QPushButton *>("stats")->click();viewer->findChild<QuickKeys *>()->compose();
    keep(viewer->findChild<QDialog *>("composer"),"write");viewer->findChild<QDialog *>("composer")->reject();
    auto *tools=top<Collaboration>();
    check(until(5000,[&]{return tools->enabled();}),"no session tools");
    tools->resize(tall);tools->present();tools->resize(tall);
    for (const auto &[text,mine]:{std::pair("Can you open the report on your side?",false),std::pair("Yes, one moment. I will send it as a file too.",true)}) tools->findChild<ChatView *>()->add(text,mine);
    keep(tools,"tools");
    ui::setDarkMode(true);
    keep(tools,"tools-dark");tools->hide();
    phone.window.resize(tall);phone.window.show();QTest::qWait(100);
    // Off while a session is on, which is when nobody sees it.
    for (QWidget *w=phone.window.findChild<ComputerCard *>();w;w=w->parentWidget()) w->setEnabled(true);
    phone.window.findChild<QFrame *>("navBar")->setEnabled(true);keepHome("home-dark");
    for (const auto &[tab,name]:{std::pair("openTeams","teams-dark"),std::pair("navSettings","settings-dark")}) {phone.window.findChild<QAbstractButton *>(tab)->setEnabled(true);phone.window.findChild<QAbstractButton *>(tab)->click();keep(&phone.window,name);}
    host.stop();
}
int rewrite(const QString &from,const QString &to) {
    QFile in(from),out(to);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly)) return 2;
    const auto all=in.readAll();
    for (const auto &u:avcUnits(all)) {
        const auto h=readAvcHeader(u.data);
        out.write("\0\0\0\1",4);
        if (h.valid) out.write(h.prompt);else out.write(u.data.data(),u.data.size());
    }
    return 0;
}
}
// The digits that a computer shows lead to it, and a slip is noticed before anything is dialed.
void codes() {
    styleApp();
    qputenv("FLUXDESK_PUBLIC_RELAYS","0");
    Screen phone;
    auto *field=phone.field;
    const auto last=[&]{return phone.problem->text();};
    field->setPlainText("48210937");check(field->toPlainText()=="4821 0937","the digits are not in groups");
    phone.window.join(field->toPlainText());check(last()=="Check the code" && phone.go->isEnabled(),"half a code was used");
    field->setPlainText("4821 0937 5515");phone.window.join(field->toPlainText());check(last()=="Check the code","a slip in a code went unnoticed");
    // A computer on this network that shows a code.
    CodeDesk desk(RelayAccess::Disabled);
    Link host(pattern(),{},[](const Display &,Input){});
    bool asked=false;
    QObject::connect(&host,&Link::invitation,&desk,&CodeDesk::offer);
    QObject::connect(&host,&Link::pending,&host,[&]{asked=true;});
    Config offer;offer.mode=Mode::Weave;offer.fps=30;offer.screens.append({"one","One",{0,0,640,480},{640,480}});
    host.host(offer,QHostAddress::LocalHost,0);
    QTest::qWait(2500);
    phone.window.join(Code::grouped(desk.code()));
    check(until(25000,[&]{return asked;}),"the code did not lead to the computer");
    back(&phone.window);
    check(until(8000,[&]{return phone.go->isEnabled();}),"the page stayed busy");
    host.stop();
}
// A computer whose address someone types lets them in with its password, and is among the saved ones afterwards.
void address() {
    styleApp();
    qputenv("FLUXDESK_PUBLIC_RELAYS","0");
    const auto seed=Saved::seed(Saved::Identity::LocalHost,true),key=Saved::publicKey(seed);
    QTcpServer free;check(free.listen(QHostAddress::LocalHost),"no port");const auto port=free.serverPort();free.close();
    Link host(pattern(),{},[](const Display &,Input){});
    QByteArray came,allowed;
    QObject::connect(&host,&Link::returning,&host,[&](QByteArray who){came=who;auto cfg=basics();cfg.relays=RelayAccess::Disabled;host.acceptSaved(cfg);});
    host.openSaved(Saved::port(key),seed,{},RelayAccess::Disabled);
    Reception door;door.setPlace(QHostAddress::LocalHost,port);
    door.admit=[&](const Saved::Device &d){allowed=d.key;host.allowSaved(d.key);return true;};
    Reception::House house;house.local=key;house.rules.password=Pake::record("olive-train-49 moon");
    door.update(house);

    Screen phone;
    const auto place="127.0.0.1:"+QString::number(port);
    // The sheet that asks. One that is on its way out does not count.
    const auto sheet=[&]{auto *s=Sheet::shown(&phone.window);return s && s->findChild<QLineEdit *>("addressPassword")?s:nullptr;};
    const auto ask=[&]{phone.join(place);check(until(8000,[&]{return sheet()!=nullptr;}),"nobody asked for the password");};
    ask();back(&phone.window);
    check(until(5000,[&]{return phone.go->isEnabled() && !sheet();}) && phone.pages->currentIndex()==0 && !shown<Viewer>(),"Back did not give up");
    const auto type=[&](const QString &text){
        auto *s=sheet();
        s->findChild<QLineEdit *>("addressPassword")->setText(text);
        check(s->findChild<QCheckBox *>("rememberComputer")->isChecked(),"it forgets computers from the start");
        s->findChild<QPushButton *>("enterAddress")->click();
    };
    ask();type("not this one");
    check(until(8000,[&]{return sheet() && sheet()->findChild<QLabel *>("problem");}),"a wrong password was not asked again");
    type("olive-train-49 moon");
    check(until(20000,[]{return shown<Viewer>()!=nullptr;}),"the password opened no session");
    check(!came.isEmpty() && came==allowed,"someone else came");
    const auto kept=Saved::devices(false);
    check(kept.size()==1 && kept[0].key==key && kept[0].place==place && !kept[0].until,"the computer is not among the saved ones");
    host.stop();
    check(until(10000,[&]{return !shown<Viewer>() && phone.window.isVisible();}),"the session did not end");
    // Nobody answers there now, and it says so.
    door.close();phone.cancel->click();
    check(until(8000,[&]{return phone.go->isEnabled();}),"the page stayed busy");
    phone.join("127.0.0.1:"+QString::number(port));
    check(until(12000,[&]{return phone.state->text().startsWith("Could not connect to");}),"a computer that does not answer was not explained");
}
// What a phone does differently from a computer.
void touch() {
    styleApp();
    qputenv("FLUXDESK_PUBLIC_RELAYS","0");
    Screen phone;
    auto &window=phone.window;
    window.resize(400,800);window.activateWindow();
    check(until(3000,[&]{return window.isActiveWindow();}),"the window is not in front");
    // A frame around a button is for people with a keyboard. Otherwise none stays behind, wherever the focus goes.
    const auto framed=[&]{
        const auto all=window.findChildren<QAbstractButton *>();
        return std::any_of(all.begin(),all.end(),[](auto *b){return b->property("framed").toBool();});
    };
    QString said;
    askText(&window,{"Rename Attic","Only you see this name.","Attic",{},"Save",64,true},[&](const QString &name){said=name;});
    auto *field=window.findChild<QLineEdit *>("askedText");
    check(field && until(2000,[&]{return field->hasFocus();}) && field->selectedText()=="Attic","typing does not replace the name");
    QTest::qWait(300);check(!framed(),"a sheet leaves a frame");
    field->setText("Cellar");
    QTest::mouseClick(window.findChild<QPushButton *>("askedYes"),Qt::LeftButton);
    check(until(3000,[&]{return !Sheet::shown(&window) && !window.findChild<QLineEdit *>("askedText");}) && said=="Cellar","the sheet does not close");
    check(!framed(),"a touch leaves a frame");
    for (int i=0;i<3 && !framed();++i) QTest::keyClick(QApplication::focusWidget()?QApplication::focusWidget():&window,Qt::Key_Tab);
    check(framed(),"nobody sees where the keys are");
    // A notice stays above the bar at the bottom while the window changes, such as after a session.
    toast(&window,"Disconnected");
    auto *notice=window.findChild<QLabel *>("toast");
    const auto above=[&]{return window.height()-notice->geometry().bottom()-1;};
    check(notice && notice->isVisible() && above()==84 && notice->textFormat()==Qt::PlainText,"no notice");
    window.resize(400,700);QTest::qWait(50);
    check(window.height()==700 && above()==84,"the notice does not follow the window");
    // Above the keyboard of a small phone there is the whole field, with the button or what is wrong.
    window.resize(360,568);
    window.findChild<QPushButton *>("startFirst")->click();
    auto *paste=window.findChild<QPushButton *>("pasteInvitation");
    const auto seen=[&](QWidget *w){return w->isVisible() && window.rect().contains(QRect(w->mapTo(&window,QPoint()),w->size()));};
    check(until(2000,[&]{return phone.field->isVisible();}),"no page for a code");
    phone.field->setFocus();window.resize(360,304);
    check(until(1000,[&]{return seen(phone.field) && seen(paste);}),"the keyboard covers the field or its button");
    QTest::keyClick(phone.field,Qt::Key_Return);check(!phone.problem->isVisible(),"Enter joins without a code");
    QTest::keyClicks(phone.field,"123456789012");QTest::qWait(50);check(seen(phone.go),"the keyboard covers the button");
    QTest::keyClick(phone.field,Qt::Key_Return);QTest::qWait(50);
    check(seen(phone.problem) && phone.field->toPlainText()=="1234 5678 9012","Enter does nothing, or nobody sees why");
    phone.field->clear();window.resize(400,700);
    // Android tells of a link that another app opened on a thread of its own.
    QTcpServer silent;check(silent.listen(QHostAddress::LocalHost),"no computer to call");
    const auto link=Invite{QHostAddress("127.0.0.1"),silent.serverPort(),QByteArray(16,char(1)),QByteArray(16,char(2))}.text();
    std::thread([&]{QDesktopServices::openUrl(QUrl(link));}).join();
    check(phone.go->isEnabled(),"another thread works on the window");
    check(until(3000,[&]{return !phone.go->isEnabled();}),"a link does nothing");
    back(&window);
    check(until(8000,[&]{return phone.go->isEnabled();}),"the page stayed busy");
}
// The person with the phone decides, and a report has exactly what the question says.
void statistics() {
    styleApp();
    QTcpServer relay;check(relay.listen(QHostAddress::LocalHost),"no relay");
    QList<QByteArray> got;
    QObject::connect(&relay,&QTcpServer::newConnection,&relay,[&]{
        auto *peer=relay.nextPendingConnection();auto data=std::make_shared<QByteArray>();
        QObject::connect(peer,&QTcpSocket::disconnected,peer,&QObject::deleteLater);
        QObject::connect(peer,&QTcpSocket::readyRead,peer,[&got,peer,data]{
            *data+=peer->readAll();
            const auto head=data->indexOf("\r\n\r\n");
            if (head<0 || !data->endsWith('}')) return;
            got.append(data->mid(head+4));
            peer->write("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");peer->disconnectFromHost();
        });
    });
    const auto service=[&](bool built){
        Stats::Service s;if (built) s.url=QUrl(QString("http://127.0.0.1:%1/report").arg(relay.serverPort()));
        return s;
    };
    const auto question=[](Connect &window){return window.findChild<Sheet *>("statisticsQuestion");};
    {
        // A build without the relay's address says nothing about it.
        Connect window(service(false));window.resize(400,800);window.show();window.activateWindow();
        check(!window.findChild<QCheckBox *>("shareStatistics"),"a build without statistics offers them");
        check(!until(2200,[&]{return question(window)!=nullptr;}),"a build without statistics asks");
    }
    {
        // Closing the question means no.
        Connect window(service(true));window.resize(400,800);window.show();window.activateWindow();
        auto *share=window.findChild<QCheckBox *>("shareStatistics");
        check(share && !share->isChecked() && !Stats::asked(),"statistics do not start off");
        check(until(4000,[&]{return question(window)!=nullptr;}),"nobody asked");
        question(window)->close();
        check(until(3000,[&]{return !question(window);}) && Stats::asked() && !Stats::on() && !share->isChecked(),"closing the question turned it on");
        QTest::qWait(150);check(got.isEmpty(),"something was sent without a yes");
        // The switch in Settings works at any time.
        share->click();
        check(until(4000,[&]{return !got.isEmpty();}) && Stats::on(),"the switch does nothing");
        const auto body=QJsonDocument::fromJson(got.first()).object();
        auto keys=body.keys();keys.sort();
        check(keys==QStringList{"edition","events","processor","system","systemVersion","version"},"a report has something else in it");
        check(body["events"].toArray().contains("first_run") && body["edition"]=="Lite" && body["version"]==FLUX_VERSION,"a report is wrong");
        share->click();check(!Stats::on(),"it cannot be turned off");
    }
    QSettings().remove("statistics");got.clear();
    {
        Connect window(service(true));window.resize(400,800);window.show();window.activateWindow();
        check(until(4000,[&]{return question(window)!=nullptr;}),"nobody asked again");
        question(window)->findChild<QPushButton *>("statisticsYes")->click();
        check(until(4000,[&]{return !got.isEmpty();}) && Stats::on() && window.findChild<QCheckBox *>("shareStatistics")->isChecked(),"a yes was not kept");
        QTest::qWait(200);check(got.size()==1,"one day was reported twice");
    }
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    const auto words=app.arguments();
    if (words.size()==4 && words[1]=="--rewrite") return rewrite(words[2],words[3]);
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("MobileTest"+QString::number(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    int result=0;
    try {
        if (words.contains("--shots")) {if (qEnvironmentVariableIsSet("FLUXDESK_LANGUAGE")) Language::start();styleApp();shots(words.last());}
        else if (words.contains("--video")) video();
        else if (app.platformName()!="offscreen") return 2;
        else if (words.contains("--home")) home();
        else if (words.contains("--return")) comeBack();
        else if (words.contains("--team-return")) teamReturn();
        else if (words.contains("--team")) team();
        else if (words.contains("--statistics")) statistics();
        else if (words.contains("--touch")) touch();
        else if (words.contains("--codes")) codes();
        else if (words.contains("--address")) address();
        else session();
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    // Only what this run made: its own name is in the path.
    if (const auto data=QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);data.contains(app.applicationName())) QDir(data).removeRecursively();
    if (const auto data=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);data.contains(app.applicationName())) QDir(data).removeRecursively();
    return result;
}
