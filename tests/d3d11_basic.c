/* d3d11_basic.c - phase 8b: Direct3D 11 through DXVK. DXGI factory and
 * adapter, a device, a clear and a draw (shaders from tests/d3d11_basic.hlsl)
 * read back through a staging texture, and a flip swapchain on a window:
 * the client size as the buffer size, Present, ResizeBuffers after the
 * window grows.
 *
 * Runs without a display (a headless Vulkan surface under the window).
 * Nothing printed depends on the driver; the output was checked on
 * Windows 11 with its own d3d11.dll.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define COBJMACROS
#define INITGUID
#include "testlib.h"
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include "d3d11_basic_shaders.h"

TESTLIB_CRT

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;

/* the pixel (x, y) of a 2D texture, as 0xRRGGBBAA */
static unsigned pixel(ID3D11Texture2D *tex, UINT x, UINT y)
{
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(tex, &d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) return 0xdeadbeef;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
    D3D11_MAPPED_SUBRESOURCE m;
    unsigned v = 0xdeadbeef;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        const unsigned char *p = (const unsigned char *)m.pData + y * m.RowPitch + x * 4;
        v = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM
            ? (unsigned)p[2] << 24 | (unsigned)p[1] << 16 | (unsigned)p[0] << 8 | p[3]
            : (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
    return v;
}

static void offscreen(void)
{
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = td.Height = 16;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *tex = NULL;
    t_check(SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex)), "CreateTexture2D 16x16 RGBA8 render target", 0);
    ID3D11RenderTargetView *rtv = NULL;
    t_check(SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &rtv)), "CreateRenderTargetView", 0);

    const FLOAT magenta[4] = { 1, 0, 1, 1 };
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, magenta);
    unsigned p = pixel(tex, 3, 3);
    t_check(p == 0xFF00FFFFu, "ClearRenderTargetView magenta, read through a staging texture", p);

    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    t_check(SUCCEEDED(ID3D11Device_CreateVertexShader(dev, vs_code, sizeof vs_code, NULL, &vs)), "CreateVertexShader (vs_4_0)", 0);
    t_check(SUCCEEDED(ID3D11Device_CreatePixelShader(dev, ps_code, sizeof ps_code, NULL, &ps)), "CreatePixelShader (ps_4_0)", 0);
    const FLOAT blue[4] = { 0, 0, 1, 1 };
    D3D11_BUFFER_DESC bd = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init = { blue, 0, 0 };
    ID3D11Buffer *cb = NULL;
    t_check(SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, &init, &cb)), "CreateBuffer: constant buffer", 0);

    D3D11_VIEWPORT vp = { 0, 0, 16, 16, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    unsigned left = pixel(tex, 2, 2), right = pixel(tex, 12, 13);
    t_check(left == 0x0000FFFFu && right == 0x00FF00FFu, "Draw: blue from the constant buffer left, green right", left);

    ID3D11DeviceContext_ClearState(ctx);
    ID3D11Buffer_Release(cb);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(tex);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
}

/* clear the swapchain's back buffer and present it */
static HRESULT frame(IDXGISwapChain *sc, const FLOAT color[4], UINT *w, UINT *h)
{
    ID3D11Texture2D *bb = NULL;
    HRESULT hr = IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
    if (FAILED(hr)) return hr;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    *w = d.Width;
    *h = d.Height;
    ID3D11RenderTargetView *rtv = NULL;
    hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &rtv);
    if (SUCCEEDED(hr)) {
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, color);
        ID3D11RenderTargetView_Release(rtv);
        hr = IDXGISwapChain_Present(sc, 0, 0);
    }
    ID3D11Texture2D_Release(bb);
    return hr;
}

