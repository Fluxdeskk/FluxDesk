// Colors of an HDR display on their way to a viewer: the graphics pass, the
// 10-bit encoder, the decoder and the drawing, against exact values. Uses made-up
// pictures on the graphics card of this computer. With --real it captures a
// display that shows HDR right now, and turns HDR off and on there.
#include "colorpass.h"
#include "link.h"
#include "media.h"
#include "viewer.h"
#include <d3d11_1.h>
#include <dxgi1_6.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#if !defined(FLUX_RASTER) && !defined(QT_OPENGL_ES_2)
#define FLUX_DESKTOP_GL
#include <QOpenGLWidget>
#endif
#include <QScopeGuard>
#include <QScreen>
#include <QThread>
#include <cmath>
#include <cstdio>
#include <stdexcept>
extern "C" {
#include <libavutil/pixfmt.h>
}
using namespace flux;
using Microsoft::WRL::ComPtr;
namespace {
bool hdrVideo=false; // The first graphics card here can make it.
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
quint16 half(float value) {
    if (value<=0) return 0;
    int e=0;
    const float m=std::frexp(value,&e);
    return quint16((e+14)<<10|int(std::lround((m*2-1)*1024)));
}
double linear(int v) {const double c=v/255.;return c<=0.04045?c/12.92:std::pow((c+0.055)/1.055,2.4);}
// Patches of 64 pixels. Light is relative to ordinary white.
struct Patch {double r,g,b;QColor shown;};
QList<Patch> patches() {
    QList<Patch> list;
    for (const QColor c:{QColor(255,255,255),QColor(0,0,0),QColor(128,128,128),QColor(20,20,24),QColor(250,250,250),QColor(200,30,30),
                         QColor(30,180,60),QColor(40,60,220),QColor(255,200,0),QColor(0,200,220),QColor(90,90,94),QColor(240,120,10)})
        list.append({linear(c.red()),linear(c.green()),linear(c.blue()),c});
    // Brighter than white. The hue stays.
    const auto bright=[](double r,double g,double b) {
        const double peak=std::max({r,g,b}),fade=1-1/(1+0.12*(peak-1));
        const auto part=[&](double c){const double v=c/peak*(1-fade)+fade;return int(std::lround(255*(v<=0.0031308?12.92*v:1.055*std::pow(v,1/2.4)-0.055)));};
        return QColor(part(r),part(g),part(b));
    };
    for (const auto &c:{std::array{2.5,2.5,2.5},std::array{4.,2.,.4},std::array{0.2,1.4,3.}}) list.append({c[0],c[1],c[2],bright(c[0],c[1],c[2])});
    return list;
}
struct Painted final : Capture {
    static constexpr int side=64,columns=8;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> desktop,flat;
    std::unique_ptr<ColorPass> pass;
    DXGI_ADAPTER_DESC1 card{};
    float nits;
    bool hdr=true;
    explicit Painted(IDXGIAdapter1 *adapter,float white):nits(white) {
        if (adapter) adapter->GetDesc1(&card);
        check(SUCCEEDED(D3D11CreateDevice(adapter,adapter?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                          nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)),"no graphics device");
        const auto list=patches();
        const QSize size(side*columns,side*4);
        std::vector<quint16> pixels(size_t(size.width())*size.height()*4);
        for (int y=0;y<size.height();++y) for (int x=0;x<size.width();++x) {
            const auto &p=list[(y/side*columns+x/side)%list.size()];
            auto *to=pixels.data()+(size_t(y)*size.width()+x)*4;
            to[0]=half(float(p.r*white/80));to[1]=half(float(p.g*white/80));to[2]=half(float(p.b*white/80));to[3]=half(1);
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=UINT(size.width());desc.Height=UINT(size.height());desc.MipLevels=desc.ArraySize=1;desc.SampleDesc.Count=1;
        desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{pixels.data(),UINT(size.width()*8),0};
        check(SUCCEEDED(device->CreateTexture2D(&desc,&data,&desktop)),"no texture");
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
        check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&flat)),"no target");
        pass=std::make_unique<ColorPass>(device.Get());
        check(pass->ready() && pass->ordinary(desktop.Get(),flat.Get(),white),"the graphics pass failed");
    }
    bool acquire(int) override {return true;}
    void release() override {}
    void *texture() override {return flat.Get();}
    quint32 vendor() const override {return card.VendorId;}
    void *deepTexture() override {return hdr?desktop.Get():nullptr;}
    float white() const override {return hdr?nits:0;}
    QImage pixels() override {
        D3D11_TEXTURE2D_DESC desc{};
        flat->GetDesc(&desc);
        desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> copy;
        check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&copy)),"no staging texture");
        context->CopyResource(copy.Get(),flat.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check(SUCCEEDED(context->Map(copy.Get(),0,D3D11_MAP_READ,0,&map)),"cannot read back");
        const auto image=QImage(static_cast<const uchar *>(map.pData),int(desc.Width),int(desc.Height),int(map.RowPitch),QImage::Format_RGB32).copy();
        context->Unmap(copy.Get(),0);
        return image;
    }
};
// How far apart two values look. Next to a strong color, the dark rest of it
// can change by many steps without anyone seeing that.
int apart(int a,int b) {return int(std::lround(qMin<double>(qAbs(a-b),std::abs(linear(a)-linear(b))*400)));}
// The largest difference in the middle of any patch.
int worst(const QImage &image,bool ordinaryOnly=false) {
    const auto list=patches();
    int most=0;
    for (int i=0;i<Painted::columns*4;++i) {
        const auto &p=list[i%list.size()];
        if (ordinaryOnly && std::max({p.r,p.g,p.b})>1.0001) continue;
        const double s=double(image.width())/(Painted::columns*Painted::side);
        const QColor is(image.pixel(int((i%Painted::columns+.5)*Painted::side*s),int((i/Painted::columns+.5)*Painted::side*s)));
        most=qMax(most,qMax(apart(is.red(),p.shown.red()),qMax(apart(is.green(),p.shown.green()),apart(is.blue(),p.shown.blue()))));
    }
    return most;
}
// The viewer's window, on whatever screen it opens.
void drawn(const Picture &picture,QSize size,int allowed,bool ordinaryOnly) {
    if (qApp->platformName()!="windows") return;
    Config view;view.screens.append({"one","One",{{},size},size});view.mode=Mode::Motion;
    auto *window=new Viewer(0,view);
    window->resize(size.width()+40,size.height()+40);window->show();
    until(300,[]{return false;});
    window->receive(picture);
    until(300,[]{return false;});
#ifdef FLUX_DESKTOP_GL
    if (auto *planes=window->findChild<QOpenGLWidget *>()) {
        const int seen=worst(planes->grabFramebuffer(),ordinaryOnly);
        qInfo()<<"Drawn by the viewer, off by"<<seen;
        check(seen<=allowed,"the viewer draws other colors");
    } else qInfo("The viewer uses no OpenGL here.");
#else
    check(worst(picture.image(),ordinaryOnly)<=allowed,"the raster image has other colors");
#endif
    window->close();
}
void colors(IDXGIAdapter1 *adapter) {
    for (const float white:{80.f,240.f}) {
        Painted source(adapter,white);
        const int exact=worst(source.pixels(),true),all=worst(source.pixels());
        check(exact<=1 && all<=2,"ordinary colors of an HDR display are wrong");
        Config cfg;cfg.mode=Mode::Motion;cfg.mbps=80;cfg.fps=60;
        const QSize size(Painted::side*Painted::columns,Painted::side*4);
        Encoder encoder(size,cfg);
        encoder.allowDeep(true);
        Decoder gpu(size),cpu(size,false);
        Picture shown;
        Codec codec{};
        for (quint32 n=1;n<=4;++n) {
            auto packet=encoder.encode(source);
            // The software fallback suppresses repeated identical pictures.
            // Still decode and compare the first one on machines without a GPU.
            if (n>1 && codec==Codec::Weave && packet.codec==Codec::Weave && packet.data.isEmpty()) continue;
            check(!packet.data.isEmpty(),"nothing was encoded");
            packet.sequence=n;codec=packet.codec;
            shown=gpu.decode(packet);
            const auto second=cpu.decode(packet);
            if (codec==Codec::Deep) check(worst(second.image())<=6,"the processor decodes other colors");
        }
        const auto label=encoder.name();
        const int after=worst(shown.image());
        qInfo().noquote()<<QString::fromWCharArray(source.card.Description)<<"white"<<white<<"nits. Ordinary conversion off by"<<exact<<"and"<<all
                         <<"·"<<label<<"·"<<shown.decoder<<"off by"<<after;
        check(after<=(codec==Codec::Deep?6:12),"colors changed on their way");
        if (codec!=Codec::Deep) continue;
        hdrVideo|=adapter!=nullptr;
        drawn(shown,size,6,false);
        // The display leaves HDR, and comes back.
        for (const bool hdr:{false,true}) {
            source.hdr=hdr;
            for (quint32 n=5;n<8;++n) {
                auto packet=encoder.encode(source);packet.sequence=n;
                check(packet.codec==(hdr?Codec::Deep:Codec::AVC420),"the wrong kind of video");
                shown=gpu.decode(packet);
                check(worst(shown.image(),!hdr)<=(hdr?6:8),"colors changed when HDR was switched");
            }
            if (!hdr) drawn(shown,size,8,true);
        }
        // A smaller picture, and a viewer without HDR.
        Encoder less(size/2,cfg);
        less.allowDeep(true);
        auto packet=less.encode(source);
        Decoder reduced(size/2);
        check(packet.codec==Codec::Deep && worst(reduced.decode(packet).image())<=6,"a smaller HDR picture has other colors");
        Encoder plain(size,cfg);
        check(plain.encode(source).codec==Codec::AVC420,"HDR was sent to a viewer that did not ask");
    }
}
// Complete sessions between two links on this computer.
ComPtr<IDXGIAdapter1> sessionCard;
std::unique_ptr<Capture> painted(const Display &,int,Sound) {return std::make_unique<Painted>(sessionCard.Get(),200.f);}
void sessions(bool quic) {
    const QSize size(Painted::side*Painted::columns,Painted::side*4);
    struct Case {Mode mode;bool old,hdr;};
    for (const auto &c:{Case{Mode::Motion,false,true},Case{Mode::Motion,true,false},Case{Mode::Studio,false,false},Case{Mode::Weave,false,false}}) {
        Link host(&painted),viewer;
        QObject here;
        if (c.old) viewer.limitAbilities(~quint32(DeepColor));
        quint32 abilities=0;
        QList<int> codecs;
        QImage last;
        bool ended=false;
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::abilitiesChanged,&here,[&](quint32 a){abilities=a;});
        QObject::connect(&viewer,&Link::finished,&here,[&](QString why){ended=true;if (!why.isEmpty()) qWarning()<<why;});
        QObject::connect(&viewer,&Link::frame,&here,[&](int id,const Picture &p){
            if (codecs.isEmpty() || codecs.last()!=int(p.codec)) codecs.append(int(p.codec));
            last=p.image();viewer.presented(id,p.sequence);
        });
        Config cfg;cfg.mode=c.mode;cfg.fps=30;cfg.mbps=80;
        cfg.screens.append({"one","One",{{},size},size});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        const auto shows=[&](Codec codec,int steps){
            return until(12000,[&]{return !codecs.isEmpty() && codecs.last()==int(codec) && !last.isNull() && worst(last)<=steps;});
        };
        if (c.hdr) {
            check(shows(Codec::Deep,6),"no HDR in a session");
            check((abilities&DeepColor) && codecs==QList<int>{int(Codec::Deep)},"the session began with another kind of video");
            viewer.setDeepColor(false);
            check(shows(Codec::AVC420,8),"HDR did not stop when the viewer turned it off");
            viewer.setDeepColor(true);
            check(shows(Codec::Deep,6),"HDR did not come back");
        } else {
            check(until(12000,[&]{return !last.isNull() && worst(last)<=8;}),"ordinary color is wrong in a session");
            until(400,[]{return false;});
            check(!codecs.contains(int(Codec::Deep)) && !(abilities&DeepColor),"HDR was used without an agreement");
        }
        check(!ended,"the session ended");
        viewer.stop();host.stop();
    }
    qInfo()<<"Sessions with HDR, without it, and with an earlier viewer passed"<<(quic?"over QUIC":"");
}
// The same patches in a window, the way an HDR game or film shows them.
class PatchWindow {
public:
    PatchWindow(const QRect &screen,float white):nits(white) {
        WNDCLASSW type{};type.lpszClassName=L"FluxHdrPatches";type.lpfnWndProc=&DefWindowProcW;type.hInstance=GetModuleHandleW(nullptr);
        RegisterClassW(&type);
        const int w=Painted::side*Painted::columns,h=Painted::side*4;
        window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,type.lpszClassName,L"",WS_POPUP|WS_VISIBLE,
                               screen.x(),screen.y(),w,h,nullptr,nullptr,type.hInstance,nullptr);
        ComPtr<IDXGIFactory2> factory;
        check(window && SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)) &&
              SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(context.As(&clear)),"no device for the window");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=UINT(w);desc.Height=UINT(h);desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        check(SUCCEEDED(factory->CreateSwapChainForHwnd(device.Get(),window,&desc,nullptr,nullptr,&chain)),"no swap chain");
    }
    ~PatchWindow() {DestroyWindow(window);}
    void setWhite(float white) {nits=white;}
    void draw() {
        ComPtr<ID3D11Texture2D> back;
        ComPtr<ID3D11RenderTargetView> target;
        chain->GetBuffer(0,IID_PPV_ARGS(&back));device->CreateRenderTargetView(back.Get(),nullptr,&target);
        const auto list=patches();
        constexpr int side=Painted::side;
        for (int i=0;i<Painted::columns*4;++i) {
            const auto &p=list[i%list.size()];
            const float light[4]{float(p.r*nits/80),float(p.g*nits/80),float(p.b*nits/80),1};
            const D3D11_RECT area{i%Painted::columns*side,i/Painted::columns*side,(i%Painted::columns+1)*side,(i/Painted::columns+1)*side};
            clear->ClearView(target.Get(),light,&area,1);
        }
        // A corner that changes, so that there is always a new picture.
        const float blink[4]{++count%2?.1f:.12f,.1f,.1f,1};
        const D3D11_RECT corner{0,0,8,8};
        clear->ClearView(target.Get(),blink,&corner,1);
        chain->Present(0,0);
    }
