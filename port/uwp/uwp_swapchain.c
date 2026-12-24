/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): the device and the swap chain.
 *
 * The PC build asks D3D11CreateDeviceAndSwapChain for a swap chain on an
 * HWND. A UWP app has a CoreWindow instead, and its swap chain comes from
 * IDXGIFactory2::CreateSwapChainForCoreWindow, flip model only, made on the
 * window's thread. This stands in for the PC call with the same arguments
 * (d3d8_device.c maps the name to it under OT_UWP). */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include "uwp_host.h"

typedef struct {
    IDXGIFactory2 *factory;
    IUnknown *device;
    DXGI_SWAP_CHAIN_DESC1 desc;
    IDXGISwapChain1 *out;
    HRESULT hr;
} MakeChain;

static void make_chain_on_ui(void *p)
{
    MakeChain *m = (MakeChain *)p;
    m->hr = IDXGIFactory2_CreateSwapChainForCoreWindow(m->factory, m->device,
                (IUnknown *)ot_uwp_host()->core_window, &m->desc, NULL, &m->out);
}

HRESULT WINAPI ot_uwp_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL *levels, UINT n_levels, UINT sdk,
    const DXGI_SWAP_CHAIN_DESC *scd, IDXGISwapChain **out_chain,
    ID3D11Device **out_device, D3D_FEATURE_LEVEL *out_level, ID3D11DeviceContext **out_context)
{
    const OtUwpHost *host = ot_uwp_host();
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    IDXGIDevice *dxgi_dev = NULL;
    IDXGIAdapter *ad = NULL;
    MakeChain m;
    unsigned w = 0, h = 0;
    HRESULT hr;

    if (!host || !host->core_window) return E_FAIL;
    {   /* Test knob: a file named fl10.txt in the data folder asks for the
         * Xbox One's feature level (10_1) on any machine. */
        static const D3D_FEATURE_LEVEL xbox_one[] = { D3D_FEATURE_LEVEL_10_1 };
        WCHAR knob[MAX_PATH + 16];
        _snwprintf(knob, MAX_PATH + 16, L"%ls\\fl10.txt", host->data_dir);
        if (GetFileAttributesW(knob) != INVALID_FILE_ATTRIBUTES) {
            levels = xbox_one;
            n_levels = 1;
            fprintf(stderr, "UWP: fl10.txt found: asking for feature level 10_1\n");
        }
    }
    hr = D3D11CreateDevice(adapter, driver, software, flags, levels, n_levels, sdk,
                           &dev, out_level, &ctx);
    if (FAILED(hr)) return hr;

    memset(&m, 0, sizeof m);
    hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi_dev);
    if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(dxgi_dev, &ad);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&m.factory);
    if (SUCCEEDED(hr)) {
        host->window_size(&w, &h);
        m.device = (IUnknown *)dev;
        m.desc.Width  = scd->BufferDesc.Width  ? scd->BufferDesc.Width  : w;
        m.desc.Height = scd->BufferDesc.Height ? scd->BufferDesc.Height : h;
        m.desc.Format = scd->BufferDesc.Format;
        m.desc.SampleDesc.Count = 1;
        m.desc.BufferUsage = scd->BufferUsage;
        m.desc.BufferCount = scd->BufferCount < 2 ? 2 : scd->BufferCount;
        m.desc.Scaling = DXGI_SCALING_STRETCH;
        /* A CoreWindow takes the flip model only. */
        m.desc.SwapEffect = (scd->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL)
                          ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL : DXGI_SWAP_EFFECT_FLIP_DISCARD;
        m.desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        m.desc.Flags = scd->Flags;
        m.hr = E_FAIL;
        host->run_on_ui(make_chain_on_ui, &m);
        hr = m.hr;
        if (FAILED(hr) && m.desc.Flags) {
            /* the waitable object or tearing refused: a plain flip chain */
            fprintf(stderr, "UWP: swap chain flags 0x%X refused (0x%08lX)\n", m.desc.Flags, (unsigned long)hr);
            hr = E_FAIL;    /* the caller retries with its fallback description */
        }
    }
    if (SUCCEEDED(hr))
        hr = IDXGISwapChain1_QueryInterface(m.out, &IID_IDXGISwapChain, (void **)out_chain);
    if (m.out) IDXGISwapChain1_Release(m.out);
    if (m.factory) IDXGIFactory2_Release(m.factory);
    if (ad) IDXGIAdapter_Release(ad);
    if (dxgi_dev) IDXGIDevice_Release(dxgi_dev);
    if (FAILED(hr)) {
        ID3D11DeviceContext_Release(ctx);
        ID3D11Device_Release(dev);
        return hr;
    }
    fprintf(stderr, "UWP: swap chain %ux%u on the CoreWindow, %u buffers, flags 0x%X\n",
            m.desc.Width, m.desc.Height, m.desc.BufferCount, m.desc.Flags);
    *out_device = dev;
    *out_context = ctx;
    return S_OK;
}
