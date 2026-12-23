#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <QSize>

namespace flux {
// The desktop of an HDR display, linear and without limits, in a form that can
// be sent. White of ordinary windows always ends up at the same place, however
// bright this display shows it. Use from one thread.
class ColorPass {
public:
    explicit ColorPass(ID3D11Device *device);
    bool ready() const {return clamp && pixelTone && pixelLuma && pixelChroma;}
    // For everyone else: ordinary 8-bit color. `white` is the brightness of
    // ordinary white on this display, in nits.
    bool ordinary(ID3D11Texture2D *desktop,ID3D11Texture2D *bgra,float white);
    // 10 bits, BT.2020 and PQ, in P010. Scales if the sizes differ.
    bool wide(ID3D11Texture2D *desktop,ID3D11Texture2D *p010,float white);
private:
    bool draw(ID3D11Texture2D *from,ID3D11Texture2D *to,DXGI_FORMAT view,ID3D11PixelShader *shader,QSize size,float white);
    template<class T> using ComPtr=Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixelTone,pixelLuma,pixelChroma;
    ComPtr<ID3D11SamplerState> clamp;
    ComPtr<ID3D11RasterizerState> solid;
    ComPtr<ID3D11Buffer> constants;
};
// How bright ordinary white is on a display, in nits, if it shows HDR now.
// Zero if it does not.
float hdrWhite(const wchar_t *gdiName);
}
