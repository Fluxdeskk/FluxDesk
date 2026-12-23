#include "colorpass.h"
#include "log.h"
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <vector>

namespace flux {
namespace {
constexpr char shaders[]=R"(
cbuffer Values : register(b0) { float white; float3 unused; }
Texture2D<float4> desktop : register(t0);
SamplerState edge : register(s0);
struct Point { float4 at : SV_Position; float2 uv : TEXCOORD0; };
Point vertex(uint id : SV_VertexID) {
    Point p;
    p.uv=float2((id<<1)&2,id&2);
    p.at=float4(p.uv*float2(2,-2)+float2(-1,1),0,1);
    return p;
}
// 1 is the white of ordinary windows.
float3 seen(float2 uv) {return desktop.SampleLevel(edge,uv,0).rgb*80/white;}
float3 encode(float3 c) {
    // As sRGB, so that an ordinary window keeps its exact values.
    return lerp(12.92*c,1.055*pow(max(c,1e-6),1/2.4)-0.055,step(0.0031308,c));
}
float4 tone(Point p) : SV_Target {
    float3 c=max(seen(p.uv),0);
    // Brighter than white keeps its hue and fades to white as it gets
    // brighter. Cutting off each channel would turn orange into yellow.
    const float peak=max(c.r,max(c.g,c.b));
    if (peak>1) c=lerp(c/peak,1,1-1/(1+0.12*(peak-1)));
    return float4(encode(c),1);
}
float3 perceptual(float3 c) {
    // To BT.2020, with white at 203 nits, then PQ.
    const float3x3 wide={0.627404,0.329283,0.043313, 0.069097,0.919540,0.011362, 0.016391,0.088013,0.895595};
    const float3 l=pow(saturate(mul(wide,c)*203/10000),0.1593017578125);
    return pow((0.8359375+18.8515625*l)/(1+18.6875*l),78.84375);
}
static const float3 weights=float3(0.2627,0.6780,0.0593);
float luma(Point p) : SV_Target {
    const float y=dot(perceptual(seen(p.uv)),weights);
    return floor(64.5+876*y)*64/65535;
}
float2 chroma(Point p) : SV_Target {
    // Halfway between two rows and in line with the left of two columns,
    // which is where H.265 expects it.
    float2 size;
    desktop.GetDimensions(size.x,size.y);
    const float2 texel=1/size;
    float3 c=0;
    for (int i=-1;i<=1;++i) c+=perceptual(seen(p.uv+float2((i-0.5)*texel.x,0)))*(i?0.25:0.5);
    const float y=dot(c,weights);
    return floor(512.5+896*float2((c.b-y)/1.8814,(c.r-y)/1.4746))*64/65535;
}
)";
Microsoft::WRL::ComPtr<ID3DBlob> compile(const char *entry,const char *target) {
    Microsoft::WRL::ComPtr<ID3DBlob> code,problems;
    if (const HRESULT hr=D3DCompile(shaders,sizeof(shaders)-1,nullptr,nullptr,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&problems);
        FAILED(hr)) {
        const auto text=problems ? QString::fromLatin1(static_cast<const char *>(problems->GetBufferPointer()),qsizetype(problems->GetBufferSize())) : QString();
        qCWarning(lcCapture).noquote()<<"Could not compile the HDR shader"<<entry<<"for"<<QString::fromLatin1(target)+":"<<Log::systemError(hr)<<text.trimmed();
        return {};
    }
    return code;
}
}
ColorPass::ColorPass(ID3D11Device *d):device(d) {
    device->GetImmediateContext(&context);
    const auto v=compile("vertex","vs_4_0"),tone=compile("tone","ps_4_0"),luma=compile("luma","ps_4_0"),chroma=compile("chroma","ps_4_0");
    if (!v || !tone || !luma || !chroma) return;
    device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vertex);
    device->CreatePixelShader(tone->GetBufferPointer(),tone->GetBufferSize(),nullptr,&pixelTone);
    device->CreatePixelShader(luma->GetBufferPointer(),luma->GetBufferSize(),nullptr,&pixelLuma);
    device->CreatePixelShader(chroma->GetBufferPointer(),chroma->GetBufferSize(),nullptr,&pixelChroma);
    D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;
    device->CreateRasterizerState(&raster,&solid);
    D3D11_BUFFER_DESC values{};values.ByteWidth=16;values.Usage=D3D11_USAGE_DEFAULT;values.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    device->CreateBuffer(&values,nullptr,&constants);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
    if (vertex && solid && constants) device->CreateSamplerState(&sampler,&clamp);
    if (!ready()) qCWarning(lcCapture).noquote()<<"The graphics card did not take the HDR color conversion:"
                                               <<Log::systemError(device->GetDeviceRemovedReason());
}
bool ColorPass::draw(ID3D11Texture2D *from,ID3D11Texture2D *to,DXGI_FORMAT view,ID3D11PixelShader *shader,QSize size,float white) {
    ComPtr<ID3D11ShaderResourceView> input;
    ComPtr<ID3D11RenderTargetView> output;
    D3D11_RENDER_TARGET_VIEW_DESC target{};
    target.Format=view;target.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
    HRESULT hr=S_OK;
    if (!ready() || FAILED(hr=device->CreateShaderResourceView(from,nullptr,&input)) ||
        FAILED(hr=device->CreateRenderTargetView(to,&target,&output))) {
        if (ready()) qCWarning(lcCapture).noquote()<<"Could not convert HDR colors on the graphics card:"<<Log::systemError(hr);
        return false;
    }
    const float values[4]{white,0,0,0};
    context->UpdateSubresource(constants.Get(),0,nullptr,values,0,0);
    const D3D11_VIEWPORT area{0,0,float(size.width()),float(size.height()),0,1};
    context->ClearState();
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex.Get(),nullptr,0);
    context->RSSetState(solid.Get());context->RSSetViewports(1,&area);
    context->PSSetShader(shader,nullptr,0);
    context->PSSetShaderResources(0,1,input.GetAddressOf());
    context->PSSetSamplers(0,1,clamp.GetAddressOf());
    context->PSSetConstantBuffers(0,1,constants.GetAddressOf());
    context->OMSetRenderTargets(1,output.GetAddressOf(),nullptr);
    context->Draw(3,0);
    context->ClearState(); // Nothing keeps the desktop's texture.
    return true;
}
bool ColorPass::ordinary(ID3D11Texture2D *desktop,ID3D11Texture2D *bgra,float white) {
    D3D11_TEXTURE2D_DESC desc{};
    bgra->GetDesc(&desc);
    return draw(desktop,bgra,DXGI_FORMAT_B8G8R8A8_UNORM,pixelTone.Get(),{int(desc.Width),int(desc.Height)},white);
}
bool ColorPass::wide(ID3D11Texture2D *desktop,ID3D11Texture2D *p010,float white) {
    D3D11_TEXTURE2D_DESC desc{};
    p010->GetDesc(&desc);
    const QSize size(int(desc.Width),int(desc.Height));
    return draw(desktop,p010,DXGI_FORMAT_R16_UNORM,pixelLuma.Get(),size,white) &&
           draw(desktop,p010,DXGI_FORMAT_R16G16_UNORM,pixelChroma.Get(),size/2,white);
}