private:
    float nits;
    int count=0;
    HWND window=nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11DeviceContext1> clear;
    ComPtr<IDXGISwapChain1> chain;
};
bool setHdr(const QString &name,bool on) {
    UINT32 n=0,m=0;
    GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&n,&m);
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(n);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(m);
    QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&n,paths.data(),&m,modes.data(),nullptr);
    for (UINT32 i=0;i<n;++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),paths[i].sourceInfo.adapterId,paths[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) || QString::fromWCharArray(source.viewGdiDeviceName)!=name) continue;
        DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE state{};
        state.header={DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE,sizeof(state),paths[i].targetInfo.adapterId,paths[i].targetInfo.id};
        state.enableAdvancedColor=on;
        return DisplayConfigSetDeviceInfo(&state.header)==ERROR_SUCCESS;
    }
    return false;
}
// What the display really shows in the middle of each patch, against what it
// should show. In steps of light relative to ordinary white.
double lightError(Capture &source,QPoint origin,double scale) {
    auto *desktop=static_cast<ID3D11Texture2D *>(source.deepTexture());
    check(desktop,"the display left HDR");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    desktop->GetDevice(&device);device->GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC desc{};
    desktop->GetDesc(&desc);
    desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=desc.MiscFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;
    check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&copy)),"no staging texture");
    context->CopyResource(copy.Get(),desktop);
    D3D11_MAPPED_SUBRESOURCE map{};
    check(SUCCEEDED(context->Map(copy.Get(),0,D3D11_MAP_READ,0,&map)),"cannot read back");
    const auto value=[](quint16 h){const int e=h>>10&31;const double v=e?std::ldexp(1024.+(h&1023),e-25):std::ldexp(double(h&1023),-24);return h&0x8000?-v:v;};
    const auto list=patches();
    double most=0;
    for (int i=0;i<Painted::columns*4;++i) {
        const auto &p=list[i%list.size()];
        const int x=origin.x()+int((i%Painted::columns+.5)*Painted::side*scale),y=origin.y()+int((i/Painted::columns+.5)*Painted::side*scale);
        const auto *at=reinterpret_cast<const quint16 *>(static_cast<const char *>(map.pData)+size_t(y)*map.RowPitch)+x*4;
        const double light[3]{value(at[0])*80/source.white(),value(at[1])*80/source.white(),value(at[2])*80/source.white()},want[3]{p.r,p.g,p.b};
        for (int c=0;c<3;++c) most=qMax(most,std::abs(light[c]-want[c])/qMax(1.,std::max({p.r,p.g,p.b})));
    }
    context->Unmap(copy.Get(),0);
    return most;
}
void real() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Display screen;
    for (const auto &d:displays()) if (hdrWhite(d.id.toStdWString().c_str())>0) screen=d;
    check(!screen.id.isEmpty(),"turn on HDR for a display first");
    const float white=hdrWhite(screen.id.toStdWString().c_str());
    auto window=std::make_unique<PatchWindow>(screen.bounds,white);
    auto source=capture(screen,0,{});
    const QSize size(Painted::side*Painted::columns,Painted::side*4);
    const auto next=[&](bool paint=true){
        return until(4000,[&]{if (paint) window->draw();return source->acquire(10);});
    };
    for (int i=0;i<4;++i) check(next(),"no picture of the HDR display");
    const auto exact=worst(source->pixels().copy(0,0,size.width(),size.height()),true);
    const auto light=lightError(*source,{},1);
    qInfo()<<"Captured"<<screen.id<<"white"<<source->white()<<"nits. Light off by"<<light<<"ordinary colors off by"<<exact;
    check(source->white()==white && exact<=1 && light<0.01,"the capture of an HDR display is wrong");
    // The whole display through the encoder and back.
    Config cfg;cfg.mode=Mode::Motion;cfg.mbps=80;cfg.fps=60;
    Encoder encoder(screen.pixels,cfg);
    encoder.allowDeep(true);
    Decoder decoder(screen.pixels);
    Picture shown;
    quint32 number=0;
    const auto video=[&](bool hdr){
        for (int i=0;i<3;++i) {
            check(next(),"no more pictures");
            auto packet=encoder.encode(*source);packet.sequence=++number;
            check(packet.codec==(hdr?Codec::Deep:Codec::AVC420),"the wrong kind of video");
            QElapsedTimer clock;clock.start();
            shown=decoder.decode(packet);
            if (i==2) qInfo().noquote()<<encoder.name()<<"encode"<<packet.encodeUs<<"us decode"<<shown.decodeUs<<"us"<<packet.data.size()<<"bytes";
        }
        const int off=worst(shown.image().copy(0,0,size.width(),size.height()),!hdr);
        check(off<=(hdr?6:8),"the colors of the whole display changed");
        return off;
    };
    qInfo()<<"Video off by"<<video(true);
    // A program turns HDR off and on again during a session.
    source->release();
    for (const bool hdr:{false,true}) {
        QElapsedTimer clock;clock.start();
        check(setHdr(screen.id,hdr),"cannot switch HDR");
        window->setWhite(hdr?white:80);
        check(until(8000,[&]{window->draw();return source->acquire(10) && (source->white()>0)==hdr;}),"the capture did not follow the switch");
        qInfo()<<"HDR"<<(hdr?"on":"off")<<"after"<<clock.elapsed()<<"ms, video off by"<<(hdr?video(true):(video(false),0));
    }
    source->release();
    window.reset();
    // The viewer on that display. Measure the light it puts on the screen.
    Config view;view.screens.append({"one","One",{{},size},size});view.mode=Mode::Motion;
    QImage large;
    Painted made(nullptr,white);
    Encoder again(size,cfg);again.allowDeep(true);
    auto packet=again.encode(made);packet.sequence=1;
    Decoder back(size);
    const auto picture=back.decode(packet);
    check(picture.codec==Codec::Deep,"no HDR video for the viewer");
    auto *viewer=new Viewer(0,view);
    QScreen *target=nullptr;
    until(2000,[&]{
        for (auto *s:QApplication::screens()) if (s->geometry().topLeft()==screen.bounds.topLeft()) target=s;
        return target!=nullptr;
    });
    check(target,"Qt does not know the display");
    viewer->resize(size/target->devicePixelRatio()+QSize(60,60));
    viewer->moveToMonitor(target);viewer->raise();
    until(500,[]{return false;});
    check(viewer->screen()==target,"the viewer opened on another monitor");
    viewer->receive(picture);
    // Its own window inside the viewer, wherever that ended up.
    HWND glass=nullptr;
    EnumChildWindows(HWND(viewer->winId()),[](HWND w,LPARAM to)->BOOL {
        wchar_t name[64]{};
        GetClassNameW(w,name,64);
        if (!wcscmp(name,L"FluxDeskHdr")) *reinterpret_cast<HWND *>(to)=w;
        return TRUE;
    },LPARAM(&glass));
    check(glass,"the viewer has no window for HDR");
    RECT area{};
    GetWindowRect(glass,&area);
    double off=9;
    until(3000,[&]{
        viewer->receive(picture);
        if (source->acquire(20)) {
            off=lightError(*source,{int(area.left)-screen.bounds.x(),int(area.top)-screen.bounds.y()},double(area.right-area.left)/size.width());
            source->release();
        }
        return off<0.06;
    });
    qInfo()<<"The viewer's window shows light off by"<<off<<QRect(QPoint(area.left,area.top),QPoint(area.right-1,area.bottom-1));
    check(off<0.06,"the viewer does not show HDR");
    // Clicks have to reach the widget behind it, and the pointer lies on top.
    const QPoint middle((area.left+area.right)/2,(area.top+area.bottom)/2);
    check(WindowFromPoint({middle.x(),middle.y()})!=glass,"the window for HDR takes the mouse");
    viewer->cursorAt({100,100});
    const auto see=[&]{
        QImage image;
        until(1500,[&]{
            viewer->receive(picture);
            if (source->acquire(10)) {image=source->pixels().copy();source->release();}
            return false;
        });
        check(!image.isNull(),"no picture of the viewer");
        return image;
    };
    const double s=double(area.right-area.left)/size.width();
    const auto place=[&](double x,double y){return QPoint(int(area.left-screen.bounds.x()+x*s),int(area.top-screen.bounds.y()+y*s));};
    auto image=see();
    const auto ground=QColor(0,200,220); // The patch under the pointer.
    check(QColor(image.pixel(place(100,100)+QPoint(3,8))).lightness()<60 && apart(QColor(image.pixel(place(100,100)+QPoint(16,3))).green(),ground.green())<12,
          "the pointer is missing or sits in a box");
    // The menu and the statistics stay in front.
    QKeyEvent menu(QEvent::KeyPress,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier),numbers(QEvent::KeyPress,Qt::Key_S,Qt::ControlModifier|Qt::AltModifier);
    QCoreApplication::sendEvent(viewer,&numbers);QCoreApplication::sendEvent(viewer,&menu);
    const auto with=see();
    int changed=0;
    for (int y=0;y<size.height();y+=4) for (int x=0;x<size.width();x+=4) changed+=image.pixel(place(x,y))!=with.pixel(place(x,y));
    qInfo()<<"Menu and statistics cover"<<changed*100/(size.width()*size.height()/16)<<"percent";
    if (const auto file=qEnvironmentVariable("FLUX_HDR_PICTURE");!file.isEmpty())
        with.copy(QRect(place(0,0)-QPoint(10,50),QSize(int(size.width()*s)+20,int(size.height()*s)+60))).save(file);
    check(changed>100,"the menu is behind the picture");
    // And back on an ordinary display.
    for (auto *s:QApplication::screens()) if (s!=target) {
        viewer->moveToMonitor(s);
#ifdef FLUX_DESKTOP_GL
        until(1500,[&]{viewer->receive(picture);return viewer->findChild<QOpenGLWidget *>()!=nullptr;});
        until(300,[&]{viewer->receive(picture);return false;});
        auto *planes=viewer->findChild<QOpenGLWidget *>();
        check(planes && worst(planes->grabFramebuffer())<=6,"an ordinary display shows other colors");
#else
        until(300,[&]{viewer->receive(picture);return false;});
        check(worst(picture.image())<=6,"the ordinary raster image has other colors");
#endif
        qInfo()<<"Moved to"<<s->name()<<"and shown in ordinary color";
        break;
    }
    viewer->close();
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QCoreApplication::setOrganizationName("FluxDesk Tests");
    QCoreApplication::setApplicationName("Color");
    QSslSocket::setActiveBackend("openssl");
    try {
        if (app.arguments().contains("--real")) {real();qInfo("HDR display passed.");return 0;}
        ComPtr<IDXGIFactory1> factory;
        check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))),"no DXGI");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i=0;factory->EnumAdapters1(i,adapter.ReleaseAndGetAddressOf())==S_OK;++i) {
            DXGI_ADAPTER_DESC1 card{};
            adapter->GetDesc1(&card);
            if (card.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            colors(adapter.Get());
            if (!sessionCard) sessionCard=adapter;
        }
        // Computers without a suitable encoder only have the rest to check.
        if (hdrVideo) sessions(app.arguments().contains("--quic"));
        colors(nullptr); // Without a graphics card.
        qInfo("HDR colors passed.");
    } catch (const std::exception &e) {std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
    return 0;
}
