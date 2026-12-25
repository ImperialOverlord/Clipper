// Overlays in the recorded frame (src/ovshader48.h): a white shape with straight alpha over grey, drawn at several sizes on the GPU the
// old way and the new way, against the exact result. Windows: links d3d11, dxgi, uuid.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <algorithm>
#include <vector>
#include "../src/ovshader48.h"
static const char kOld[] = "struct O{float4 p:SV_Position;float2 t:TEXCOORD;};O vs(uint i:SV_VertexID){O o;float2 t=float2(i&1,i>>1);o.t=t;o.p=float4(t.x*2-1,1-t.y*2,0,1);return o;}Texture2D tx;SamplerState sm;float4 ps(O i):SV_Target{return tx.Sample(sm,i.t);}";
int main() {
    ID3D11Device* d = nullptr; ID3D11DeviceContext* c = nullptr; D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &d, nullptr, &c))) { printf("no device\n"); return 2; }
    auto comp = (pD3DCompile)(void*)GetProcAddress(LoadLibraryW(L"d3dcompiler_47.dll"), "D3DCompile"); ID3DBlob *a = nullptr, *b = nullptr, *e = nullptr, *er = nullptr;
    if (!comp || FAILED(comp(kOld, sizeof kOld - 1, 0, 0, 0, "vs", "vs_4_0", 0, 0, &a, &er)) || FAILED(comp(kOld, sizeof kOld - 1, 0, 0, 0, "ps", "ps_4_0", 0, 0, &b, &er)) || FAILED(comp(kOvPs, sizeof kOvPs - 1, 0, 0, 0, "ov", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &e, &er))) { printf("shader: %s\n", er ? (char*)er->GetBufferPointer() : "?"); return 2; }
    ID3D11VertexShader* vs; ID3D11PixelShader *po, *pn; d->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), 0, &vs); d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), 0, &po); d->CreatePixelShader(e->GetBufferPointer(), e->GetBufferSize(), 0, &pn);
    const int S = 256; std::vector<uint8_t> px(S * S * 4, 0);        // rings and 1 px lines, white; see-through parts black, as PNGs have them
    auto alpha = [&](int x, int y) { const double r = std::hypot(x - 128., y - 128.); return (std::fabs(r - 90) < 12 || std::fabs(r - 40) < 1.2 || x % 32 == 16) ? 1. : 0.; };
    for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) { const uint8_t v = alpha(x, y) > 0 ? 255 : 0; for (int k = 0; k < 4; k++) px[(y * S + x) * 4 + k] = v; }
    D3D11_TEXTURE2D_DESC td{}; td.Width = td.Height = S; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; D3D11_SUBRESOURCE_DATA sd{px.data(), S * 4, 0};
    ID3D11Texture2D* t; d->CreateTexture2D(&td, &sd, &t); ID3D11ShaderResourceView* srv; d->CreateShaderResourceView(t, 0, &srv);
    D3D11_SAMPLER_DESC sm{}; sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sm.MaxLOD = 1e9; sm.ComparisonFunc = D3D11_COMPARISON_NEVER; ID3D11SamplerState* smp; d->CreateSamplerState(&sm, &smp);
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; ID3D11RasterizerState* rs; d->CreateRasterizerState(&rd, &rs);
    D3D11_BLEND_DESC bd{}; auto& rt = bd.RenderTarget[0]; rt.BlendEnable = TRUE; rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD; rt.SrcBlendAlpha = D3D11_BLEND_ZERO; rt.DestBlendAlpha = D3D11_BLEND_ONE; rt.RenderTargetWriteMask = 15; rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    ID3D11BlendState *bo, *bn; rt.SrcBlend = D3D11_BLEND_SRC_ALPHA; d->CreateBlendState(&bd, &bo); rt.SrcBlend = D3D11_BLEND_ONE; d->CreateBlendState(&bd, &bn);
    int fail = 0; const float bg = 128.f / 255;
    for (int w : {256, 400, 187, 96, 64}) {
        td.Width = td.Height = w; td.BindFlags = D3D11_BIND_RENDER_TARGET; ID3D11Texture2D *r, *s; d->CreateTexture2D(&td, 0, &r); ID3D11RenderTargetView* v; d->CreateRenderTargetView(r, 0, &v); D3D11_TEXTURE2D_DESC st = td; st.BindFlags = 0; st.Usage = D3D11_USAGE_STAGING; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d->CreateTexture2D(&st, 0, &s);
        double db[2]; int dark[2];
        for (int k = 0; k < 2; k++) {
            const float cl[4] = {bg, bg, bg, 1}; c->ClearRenderTargetView(v, cl); D3D11_VIEWPORT vp{0, 0, (float)w, (float)w, 0, 1};
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); c->VSSetShader(vs, 0, 0); c->PSSetShader(k ? pn : po, 0, 0); c->PSSetSamplers(0, 1, &smp); c->PSSetShaderResources(0, 1, &srv); c->RSSetState(rs); c->RSSetViewports(1, &vp); c->OMSetRenderTargets(1, &v, 0); c->OMSetBlendState(k ? bn : bo, 0, ~0u); c->Draw(4, 0);
            c->CopyResource(s, r); D3D11_MAPPED_SUBRESOURCE m{}; c->Map(s, 0, D3D11_MAP_READ, 0, &m); double er2 = 0; dark[k] = 0; const double f = (double)S / w;
            for (int y = 0; y < w; y++) for (int x = 0; x < w; x++) {
                double A = 0; const int N = 8; for (int j = 0; j < N; j++) for (int i = 0; i < N; i++) {      // exact: bilinear alpha over the pixel's footprint
                    const double u = (x + (f > 1 ? (i + .5) / N : .5)) * f - .5, z = (y + (f > 1 ? (j + .5) / N : .5)) * f - .5; const int x0 = (int)std::floor(u), y0 = (int)std::floor(z); auto g = [&](int q, int p) { return alpha(std::min(S - 1, std::max(0, q)), std::min(S - 1, std::max(0, p))); };
                    A += (g(x0, y0) * (1 - u + x0) + g(x0 + 1, y0) * (u - x0)) * (1 - z + y0) + (g(x0, y0 + 1) * (1 - u + x0) + g(x0 + 1, y0 + 1) * (u - x0)) * (z - y0); }
                A /= N * N; const int got = ((uint8_t*)m.pData)[y * m.RowPitch + x * 4]; const double want = 255 * A + 128 * (1 - A); er2 += (got - want) * (got - want); dark[k] += got < 126; }
            c->Unmap(s, 0); db[k] = 10 * std::log10(65025 / std::max(1e-3, er2 / (w * w)));
        }
        const bool ok = dark[1] == 0 && db[1] >= db[0] - 0.1 && db[1] > 30; fail += !ok;
        printf("drawn at %3d px: old %.1f dB, %5d pixels darker than anything in the picture | new %.1f dB, %d  %s\n", w, db[0], dark[0], db[1], dark[1], ok ? "ok" : "FAIL");
    }
    printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