float hdrWhite(const wchar_t *name) {
    UINT32 paths=0,modes=0;
    std::vector<DISPLAYCONFIG_PATH_INFO> path;
    std::vector<DISPLAYCONFIG_MODE_INFO> mode;
    LONG result=ERROR_INSUFFICIENT_BUFFER;
    for (int i=0;i<5 && result==ERROR_INSUFFICIENT_BUFFER;++i) {
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes)!=ERROR_SUCCESS) return 0;
        path.resize(paths);mode.resize(modes);
        result=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,path.data(),&modes,mode.data(),nullptr);
    }
    if (result!=ERROR_SUCCESS) return 0;
    for (UINT32 i=0;i<paths;++i) {
        const auto &p=path[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),p.sourceInfo.adapterId,p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS || wcscmp(source.viewGdiDeviceName,name)) continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
        color.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,sizeof(color),p.targetInfo.adapterId,p.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&color.header)!=ERROR_SUCCESS || !color.advancedColorEnabled) return 0;
        DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
        level.header={DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,sizeof(level),p.targetInfo.adapterId,p.targetInfo.id};
        const bool known=DisplayConfigGetDeviceInfo(&level.header)==ERROR_SUCCESS && level.SDRWhiteLevel>=1000;
        return known ? float(level.SDRWhiteLevel)*0.08f : 80.f;
    }
    return 0;
}
}
