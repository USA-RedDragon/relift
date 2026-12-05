/* Direct3D 11: device and swap chain, clear, one triangle with a vertex and a pixel shader compiled by d3dcompiler_47, read back into a CPU buffer. */
#define COBJMACROS
#define CINTERFACE
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#define W 64
#define H 64

static const char hlsl[] =
    "struct VO { float4 p : SV_Position; float4 c : COLOR; };\n"
    "VO vs(uint id : SV_VertexID) {\n"
    "  float2 pos[3] = { float2(-0.75, -0.75), float2(0.0, 0.75), float2(0.75, -0.75) };\n"
    "  float4 col[3] = { float4(1,0,0,1), float4(1,0,0,1), float4(1,0,0,1) };\n"
    "  VO o; o.p = float4(pos[id], 0, 1); o.c = col[id]; return o; }\n"
    "float4 ps(VO i) : SV_Target { return i.c; }\n";

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(hlsl, sizeof hlsl - 1, "tri.hlsl", NULL, NULL, entry, target, 0, 0, &code, &err);
    if (FAILED(hr)) {
        printf("D3DCompile %s failed %08lx %s\n", entry, (unsigned long)hr,
               err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        exit(2);
    }
    return code;
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(w, m, wp, lp); }

static unsigned long hash_pixels(const unsigned char *rows, unsigned pitch, unsigned *nonzero)
{
    unsigned long x = 5381;
    *nonzero = 0;
    for (int y = 0; y < H; y++)
        for (int i = 0; i < W * 4; i++) {
            unsigned char b = rows[y * pitch + i];
            x = x * 33 + b;
            if (b)
                (*nonzero)++;
        }
    return x;
}

int main(void)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"relift_d3d11";
    RegisterClassW(&wc);
    HWND win = CreateWindowW(L"relift_d3d11", L"d3d11", WS_OVERLAPPEDWINDOW, 0, 0, W, H, NULL, NULL, wc.hInstance, NULL);

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = W;
    sd.BufferDesc.Height = H;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 1;
    sd.OutputWindow = win;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain *sc = NULL;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl;
#ifdef FORCE_WARP
    HRESULT hr = E_FAIL;
#else
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd,
                                               &sc, &dev, &fl, &ctx);
#endif
    const char *kind = "hardware";
    if (FAILED(hr)) {
        kind = "warp";
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &sc,
                                           &dev, &fl, &ctx);
    }
    if (FAILED(hr)) {
        printf("device failed %08lx\n", (unsigned long)hr);
        return 1;
    }
    fprintf(stderr, "driver %s\n", kind);
    printf("feature level %s\n", fl >= D3D_FEATURE_LEVEL_11_0 ? "11_0+" : "below 11_0");

    ID3D11Texture2D *back = NULL;
    IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
    ID3D11RenderTargetView *rtv = NULL;
    hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)back, NULL, &rtv);
    printf("rtv %s\n", SUCCEEDED(hr) ? "ok" : "failed");

    ID3DBlob *vsb = compile("vs", "vs_5_0"), *psb = compile("ps", "ps_5_0");
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps);
    printf("shaders %s\n", vs && ps ? "ok" : "failed");

    float clear[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    D3D11_VIEWPORT vp = { 0, 0, W, H, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_Draw(ctx, 3, 0);

    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(back, &td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ID3D11Texture2D *stage = NULL;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &stage);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stage, (ID3D11Resource *)back);
    D3D11_MAPPED_SUBRESOURCE map;
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(hr)) {
        printf("map failed %08lx\n", (unsigned long)hr);
        return 1;
    }
    const unsigned char *px = map.pData;
    unsigned nz;
    unsigned long h = hash_pixels(px, map.RowPitch, &nz);
    printf("corner %02x%02x%02x%02x centre %02x%02x%02x%02x\n", px[0], px[1], px[2], px[3],
           px[32 * map.RowPitch + 32 * 4], px[32 * map.RowPitch + 32 * 4 + 1], px[32 * map.RowPitch + 32 * 4 + 2],
           px[32 * map.RowPitch + 32 * 4 + 3]);
    printf("pixels %lu nonzero bytes %u\n", h, nz);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);

    hr = IDXGISwapChain_Present(sc, 0, 0);
    printf("present %s\n", SUCCEEDED(hr) ? "ok" : "failed");

    ID3D11Texture2D_Release(stage);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(back);
    ID3D11VertexShader_Release(vs);
    ID3D11PixelShader_Release(ps);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    IDXGISwapChain_Release(sc);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    DestroyWindow(win);
    return 0;
}
