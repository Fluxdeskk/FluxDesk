// The window for people at a computer that someone visits before sign-in.
// With --real also the rest, for real: installs the Windows service with
// throwaway keys, connects to it like a saved device, and removes it again. That
// needs an administrator and a complete folder, such as an extracted package
// with this program in it. It shows a FluxDesk window for a moment and switches
// to another desktop and back, so it is never part of the automatic tests.
// With --address, someone comes in with the permanent password instead, and
// with --workspace PYTHON team/service.py through a Teams workspace on this
// computer. .github/workflows/windows-access.yml runs all three.
#include "collaboration.h"
#include "companion.h"
#include "design.h"
#include "home.h"
#include "privacy.h"
#include "startup.h"
#include "entrance.h"
#include "knock.h"
#include "team.h"
#include "teamunattended.h"
#include "unattended.h"
#include "viewingsession.h"
#include "../packaging/curtain.h"
#include "../packaging/servicelink.h"
#include <tlhelp32.h>
#include <QApplication>
#include <QDir>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLocalServer>
#include <QMimeData>
#include <QNetworkInterface>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <atomic>
#include <stdexcept>
#include <thread>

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
struct Found {DWORD id=0;bool visible=false;};
// The processes of the installed copy, by their first argument.
QList<DWORD> processes(const wchar_t *program) {
    QList<DWORD> list;
    auto all=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    PROCESSENTRY32W entry{sizeof(entry)};
    const auto folder=QDir::toNativeSeparators(qEnvironmentVariable("ProgramFiles")+"/FluxDesk Service/").toLower();
    for (BOOL more=Process32FirstW(all,&entry);more;more=Process32NextW(all,&entry)) {
        if (_wcsicmp(entry.szExeFile,program)) continue;
        auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ProcessID);
        wchar_t path[1024]{};
        DWORD size=1024;
        if (process && QueryFullProcessImageNameW(process,0,path,&size) &&
            QString::fromWCharArray(path).toLower().startsWith(folder)) list.append(entry.th32ProcessID);
        if (process) CloseHandle(process);
    }
    CloseHandle(all);
    return list;
}
QString titleOf(const QList<DWORD> &owners) {
    struct Search {const QList<DWORD> &owners;QString title;} search{owners,{}};
    EnumWindows([](HWND w,LPARAM p)->BOOL {
        auto &s=*reinterpret_cast<Search *>(p);
        DWORD id=0;
        GetWindowThreadProcessId(w,&id);
        wchar_t text[256]{};
        if (s.owners.contains(id) && IsWindowVisible(w) && GetWindowTextW(w,text,256)) s.title=QString::fromWCharArray(text);
        return TRUE;
    },LPARAM(&search));
    return search.title;
}
struct Visit {
    Link link;
    Collaboration tools{&link,false};
    bool live=false,ended=false;
    QString why;
    int frames=0,flags=0;
    QRgb middle=0;
    QImage last;
    Config cfg;
    explicit Visit(const QByteArray &secret,const QByteArray &host) {
        QObject::connect(&link,&Link::started,&tools,[this](const Config &c,bool){live=true;cfg=c;});
        QObject::connect(&link,&Link::finished,&tools,[this](const QString &reason){ended=true;why=reason;});
        QObject::connect(&link,&Link::toolsChanged,&tools,[this](int f){flags=f;});
        QObject::connect(&link,&Link::frame,&tools,[this](int id,const Picture &p){
            const auto image=p.image();
            if (!id) {last=image;middle=image.pixel(image.width()/2,image.height()/2)&0xffffff;++frames;}
            link.presented(id,p.sequence);
        });
        QObject::connect(&tools,&Collaboration::notice,&tools,[](const QString &text){qInfo()<<"Viewer:"<<text;});
        link.openSaved(0,secret,host,RelayAccess::Disabled);
    }
    ~Visit() {link.stop();}
};
int service(const wchar_t *action) {
    const auto line=QString("sc.exe %1 FluxDeskHost >nul").arg(QString::fromWCharArray(action));
    return system(line.toLocal8Bit().constData());
}
// What the cover does with input. Physical keys cannot be pressed by a test, so
// hand them to the same functions that Windows calls.
void coverRules() {
    const auto key=[](DWORD code,DWORD flags){
        KBDLLHOOKSTRUCT k{};k.vkCode=code;k.flags=flags;
        return curtain::keyboard(HC_ACTION,flags&LLKHF_UP?WM_KEYUP:WM_KEYDOWN,LPARAM(&k))!=0;
    };
    const auto mouse=[](WPARAM message,DWORD flags,ULONG_PTR extra=0){
        MSLLHOOKSTRUCT m{};m.flags=flags;m.dwExtraInfo=extra;
        return curtain::mouse(HC_ACTION,message,LPARAM(&m))!=0;
    };
    check(key('A',0) && key('A',LLKHF_UP) && key(VK_LWIN,LLKHF_EXTENDED),"a key here got through");
    check(!key('A',LLKHF_INJECTED) && !key('A',LLKHF_INJECTED|LLKHF_UP),"the viewer cannot type");
    check(mouse(WM_MOUSEMOVE,0) && mouse(WM_LBUTTONDOWN,0) && mouse(WM_MOUSEWHEEL,0),"the mouse here got through");
    check(!mouse(WM_MOUSEMOVE,LLMHF_INJECTED) && !mouse(WM_LBUTTONDOWN,LLMHF_INJECTED),"the viewer cannot click");
    // Windows makes these from a pen. Pens are held back elsewhere.
    check(!mouse(WM_LBUTTONDOWN,0,0xff515700),"the viewer cannot use a pen");
    // Someone held these when the cover came up. Letting go must arrive, once.
    curtain::heldKeys[VK_SHIFT]=curtain::heldKeys[VK_LBUTTON]=true;
    check(key(VK_SHIFT,0) && !key(VK_SHIFT,LLKHF_UP) && key(VK_SHIFT,LLKHF_UP),"a held key stays down");
    check(!mouse(WM_LBUTTONUP,0) && mouse(WM_LBUTTONUP,0),"a held button stays down");
    check(key(VK_ESCAPE,0) && curtain::escape && key(VK_ESCAPE,0) && key(VK_ESCAPE,LLKHF_UP) && !curtain::escape,"Escape is not timed");
    check(!key(VK_ESCAPE,LLKHF_INJECTED) && !curtain::escape,"the viewer can end it with Escape");
}
// How the application and the two covers agree on an end. This process plays
// the service and both covers, unless a real service is here.
void coverSignals() {
    for (const bool there:{true,false}) {
        auto pipe=CreateNamedPipeW(fluxservice::pipe,PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_REJECT_REMOTE_CLIENTS,1,1024,1024,0,nullptr);
        if (pipe==INVALID_HANDLE_VALUE) {qInfo("A real service is installed. Skipped its part in privacy mode.");return;}
        std::wstring token;
        std::thread service([&]{
            wchar_t text[256]{};
            DWORD size=0;
            ConnectNamedPipe(pipe,nullptr);
            ReadFile(pipe,text,sizeof(text)-2,&size,nullptr);
            if (!wcsncmp(text,L"curtain ",8)) token.assign(text+8,32);
            const auto id=std::to_wstring(GetCurrentProcessId());
            const auto answer=L"ok "+id+L" "+id;
            WriteFile(pipe,answer.data(),DWORD(answer.size()*2),&size,nullptr);
            FlushFileBuffers(pipe);
        });
        std::mutex mutex;
        QList<int> told;
        const auto heard=[&](int e){std::lock_guard lock(mutex);return told.contains(e);};
        auto cover=coverDisplays("Laptop",[&](Cover::Event e){std::lock_guard lock(mutex);told.append(e);});
        service.join();CloseHandle(pipe);
        check(token.size()==32,"the service was asked for something else");
        const auto open=[&](const wchar_t *name){return OpenEventW(EVENT_ALL_ACCESS,FALSE,(L"Local\\FluxDesk.Curtain."+token+name).c_str());};
        const auto set=[](HANDLE event){return WaitForSingleObject(event,0)==WAIT_OBJECT_0;};
        const HANDLE lift=open(L".lift"),lock=open(L".lock"),up=open(L".up"),signIn=open(L".signin"),ended=open(L".ended");
        SetEvent(up);
        until(150,[]{return false;});
        check(!heard(Cover::Up),"on before the sign-in screen is covered too");
        SetEvent(signIn);
        check(until(3000,[&]{return heard(Cover::Up);}),"not on with both covers up");
        if (there) SetEvent(ended); // Escape, perhaps on the security screen.
        else cover->lock();        // The session ended.
        check(until(3000,[&]{return set(lock) && (!there || heard(Cover::EndedHere));}),"the computer would stay unlocked");
        cover.reset();
        check(!set(lift),"the cover could lift before the computer is locked");
        for (auto event:{lift,lock,up,signIn,ended}) CloseHandle(event);
    }
}
// A visit without a service. The host's end of the pipe is in this process.
void companion(const QString &pictures) {
    QLocalServer door;
    check(door.listen("FluxDesk.Visit.test"+QString::number(QCoreApplication::applicationPid())),"cannot listen");
    auto *socket=new QLocalSocket;
    socket->connectToServer(door.serverName());
    check(until(3000,[&]{return door.hasPendingConnections() && socket->state()==QLocalSocket::ConnectedState;}),"cannot connect");
    Courier host(door.nextPendingConnection());
    QList<std::pair<int,QByteArray>> got;
    QObject::connect(&host,&Courier::received,&host,[&](int kind,const QByteArray &body){got.append({kind,body});});
    auto heard=[&](int kind){return std::any_of(got.begin(),got.end(),[&](const auto &m){return m.first==kind;});};
    Companion window(socket);
    VisitInfo visit;
    visit.key=QByteArray(32,'k');visit.name="Studio laptop";visit.route="Direct";visit.local=true;
    visit.cfg.control=visit.cfg.gamepads=true;visit.cfg.options.tools=Files;
    visit.cfg.screens.append({"one","One",{0,0,320,180},{320,180}});
    const auto copy=VisitInfo::unpack(visit.pack());
    check(copy.name==visit.name && copy.key==visit.key && copy.cfg.control && copy.cfg.options.tools==Files &&
          copy.cfg.screens.size()==1 && copy.cfg.screens[0].bounds==QRect(0,0,320,180),"the visit changed on its way");
    int id=0;
    check(unpackScreen(packScreen(3,visit.cfg.screens[0]),id).id=="one" && id==3 && (unpackScreen({},id),id<0),"screen messages");
    host.send(Courier::Started,visit.pack());
    check(until(3000,[&]{return window.isVisible();}) && window.windowTitle().startsWith("Studio laptop is connected"),"no window");
    host.send(Courier::ExtendedTools);host.send(Courier::ToolsChanged,QByteArray(1,char(Files)));
    host.send(Courier::PadCount,QByteArray(1,char(1)));
    auto *send=window.findChild<QPushButton *>("sendFile"),*viewOnly=window.findChild<QPushButton *>("viewOnly");
    check(until(3000,[&]{return send->isVisible() && viewOnly->isVisible();}),"files are missing");
    if (!pictures.isEmpty()) {until(400,[]{return false;});window.grab().save(pictures+"/companion.png");}
    // Files go through the same window as always, with the rights of whoever
    // runs it, and every message is paid back.
    QTemporaryDir folder;
    for (auto *w:QApplication::topLevelWidgets()) if (auto *tools=qobject_cast<Collaboration *>(w)) tools->setSaveFolder(folder.path());
    Transfer sender;
    sender.enableWindow();sender.advertiseFastFiles();
    QObject::connect(&sender,&Transfer::send,&host,[&](QByteArray data){host.send(Courier::ToolReceived,char(Files)+data);});
    QObject::connect(&host,&Courier::received,&sender,[&](int kind,const QByteArray &body){
        if (kind==Courier::SendTool && body.size()>1 && body[0]==Files && !QByteArrayView("LQTUV").contains(body[1])) sender.receive(body.mid(1));
    });
    QFile file(folder.filePath("source.bin"));
    check(file.open(QIODevice::WriteOnly) && file.write(QByteArray(500000,'q'))==500000,"cannot write");
    file.close();
    QDir(folder.path()).mkdir("in");
    for (auto *w:QApplication::topLevelWidgets()) if (auto *tools=qobject_cast<Collaboration *>(w)) tools->setSaveFolder(folder.filePath("in"));
    check(sender.offer(file.fileName()) && until(10000,[&]{return QFileInfo(folder.filePath("in/source.bin")).size()==500000;}),"a file did not arrive");
    check(until(3000,[&]{return heard(Courier::ToolConsumed);}),"no credit for a message");
    viewOnly->click();
    check(until(3000,[&]{return heard(Courier::ViewOnly);}),"cannot take control away");
    host.send(Courier::ControlRevoked);
    check(until(3000,[&]{return !viewOnly->isVisible();}),"still says it has control");
    window.close();
    check(until(3000,[&]{return heard(Courier::Stop);}) && window.isVisible(),"closing the window did not ask to end the visit");
    // A damaged message must not be believed.
    QLocalSocket odd;
    odd.connectToServer(door.serverName());
    check(until(3000,[&]{return door.hasPendingConnections();}),"cannot connect again");
    Courier strict(door.nextPendingConnection());
    bool closed=false;
    QObject::connect(&strict,&Courier::closed,&strict,[&]{closed=true;});
    odd.write(QByteArray(5,char(0xff)));
    check(until(3000,[&]{return closed;}),"an endless message was accepted");
}
// The cover for privacy mode. Darkens the displays for about four seconds.
void cover() {
    const auto screen=displays().first();
    auto source=capture(screen,0,{});
    const auto light=[&]{
        // The latest picture of what a viewer would see, on average and in
        // the middle of the white window.
        QImage last;
        until(500,[&]{if (source->acquire(5)) {last=source->pixels().copy();source->release();}return false;});
        if (last.isNull()) return std::pair{-1.,-1};
        const auto image=last.scaled(16,9,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
        double sum=0;
        for (int y=0;y<9;++y) for (int x=0;x<16;++x) sum+=qGray(image.pixel(x,y));
        return std::pair{sum/144,qGray(last.pixel(600,400))};
    };
    // Something to see that changes, so that every capture has to deliver.
    auto paint=[&](bool on){
        static HWND window=nullptr;
        if (on) {
            window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"STATIC",L"",WS_POPUP|WS_VISIBLE|SS_WHITERECT,
                                   screen.bounds.x()+200,screen.bounds.y()+200,900,500,nullptr,nullptr,nullptr,nullptr);
            ::UpdateWindow(window);
        } else DestroyWindow(window);
    };
    struct Sheets {QList<RECT> areas;int above=0;bool bar=false;};
    const auto sheets=[]{
        Sheets found;
        EnumWindows([](HWND w,LPARAM p)->BOOL {
            auto &s=*reinterpret_cast<Sheets *>(p);
            wchar_t name[64]{};
            GetClassNameW(w,name,64);
            if (!IsWindowVisible(w)) return TRUE;
            if (!wcscmp(name,L"FluxDeskCurtain")) {RECT r;GetWindowRect(w,&r);s.areas.append(r);}
            else if (s.areas.isEmpty()) ++s.above;
            return TRUE;
        },LPARAM(&found));
        return found;
    };
    std::mutex mutex;
    QList<int> told;
    const auto tell=[&](Cover::Event e){std::lock_guard lock(mutex);told.append(e);};
    const auto heard=[&](int e){std::lock_guard lock(mutex);return told.contains(e);};
    paint(true);
    const auto before=light();
    QElapsedTimer clock;clock.start();
    auto up=coverDisplays("Service test",tell);
    check(until(6000,[&]{return heard(Cover::Up) || heard(Cover::Failed);}) && heard(Cover::Up),"no cover");
    qInfo()<<"Cover up after"<<clock.elapsed()<<"ms";
    const auto seen=sheets();
    until(700,[]{return false;});
    paint(false);paint(true);
    const auto during=light();
    qInfo()<<"Covered. Sheets"<<seen.areas.size()<<"windows above"<<seen.above<<"captured light"<<before<<during;
    // Input from afar still works, and lands in the window behind.
    POINT was{},is{},middle{screen.bounds.x()+600,screen.bounds.y()+400};
    GetCursorPos(&was);
    INPUT move{};move.type=INPUT_MOUSE;move.mi.dwFlags=MOUSEEVENTF_MOVE;move.mi.dx=9;move.mi.dy=6;
    SendInput(1,&move,sizeof(move));
    until(200,[]{return false;});
    GetCursorPos(&is);
    wchar_t behind[64]{};
    GetClassNameW(WindowFromPoint(middle),behind,64);
    qInfo()<<"Injected motion"<<is.x-was.x<<is.y-was.y<<"window under the cover"<<QString::fromWCharArray(behind);
    until(1500,[]{return false;});
    up.reset();
    const bool gone=until(3000,[&]{return sheets().areas.isEmpty();});
    paint(false);
    qInfo()<<"Lifted"<<gone<<"told"<<told;
    check(seen.areas.size()==displays().size() && !seen.above,"something is above the cover");
    check(qAbs(during.first-before.first)<12 && before.second==255 && during.second==255,"the viewer would see the cover");
    check(is.x!=was.x && wcscmp(behind,L"FluxDeskCurtain"),"input from afar does not get through");
    check(gone && !heard(Cover::Failed),"the cover stayed");
}
void run() {
    QByteArray route;
    for (const auto &net:QNetworkInterface::allInterfaces()) for (const auto &entry:net.addressEntries())
        if (route.isEmpty() && net.flags().testFlag(QNetworkInterface::IsUp) && !net.flags().testFlag(QNetworkInterface::IsLoopBack) &&
            entry.ip().protocol()==QAbstractSocket::IPv4Protocol && entry.ip().isPrivateUse()) {
            route.resize(4);qToBigEndian(entry.ip().toIPv4Address(),route.data());
        }
    check(!route.isEmpty(),"needs a private network");
    const auto key=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),key);
    route.resize(6);qToBigEndian(Saved::port(key),route.data()+4);
    const auto host=key+route;
    Saved::Device device;
    device.key=Saved::publicKey(secret);device.name="Service test";device.local=device.control=device.files=device.gamepads=device.privacy=true;
    device.displays=QStringList("any");
    check(Saved::save(device,true),"cannot save the device");
    const Unattended::Settings settings{Mode::Weave,30,80,0,RelayAccess::Disabled};
    check(!Unattended::status().running,"a service is already installed");
    QElapsedTimer clock;clock.start();
    const auto done=Unattended::setUp(settings,{device});
    const auto remove=qScopeGuard([]{
        qInfo()<<"Removed"<<int(Unattended::turnOff())<<"left"<<QDir(qEnvironmentVariable("ProgramFiles")+"/FluxDesk Service").exists()
               <<"service"<<service(L"query")<<"processes"<<processes(L"FluxDesk.exe").size();
    });
    qInfo()<<"Set up"<<int(done)<<"in"<<clock.elapsed()<<"ms";
    check(done==Unattended::Outcome::Done,"set up failed");
    auto now=Unattended::status();
    check(now.running && now.ours && now.current && now.devices==QList<QByteArray>{device.key},"wrong status");
    const auto connectNow=[&](int ms){
        // The listener needs a moment after it starts. A viewer tries again.
        QElapsedTimer wait;wait.start();
        for (;;) {
            auto visit=std::make_unique<Visit>(secret,host);
            if (until(8000,[&]{return visit->frames>0 || visit->ended;}) && !visit->ended) return visit;
            if (wait.elapsed()>ms) {qWarning()<<visit->live<<visit->ended<<visit->why;throw std::runtime_error("cannot connect");}
            until(400,[]{return false;});
        }
    };
    if (qApp->arguments().contains("--cover")) return cover();
    clock.restart();
    auto visit=connectNow(20000);
    qInfo()<<"Connected after"<<clock.elapsed()<<"ms, displays"<<visit->cfg.screens.size()<<"control"<<visit->cfg.control
           <<"Ctrl+Alt+Del"<<visit->cfg.securityKeys;
    check(visit->cfg.control && visit->cfg.securityKeys,"control is missing");
    check(until(15000,[&]{return (visit->flags&~int(Clipboard))==Files;}),"no companion for files");
    const auto seen=until(5000,[]{return titleOf(processes(L"FluxDesk.exe")).startsWith("Service test is connected");});
    qInfo()<<"Companion window"<<seen<<"after"<<clock.elapsed()<<"ms";
    check(seen,"nobody here sees the visit");
    // Files arrive with the rights of the person here, in their own folder.
    const auto target=QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).filePath("FluxDesk/fluxdesk-service-test.txt");
    QTemporaryDir folder;
    QFile file(folder.filePath("fluxdesk-service-test.txt"));
    check(!QFile::exists(target) && file.open(QIODevice::WriteOnly) && file.write(QByteArray(300000,'x')+"end")>0,"cannot prepare a file");
    file.close();
    const auto clean=qScopeGuard([&]{QFile::remove(target);});
    QMimeData dropped;
    dropped.setUrls({QUrl::fromLocalFile(file.fileName())});
    QWidget area;
    visit->tools.attachDropTarget(&area);
    QDragEnterEvent enter(QPoint(1,1),Qt::CopyAction,&dropped,Qt::LeftButton,Qt::NoModifier);
    QCoreApplication::sendEvent(&area,&enter);
    QDropEvent drop(QPointF(1,1),Qt::CopyAction,&dropped,Qt::LeftButton,Qt::NoModifier);
    QCoreApplication::sendEvent(&area,&drop);
    if (!until(15000,[&]{return QFileInfo(target).size()==300003;})) {
        const auto picture=QDir::temp().filePath("fluxdesk-service-test.png");
        qWarning()<<"See"<<picture<<visit->last.copy().save(picture)<<visit->ended<<visit->why;
        throw std::runtime_error("the file did not arrive");
    }
    qInfo()<<"File arrived"<<target;
    // Input from the system works, and goes exactly where it should.
    POINT was{},is{};
    GetCursorPos(&was);
    visit->link.input(0,Input::moveBy({7,5}));
    // Windows may speed up the pointer.
    const bool moved=until(3000,[&]{GetCursorPos(&is);return is.x>was.x+2 && is.y>was.y+1;});
    visit->link.input(0,Input::moveBy({-7,-5}));
    qInfo()<<"Pointer moved"<<moved<<is.x-was.x<<is.y-was.y;
    // Privacy mode, with a second cover that waits on the sign-in screen. If
    // the visit ended now, Windows would lock.
    {
        int dark=-1;
        QObject here;
        QObject::connect(&visit->link,&Link::privacyChanged,&here,[&](bool on){dark=on;});
        const auto off=qScopeGuard([&]{visit->link.setPrivacy(false);until(5000,[&]{return dark!=1;});});
        clock.restart();
        visit->link.setPrivacy(true);
        const bool on=until(8000,[&]{return dark==1;});
        const auto took=clock.elapsed();
        const auto helpers=processes(L"FluxService.exe").size();
        const int before=visit->frames;
        visit->link.input(0,Input::moveBy({5,5}));visit->link.input(0,Input::moveBy({-5,-5}));
        until(1200,[]{return false;});
        visit->link.setPrivacy(false);
        const bool lifted=until(5000,[&]{return dark==0;}) && until(3000,[]{return processes(L"FluxService.exe").size()==1;});
        qInfo()<<"Privacy mode on after"<<took<<"ms with"<<helpers-1<<"covers, pictures meanwhile"<<visit->frames-before<<"lifted"<<lifted;
        check(on && helpers==3 && lifted && !visit->ended,"privacy mode failed");
    }
    // Another desktop, like the one for signing in.
    const auto home=OpenInputDesktop(0,FALSE,GENERIC_ALL);
    const auto other=CreateDesktopW(L"FluxDeskTest",nullptr,nullptr,0,GENERIC_ALL,nullptr);
    check(home && other,"cannot create a desktop");
    DWORD thread=0;
    std::atomic_bool shown{false};
    std::thread painter([&]{
        SetThreadDesktop(other);thread=GetCurrentThreadId();
        WNDCLASSW type{};type.lpszClassName=L"FluxDesktopTest";type.hInstance=GetModuleHandleW(nullptr);
        type.hbrBackground=CreateSolidBrush(RGB(24,64,140));type.lpfnWndProc=&DefWindowProcW;
        RegisterClassW(&type);
        auto window=CreateWindowExW(WS_EX_TOPMOST,type.lpszClassName,L"",WS_POPUP|WS_VISIBLE,0,0,GetSystemMetrics(SM_CXSCREEN),
                                    GetSystemMetrics(SM_CYSCREEN),nullptr,nullptr,type.hInstance,nullptr);
        ::UpdateWindow(window);shown=true;
        MSG m;
        while (GetMessageW(&m,nullptr,0,0)>0) DispatchMessageW(&m);
        DestroyWindow(window);
    });
    bool followed=false,returned=false;
    const int before=visit->frames;
    {
        const auto back=qScopeGuard([&]{
            SwitchDesktop(home);PostThreadMessageW(thread,WM_QUIT,0,0);painter.join();CloseDesktop(other);CloseDesktop(home);
        });
        until(3000,[&]{return shown.load();});
        clock.restart();
        SwitchDesktop(other);
        followed=until(6000,[&]{return qAbs(qBlue(visit->middle)-140)<6 && qAbs(qRed(visit->middle)-24)<6;});
        qInfo()<<"Followed to another desktop"<<followed<<clock.elapsed()<<"ms"<<QColor(visit->middle)<<visit->frames;
        clock.restart();
        SwitchDesktop(home);
        returned=until(6000,[&]{return qAbs(qBlue(visit->middle)-140)>6 || qAbs(qRed(visit->middle)-24)>6;});
        qInfo()<<"And back"<<returned<<clock.elapsed()<<"ms"<<visit->why<<visit->frames-before;
    }
    check(moved && followed && returned && !visit->ended,"the visit did not follow Windows");
    // The screen behind Ctrl+Alt+Del is on the desktop of the sign-in screen.
    // Open it from afar, see it, and close it again with the viewer's keyboard.
    for (int round=qApp->arguments().contains("--secure")?qMax(1,qEnvironmentVariableIntValue("FLUX_ROUNDS")):0;round>0;--round) {
        const auto reduced=[&]{return visit->last.scaled(32,18,Qt::IgnoreAspectRatio,Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);};
        const auto differs=[](const QImage &a,const QImage &b){
            int sum=0;
            for (int y=0;y<18;++y) for (int x=0;x<32;++x) sum+=qAbs(qGray(a.pixel(x,y))-qGray(b.pixel(x,y)));
            return sum/576.;
        };
        const auto ordinary=reduced();
        const auto active=[]{
            auto input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
            if (!input) return false; // Not ours to open, so it is the protected one.
            CloseDesktop(input);
            return true;
        };
        clock.restart();
        visit->link.input(0,{Action::WindowsSecurity});
        const bool opened=until(6000,[&]{return !active();});
        const auto took=clock.elapsed();
        const int before=visit->frames;
        until(6000,[&]{return differs(ordinary,reduced())>5;});
        const auto seen=clock.elapsed();
        const auto secure=reduced();
        const auto pictures=visit->frames-before;
        for (int i=0;i<5 && !active();++i) {
            visit->link.input(0,{Action::KeyDown,0,0,Qt::Key_Escape});visit->link.input(0,{Action::KeyUp,0,0,Qt::Key_Escape});
            until(1500,active);
        }
        const bool closed=active();
        until(1500,[&]{return false;});
        qInfo()<<"Windows security screen"<<opened<<"after"<<took<<"ms, seen after"<<seen<<"ms, pictures"<<pictures<<"difference"<<differs(ordinary,secure)
               <<"closed from afar"<<closed<<"difference"<<differs(ordinary,reduced())<<visit->why;
        HKEY policy=nullptr;
        DWORD value=0,size=sizeof(value);
        const bool left=RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",0,KEY_QUERY_VALUE,&policy)==ERROR_SUCCESS &&
            RegQueryValueExW(policy,L"SoftwareSASGeneration",nullptr,nullptr,reinterpret_cast<BYTE *>(&value),&size)==ERROR_SUCCESS;
        if (policy) RegCloseKey(policy);
        check(opened && pictures>0 && differs(ordinary,secure)>5 && closed && !visit->ended,"the protected desktop is out of reach");
        check(!left,"the policy for Ctrl+Alt+Del stayed changed");
        if (round>1) until(4500,[]{return false;}); // The host ignores faster requests.
    }
    if (qApp->arguments().contains("--quick")) return;
    // A restart of the computer looks like this to a viewer.
    service(L"stop");
    check(until(8000,[&]{return visit->ended;}) && visit->link.parting()==Link::Parting::Returning,"no word of coming back");
    until(1500,[&]{return processes(L"FluxDesk.exe").isEmpty();});
    check(processes(L"FluxDesk.exe").isEmpty(),"a process stayed behind");
    visit.reset();
    service(L"start");
    clock.restart();
    visit=connectNow(20000);
    qInfo()<<"Back after"<<clock.elapsed()<<"ms";
    // So does a crash, except that nobody says goodbye.
    for (const auto id:processes(L"FluxDesk.exe")) if (auto process=OpenProcess(PROCESS_TERMINATE,FALSE,id)) {TerminateProcess(process,9);CloseHandle(process);}
    clock.restart();
    check(until(20000,[&]{return visit->ended;}) && visit->link.parting()==Link::Parting::Lost,"a crash was not noticed");
    qInfo()<<"Crash noticed after"<<clock.elapsed()<<"ms";
    visit.reset();
    visit=connectNow(25000);
    qInfo()<<"Back after"<<clock.elapsed()<<"ms";
    visit->link.stop();
    until(1500,[]{return false;});
    // The same with the ordinary window of a viewer. It has to wait, connect
    // and put its window back by itself.
    {
        auto contact=Saved::fromHost(Saved::hostInfo(key,true,{QHostAddress(qFromBigEndian<quint32>(route.constData()))}));
        contact.name="Restarting PC";
        check(Saved::save(contact,false),"cannot save the computer");
        Home home;home.show();
        const auto window=[]()->Viewer * {
            for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<Viewer *>(w);v && v->isVisible()) return v;
            return nullptr;
        };
        until(300,[]{return false;});
        for (auto *b:home.findChildren<QPushButton *>("soft")) if (b->property("latest").toBool()) {b->click();break;}
        check(until(15000,[&]{return window();}),"the viewer did not connect");
        const QRect place(140,120,900,560);
        window()->setGeometry(place);
        until(1000,[]{return false;});
        for (const bool crash:{false,true}) {
            if (crash) {for (const auto id:processes(L"FluxDesk.exe")) if (auto process=OpenProcess(PROCESS_TERMINATE,FALSE,id)) {TerminateProcess(process,9);CloseHandle(process);}}
            else service(L"stop");
            check(until(25000,[&]{return !window();}),"the viewer did not notice");
            QString shown;
            for (auto *l:home.findChildren<QLabel *>()) if (l->isVisible() && l->text().startsWith("Reconnecting")) shown=l->text();
            check(shown=="Reconnecting to Restarting PC" && home.isVisible(),"nothing says that it waits");
            if (!crash) {until(3000,[]{return false;});service(L"start");}
            clock.restart();
            check(until(30000,[&]{return window();}),"the viewer did not come back");
            qInfo()<<(crash?"After a crash":"After a restart")<<"the window was back in"<<clock.elapsed()<<"ms at"<<window()->geometry();
            check(window()->geometry()==place && home.isHidden(),"the window is not where it was");
            until(21000,[&]{return !window();}); // Long enough not to count as a failure.
            check(window(),"the session did not last");
        }
        window()->close();
        until(1500,[&]{return !window();});
    }
    visit=connectNow(10000);
    // Someone here can end it from the window, and take the access away.
    check(until(15000,[&]{return titleOf(processes(L"FluxDesk.exe")).startsWith("Service test");}),"no window the second time");
    const auto window=FindWindowW(nullptr,reinterpret_cast<const wchar_t *>(titleOf(processes(L"FluxDesk.exe")).utf16()));
    PostMessageW(window,WM_CLOSE,0,0);
    check(until(8000,[&]{return visit->ended;}) && visit->link.parting()==Link::Parting::Ended,"closing the window did not end the visit");
    visit.reset();
    visit=connectNow(10000);
    visit->link.stop();visit.reset();
    check(Unattended::revoke(device.key) && Unattended::status().devices.isEmpty(),"cannot take access away");
    until(3000,[&]{return processes(L"FluxDesk.exe").isEmpty();});
    check(processes(L"FluxDesk.exe").isEmpty(),"still listening for nobody");
    Visit refused(secret,host);
    check(until(60000,[&]{return refused.ended;}) && !refused.live,"a revoked device connected");
    qInfo()<<"Revoked device was refused."<<refused.why;
}
// What removes the service again, however the check ends.
auto removal() {
    return qScopeGuard([]{
        qInfo()<<"Removed"<<int(Unattended::turnOff())<<"left"<<QDir(qEnvironmentVariable("ProgramFiles")+"/FluxDesk Service").exists();
        Entrance::save({});TeamUnattended::forget();
    });
}
const Unattended::Settings plain{Mode::Weave,30,80,0,RelayAccess::Disabled};
void byAddress() {
    check(!Unattended::status().running,"a service is already installed");
    const auto right=QStringLiteral("olive-train-49 moon"),next=QStringLiteral("another-lamp 77 sky");
    Entrance::Settings rules;rules.password=Pake::record(right);rules.gamepads=false;
    check(Entrance::save(rules),"cannot save the password");
    check(Unattended::setUp(plain,{})==Unattended::Outcome::Done,"set up failed");
    const auto remove=removal();
    auto now=Unattended::status();
    check(now.running && now.ours && now.current && now.devices.isEmpty() && now.entrance==Unattended::mark(Entrance::settings()) && now.serving() && !Startup::accessDiffers(),"wrong status");
    Knock knock;
    bool answered=false;std::optional<Knock::Problem> problem;std::optional<Saved::Device> got;
    QObject::connect(&knock,&Knock::answered,&knock,[&]{answered=true;});
    QObject::connect(&knock,&Knock::failed,&knock,[&](Knock::Problem p){problem=p;});
    QObject::connect(&knock,&Knock::admitted,&knock,[&](Saved::Device d){got=d;});
    const auto ask=[&]{answered=false;problem.reset();knock.start(*Places::typed("127.0.0.1"));until(8000,[&]{return answered || problem;});return answered;};
    const auto enter=[&](const QString &password,bool remember){got.reset();problem.reset();knock.enter(password,remember);until(12000,[&]{return got || problem;});return got.has_value();};
    check(until(30000,[&]{return ask() && knock.wantsPassword();}),"the service does not ask for the password");
    check(knock.is(Saved::publicKey(Saved::seed(Saved::Identity::LocalHost))),"it is another computer");
    check(!enter("not this one",true) && problem==Knock::Problem::Wrong && Unattended::status().devices.isEmpty(),"a wrong password");
    check(enter(right,false) && got->until>0,"the right password");
    now=Unattended::status();
    check(now.devices.size()==1 && Unattended::guests().size()==1 && Unattended::guests()[0].byItself && Unattended::guests()[0].until,"who came in is not in the list");
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),got->key);
    auto visit=std::make_unique<Visit>(secret,got->key+got->routes);
    check(until(20000,[&]{return visit->frames>0;}) && visit->cfg.control && visit->cfg.securityKeys,"no picture or no control");
    check(until(15000,[&]{return (visit->flags&~int(Clipboard))==Files;}),"no companion for files");
    check(until(5000,[]{return titleOf(processes(L"FluxDesk.exe")).contains("is connected");}),"nobody here sees the visit");
    check(ask() && knock.busy(),"someone else is not told that it is in use");
    qInfo()<<"Password visit with"<<visit->cfg.screens.size()<<"display(s)";
    // It restarts during the visit. Whoever is not remembered may come back for a while.
    service(L"stop");
    check(until(25000,[&]{return visit->ended;}) && visit->link.parting()!=Link::Parting::Ended,"the visit did not notice the restart");
    visit.reset();service(L"start");
    const auto back=until(40000,[&]{
        visit=std::make_unique<Visit>(secret,got->key+got->routes);
        return until(8000,[&]{return visit->frames>0 || visit->ended;}) && !visit->ended;
    });
    check(back,"the visit did not come back after a restart");
    const auto left=Unattended::guests();
    check(left.size()==1 && left[0].until>QDateTime::currentSecsSinceEpoch()+3600,"a visit has an end");
    // Someone with the old password must not stay, and nobody needs an administrator for that.
    rules.password=Pake::record(next);
    check(Entrance::save(rules) && Unattended::shut() && until(10000,[&]{return visit->ended;}),"the visit goes on with the old password");
    now=Unattended::status();
    check(now.devices.isEmpty() && now.entrance.isEmpty() && Unattended::guests().isEmpty(),"something of the old password is left");
    check(now.running && now.lessened && Startup::accessDiffers(),"nothing asks for an administrator again");
    until(3000,[&]{return processes(L"FluxDesk.exe").isEmpty();});
    check(!ask() || !knock.wantsPassword(),"it still asks for the old password");
    check(Unattended::setUp(plain,{})==Unattended::Outcome::Done && until(30000,[&]{return ask() && knock.wantsPassword();}),"the new password was not taken");
    check(!Unattended::status().lessened && !Startup::accessDiffers(),"it still asks for an administrator");
    check(!enter(right,true) && enter(next,true) && !got->until && Unattended::guests().size()==1 && !Unattended::guests()[0].until,"the new password");
    qInfo()<<"By address: password, visit, restart, another password passed";
}
void byWorkspace(const QString &python,const QString &program) {
    check(!Unattended::status().running,"a service is already installed");
    QTemporaryDir folder;
    QProcess server;
    const QStringList run{"-B",program,"--db",folder.filePath("workspace.sqlite")};
    server.start(python,run+QStringList{"--init","Studio","--owner","Sam"});
    check(server.waitForFinished(30000) && !server.exitCode(),"a workspace");
    const auto master=server.readAllStandardOutput().trimmed();
    server.start(python,run+QStringList{"--port","0"});
    check(server.waitForReadyRead(30000),"the workspace starts");
    const auto close=qScopeGuard([&]{server.kill();server.waitForFinished(5000);});
    const QUrl url("http://127.0.0.1:"+QString::fromUtf8(server.readLine()).trimmed().section(':',-1));
    QObject keep;
    const auto call=[](Team &team,const QString &action,const QJsonObject &body={}) {
        QJsonObject result;bool ready=false;
        team.call(action,body,&team,[&](QJsonObject data,QString error){result=data;ready=true;if (!error.isEmpty()) qWarning()<<action<<error;});
        until(10000,[&]{return ready;});
        return result;
    };
    const auto sign=[&](Team &team,const QByteArray &key) {
        team.signIn(url,key,[](QJsonObject,QString){});
        check(until(10000,[&]{return team.signedIn();}),"signed in");
    };
    Team owner(&keep),desk(&keep),elsewhere(&keep);
    sign(owner,master);
    const auto key=call(owner,"issue",{{"name","Hana"},{"role","member"},{"team","Desk"},{"days",30}})["key"].toString().toLatin1();
    auto rules=owner.rules();rules["allow"]=511;rules["lan"]=true;
    call(owner,"policy",rules);call(owner,"unattended-policy",{{"enabled",true},{"mfa",false}});
    sign(desk,key);
    UnattendedConsent list;
    list.name="Hana PC";list.own=list.control=list.files=list.clipboard=true;list.owner=call(desk,"directory")["me"].toInt();
    TeamUnattended consent(&desk);
    bool told=false;
    QObject::connect(&consent,&TeamUnattended::enrolled,&keep,[&](bool on){told|=on;});
    consent.allow(list,{});
    check(until(10000,[&]{return told;}),"this computer has no key of its own");
    const auto place=TeamUnattended::enrollment()->place;
    desk.signOut(); // Nobody is signed in to the workspace here from now on.
    check(Unattended::setUp(plain,{})==Unattended::Outcome::Done,"set up failed");
    const auto remove=removal();
    const auto now=Unattended::status();
    check(now.answersTeam() && now.team==TeamUnattended::mark() && now.devices.isEmpty(),"wrong status");
    sign(elsewhere,key);
    QJsonObject row;
    check(until(30000,[&]{
        until(500,[]{return false;});
        const auto found=call(elsewhere,"directory")["features"].toObject()["unattended"].toObject()["computers"].toArray();
        row=found.isEmpty()?QJsonObject():found[0].toObject();
        return row["online"].toBool();
    }),"the service does not answer the workspace");
    QString invitation,trouble;
    TeamUnattended::visit(&elsewhere,row["id"].toInt(),true,{},&keep,[&](QString link,QString error){invitation=link;trouble=error;});
    until(30000,[&]{return !invitation.isEmpty() || !trouble.isEmpty();});
    if (invitation.isEmpty()) {qWarning()<<trouble;throw std::runtime_error("it lets nobody in");}
    Link link;
    int frames=0;bool control=false,ended=false;
    QObject::connect(&link,&Link::started,&link,[&](const Config &c,bool){control=c.control;});
    QObject::connect(&link,&Link::finished,&link,[&](const QString &why){ended=true;qInfo()<<"Team visit ended"<<why;});
    QObject::connect(&link,&Link::frame,&link,[&](int id,const Picture &p){++frames;link.presented(id,p.sequence);});
    link.joinWithOptions(invitation,RelayAccess::Disabled);
    check(until(20000,[&]{return frames>0 || ended;}) && !ended && control,"no picture or no control");
    check(until(15000,[]{return titleOf(processes(L"FluxDesk.exe")).contains("is connected");}),"nobody here sees the visit");
    // Turned off here, it ends at once.
    check(Unattended::leaveTeam() && until(10000,[&]{return ended;}) && !Unattended::status().answersTeam(),"the visit goes on after it was turned off");
    qInfo()<<"Through a workspace: own key, visit, turned off passed"<<place.size();
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QCoreApplication::setOrganizationName("FluxDesk Tests");
    QCoreApplication::setApplicationName("Service");
    QSettings().clear();
    QSslSocket::setActiveBackend("openssl");
    int code=0;
    const auto args=app.arguments();
    const auto at=args.indexOf("--pictures");
    if (at>0) styleApp();
    try {
        if (args.contains("--real")) run();
        else if (args.contains("--address")) byAddress();
        else if (const auto by=args.indexOf("--workspace");by>0) byWorkspace(args.value(by+1),args.value(by+2));
        else {coverRules();coverSignals();companion(at>0?args.value(at+1):QString());}
        if (at>0) {
            for (const bool allowed:{false,true}) {
                Saved::Device device;
                device.key=Saved::publicKey(QByteArray(32,'d'));device.name="Studio laptop";device.control=true;device.displays=QStringList("any");
                if (allowed) check(Saved::save(device,true),"cannot save the device");
                QTimer::singleShot(600,&app,[&]{
                    if (auto *w=QApplication::activeModalWidget()) {
                        w->grab().save(args.value(at+1)+(allowed?"/startup-ready.png":"/startup.png"));w->close();
                    }
                });
                Startup::settings(nullptr,true,{},[](bool){});
            }
        }
        qInfo("Service checks passed.");
    } catch (const std::exception &e) {qCritical("%s",e.what());code=1;}
    QSettings().clear();
    return code;
}
