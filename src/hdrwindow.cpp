#include "hdrwindow.h"
#include "colorpass.h"
#include "log.h"
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <QWidget>
#include <QtGlobal>
extern "C" {
#include <libavutil/frame.h>
}

using Microsoft::WRL::ComPtr;
namespace flux {
namespace {
constexpr char shaders[]=R"(
cbuffer Values : register(b0) { float gain; float3 unused; }
Texture2D<float> planeY : register(t0);
Texture2D<float2> planeC : register(t1);
SamplerState edge : register(s0);
struct Point { float4 at : SV_Position; float2 uv : TEXCOORD0; };
Point vertex(uint id : SV_VertexID) {
    Point p;
    p.uv=float2((id<<1)&2,id&2);
    p.at=float4(p.uv*float2(2,-2)+float2(-1,1),0,1);
    return p;
}
float4 pixel(Point p) : SV_Target {
    float2 size;
    planeC.GetDimensions(size.x,size.y);
    const float y=(planeY.Sample(edge,p.uv)*65535/64-64)/876;
    const float2 c=(planeC.Sample(edge,p.uv+float2(0.25/size.x,0))*65535/64-512)/896;
    float3 v=saturate(float3(y+1.4746*c.y,y-0.164553*c.x-0.571353*c.y,y+1.8814*c.x));
    // Ordinary white arrives at 203 nits. Show it as bright as this display
    // shows its own windows, and everything else in proportion.
    if (gain!=1) {
        const float3 e=pow(v,1/78.84375);
        const float3 l=pow(saturate(pow(max(e-0.8359375,0)/(18.8515625-18.6875*e),1/0.1593017578125)*gain),0.1593017578125);
        v=pow((0.8359375+18.8515625*l)/(1+18.6875*l),78.84375);
    }
    return float4(v,1);
}
)";
LRESULT CALLBACK through(HWND window,UINT message,WPARAM w,LPARAM l) {
    if (message==WM_NCHITTEST) return HTTRANSPARENT;
    if (message==WM_ERASEBKGND) return 1;
    return DefWindowProcW(window,message,w,l);
}
// Each problem once, as a window that fails is tried again every two seconds.
void problem(const QString &why) {
    static QString last;
    if (why==last) return;
    last=why;
    qCWarning(lcVideo).noquote()<<"HDR video is shown in ordinary color:"<<why+".";
}
bool display(HWND window,MONITORINFOEXW &info) {
    info.cbSize=sizeof(info);
    return GetMonitorInfoW(MonitorFromWindow(GetAncestor(window,GA_ROOT),MONITOR_DEFAULTTONEAREST),&info);
}
}
struct HdrWindow::Impl {
    HWND window=nullptr;
    std::wstring monitor;
    float white=0;
    ULONGLONG checked=0;
    QSize size,source;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain3> chain;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11SamplerState> edge;
    ComPtr<ID3D11Buffer> values;
    ComPtr<ID3D11Texture2D> plane[2];
    ComPtr<ID3D11ShaderResourceView> view[2];
    std::shared_ptr<AVFrame> frame;
    bool ready=false;
    ~Impl() {if (window) DestroyWindow(window);}
    bool open(HWND parent) {
        MONITORINFOEXW info{};
        if (!display(parent,info)) return false;
        monitor=info.szDevice;white=hdrWhite(info.szDevice);checked=GetTickCount64();
        const auto fail=[](const QString &why,HRESULT hr){problem(why+" failed with "+Log::systemError(hr));return false;};
        ComPtr<IDXGIFactory2> factory;
        HRESULT hr=S_OK;
        if (white<=0) return false;
        if (FAILED(hr=CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return fail("CreateDXGIFactory1",hr);
        // The card behind this display, so that nothing is copied twice.
        ComPtr<IDXGIAdapter1> adapter,owner;
        for (UINT i=0;!owner && factory->EnumAdapters1(i,adapter.ReleaseAndGetAddressOf())==S_OK;++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT j=0;adapter->EnumOutputs(j,output.ReleaseAndGetAddressOf())==S_OK;++j) {
                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(output->GetDesc(&desc)) && monitor==desc.DeviceName) owner=adapter;
            }
        }
        if (!owner) {problem("no graphics card lists "+QString::fromStdWString(monitor));return false;}
        if (FAILED(hr=D3D11CreateDevice(owner.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)))
            return fail("D3D11CreateDevice",hr);
        static const ATOM type=[]{
            WNDCLASSW c{};c.lpfnWndProc=&through;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"FluxDeskHdr";
            return RegisterClassW(&c);
        }();
        window=type ? CreateWindowExW(WS_EX_NOPARENTNOTIFY,L"FluxDeskHdr",L"",WS_CHILD|WS_CLIPSIBLINGS,0,0,8,8,parent,nullptr,GetModuleHandleW(nullptr),nullptr) : nullptr;
        if (!window) return fail("CreateWindowEx",HRESULT_FROM_WIN32(GetLastError()));
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=desc.Height=8;desc.Format=DXGI_FORMAT_R10G10B10A2_UNORM;desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> first;
        if (FAILED(hr=factory->CreateSwapChainForHwnd(device.Get(),window,&desc,nullptr,nullptr,&first)) || FAILED(hr=first.As(&chain)))
            return fail("CreateSwapChainForHwnd",hr);
        factory->MakeWindowAssociation(window,DXGI_MWA_NO_ALT_ENTER|DXGI_MWA_NO_WINDOW_CHANGES);
        constexpr auto space=DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        UINT support=0;
        if (FAILED(hr=chain->CheckColorSpaceSupport(space,&support)) || !(support&DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ||
            FAILED(hr=chain->SetColorSpace1(space))) return fail("Showing BT.2020 with PQ on "+QString::fromStdWString(monitor),hr);
        ComPtr<IDXGIDevice1> queue;
        if (SUCCEEDED(device.As(&queue))) queue->SetMaximumFrameLatency(1);
        const auto compile=[](const char *entry,const char *target) {
            ComPtr<ID3DBlob> code;
            D3DCompile(shaders,sizeof(shaders)-1,nullptr,nullptr,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,nullptr);
            return code;
        };
        const auto v=compile("vertex","vs_4_0"),p=compile("pixel","ps_4_0");
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;sampler.MaxLOD=D3D11_FLOAT32_MAX;
        sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        D3D11_BUFFER_DESC buffer{};buffer.ByteWidth=16;buffer.Usage=D3D11_USAGE_DEFAULT;buffer.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        ready=v && p && SUCCEEDED(device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vertex)) &&
            SUCCEEDED(device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&pixel)) &&
            SUCCEEDED(device->CreateSamplerState(&sampler,&edge)) && SUCCEEDED(device->CreateBuffer(&buffer,nullptr,&values));
        if (!ready) problem("its shaders could not be made");
        return ready;
    }
    bool upload() {
        const QSize now(frame->width,frame->height);
        for (int i=0;i<2;++i) {
            const int w=i?now.width()/2:now.width(),h=i?now.height()/2:now.height();
            if (source!=now || !plane[i]) {
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width=UINT(w);desc.Height=UINT(h);desc.MipLevels=desc.ArraySize=1;desc.SampleDesc.Count=1;
                desc.Format=i?DXGI_FORMAT_R16G16_UNORM:DXGI_FORMAT_R16_UNORM;
                desc.Usage=D3D11_USAGE_DYNAMIC;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
                if (FAILED(device->CreateTexture2D(&desc,nullptr,plane[i].ReleaseAndGetAddressOf())) ||
                    FAILED(device->CreateShaderResourceView(plane[i].Get(),nullptr,view[i].ReleaseAndGetAddressOf()))) return false;
            }
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(context->Map(plane[i].Get(),0,D3D11_MAP_WRITE_DISCARD,0,&map))) return false;
            const bool packed=frame->format==AV_PIX_FMT_P010;
            for (int y=0;y<h;++y) {
                auto *to=reinterpret_cast<quint16 *>(static_cast<char *>(map.pData)+size_t(y)*map.RowPitch);
                const auto *from=reinterpret_cast<const quint16 *>(frame->data[i]+y*frame->linesize[i]);
                if (packed) memcpy(to,from,size_t(now.width())*2);
                else if (!i) for (int x=0;x<w;++x) to[x]=quint16(from[x]<<6);
                else {
                    const auto *other=reinterpret_cast<const quint16 *>(frame->data[2]+y*frame->linesize[2]);
                    for (int x=0;x<w;++x) {to[2*x]=quint16(from[x]<<6);to[2*x+1]=quint16(other[x]<<6);}
                }
            }
            context->Unmap(plane[i].Get(),0);
        }
        source=now;
        return true;
    }
    bool present() {
        if (!ready || !frame || size.isEmpty()) return ready;
        ComPtr<ID3D11Texture2D> back;
        ComPtr<ID3D11RenderTargetView> target;
        if (FAILED(chain->GetBuffer(0,IID_PPV_ARGS(&back))) || FAILED(device->CreateRenderTargetView(back.Get(),nullptr,&target))) return false;
        const float gain[4]{qAbs(white-203)<2 ? 1 : white/203,0,0,0};
        context->UpdateSubresource(values.Get(),0,nullptr,gain,0,0);
        const D3D11_VIEWPORT area{0,0,float(size.width()),float(size.height()),0,1};
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vertex.Get(),nullptr,0);context->PSSetShader(pixel.Get(),nullptr,0);
        ID3D11ShaderResourceView *inputs[2]{view[0].Get(),view[1].Get()};
        context->PSSetShaderResources(0,2,inputs);context->PSSetSamplers(0,1,edge.GetAddressOf());
        context->PSSetConstantBuffers(0,1,values.GetAddressOf());
        context->RSSetViewports(1,&area);context->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);
        context->Draw(3,0);
        const HRESULT shown=chain->Present(0,0);
        if (FAILED(shown)) problem("Present failed with "+Log::systemError(shown));
        return SUCCEEDED(shown);
    }
};
HdrWindow::HdrWindow(QWidget *canvas):p(std::make_unique<Impl>()) {p->open(HWND(canvas->winId()));}
HdrWindow::~HdrWindow()=default;
bool HdrWindow::possible(const QWidget *canvas) {
    MONITORINFOEXW info{};
    return display(HWND(canvas->window()->winId()),info) && hdrWhite(info.szDevice)>0;
}
bool HdrWindow::show(std::shared_ptr<AVFrame> frame) {
    if (!p->ready) return false;
    if (const auto now=GetTickCount64();now-p->checked>1000) {
        // Moved to another display, or someone turned HDR off here.
        p->checked=now;
        MONITORINFOEXW info{};
        if (!display(p->window,info) || p->monitor!=info.szDevice) return false;
        p->white=hdrWhite(info.szDevice);
        if (p->white<=0) return false;
    }
    p->frame=std::move(frame);
    return p->upload() && p->present();
}
void HdrWindow::place(const QRect &pixels) {
    if (!p->ready) return;
    if (pixels.size()!=p->size && !pixels.isEmpty()) {
        p->context->ClearState();
        const HRESULT sized=p->chain->ResizeBuffers(0,UINT(pixels.width()),UINT(pixels.height()),DXGI_FORMAT_UNKNOWN,0);
        if (FAILED(sized)) problem("ResizeBuffers failed with "+Log::systemError(sized));
        p->ready=SUCCEEDED(sized);
        p->size=pixels.size();
    }
    // Below everything else in this window, such as the menu and the pointer.
    SetWindowPos(p->window,HWND_BOTTOM,pixels.x(),pixels.y(),pixels.width(),pixels.height(),SWP_NOACTIVATE|SWP_SHOWWINDOW);
    if (p->ready && p->frame) p->present();
}
}