static void window(IDXGIFactory1 *factory)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"WbD3d";
    RegisterClassW(&wc);
    RECT rc = { 0, 0, 200, 150 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    int fw = rc.right - rc.left - 200, fh = rc.bottom - rc.top - 150;
    HWND hwnd = CreateWindowExW(0, L"WbD3d", L"d3d11", WS_OVERLAPPEDWINDOW, 100, 100, 200 + fw, 150 + fh,
                                NULL, NULL, wc.hInstance, NULL);
    t_check(hwnd != NULL, "CreateWindowExW 200x150 client", GetLastError());

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;        /* Width, Height 0: the client size */
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain *sc = NULL;
    t_check(SUCCEEDED(IDXGIFactory1_CreateSwapChain(factory, (IUnknown *)dev, &sd, &sc)) && sc,
            "CreateSwapChain: flip discard, 2 buffers (window not shown yet)", 0);
    ShowWindow(hwnd, SW_SHOW);
    pump();
    DXGI_SWAP_CHAIN_DESC got;
    IDXGISwapChain_GetDesc(sc, &got);
    t_check(got.BufferDesc.Width == 200 && got.BufferDesc.Height == 150 && got.OutputWindow == hwnd,
            "GetDesc: the client size, the window", got.BufferDesc.Width);

    UINT w = 0, h = 0;
    const FLOAT red[4] = { 1, 0, 0, 1 }, yellow[4] = { 1, 1, 0, 1 };
    HRESULT hr = frame(sc, red, &w, &h);
    t_check(hr == S_OK && w == 200 && h == 150, "GetBuffer 200x150, clear, Present", (unsigned long long)(unsigned)hr);
    t_check(frame(sc, red, &w, &h) == S_OK, "a second Present", 0);

    SetWindowPos(hwnd, NULL, 0, 0, 300 + fw, 200 + fh, SWP_NOMOVE | SWP_NOZORDER);
    pump();
    hr = IDXGISwapChain_ResizeBuffers(sc, 0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
    t_check(hr == S_OK, "ResizeBuffers(0, 0): the new client size", (unsigned long long)(unsigned)hr);
    hr = frame(sc, yellow, &w, &h);
    t_check(hr == S_OK && w == 300 && h == 200, "GetBuffer 300x200, Present", w);

    IDXGISwapChain_Release(sc);
    DestroyWindow(hwnd);
}

void start(void)
{
    IDXGIFactory1 *factory = NULL;
    t_check(SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)) && factory, "CreateDXGIFactory1", 0);
    IDXGIAdapter1 *adapter = NULL;
    t_check(factory && SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter)), "EnumAdapters1(0)", 0);
    DXGI_ADAPTER_DESC1 ad;
    t_check(adapter && SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &ad)) && ad.Description[0] && ad.VendorId,
            "GetDesc1: a description and a vendor", 0);

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 }, got = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, levels, 2,
                                   D3D11_SDK_VERSION, &dev, &got, &ctx);
    t_check(hr == S_OK && dev && ctx, "D3D11CreateDevice on the adapter", (unsigned long long)(unsigned)hr);
    t_check(got >= D3D_FEATURE_LEVEL_11_0, "feature level 11_0 or higher", got);
    if (!dev || !ctx) ExitProcess(1);          /* nothing else can run */
    t_check(ID3D11Device_GetFeatureLevel(dev) == got, "GetFeatureLevel", 0);

    IDXGIDevice *dxgidev = NULL;
    t_check(SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgidev)), "QueryInterface(IDXGIDevice)", 0);
    if (dxgidev) IDXGIDevice_Release(dxgidev);

    D3D11_FEATURE_DATA_THREADING th;
    t_check(SUCCEEDED(ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_THREADING, &th, sizeof th)),
            "CheckFeatureSupport(THREADING)", 0);
    UINT fmt = 0;
    t_check(SUCCEEDED(ID3D11Device_CheckFormatSupport(dev, DXGI_FORMAT_B8G8R8A8_UNORM, &fmt)) &&
            (fmt & D3D11_FORMAT_SUPPORT_RENDER_TARGET) && (fmt & D3D11_FORMAT_SUPPORT_DISPLAY),
            "CheckFormatSupport(B8G8R8A8): render target, display", fmt);

    offscreen();
    if (factory) window(factory);

    ID3D11DeviceContext_Release(ctx);
    ULONG left = ID3D11Device_Release(dev);
    t_check(left == 0, "Release: the last reference", left);
    if (adapter) IDXGIAdapter1_Release(adapter);
    if (factory) IDXGIFactory1_Release(factory);
    ExitProcess(t_failures ? 1 : 0);
}
