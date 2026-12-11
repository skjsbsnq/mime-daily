/*
 * d3d11.dll exports. warp devices are made on the basic render driver's adapter, the other driver types on the first
 * adapter. warp runs on the gpu's vulkan device, or is the software device of warp.c when there is no gpu. the debug
 * layer is missing, as on a pc without the graphics tools.
 */
#include "d3d11_private.h"

int _fltused = 0x9875;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

static HRESULT default_adapter(D3D_DRIVER_TYPE type, IDXGIAdapter **adapter)
{
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    HRESULT(WINAPI * create)(REFIID, void **) =
        dxgi ? (HRESULT(WINAPI *)(REFIID, void **))(void *)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
    if (!create)
        return E_FAIL;
    IDXGIFactory1 *factory;
    HRESULT hr = create(&IID_IDXGIFactory1, (void **)&factory);
    if (FAILED(hr))
        return hr;
    IDXGIFactory4 *factory4;
    if (type != D3D_DRIVER_TYPE_WARP)
        hr = factory->lpVtbl->EnumAdapters(factory, 0, adapter);
    else if (SUCCEEDED(hr = factory->lpVtbl->QueryInterface(factory, &IID_IDXGIFactory4, (void **)&factory4))) {
        hr = factory4->lpVtbl->EnumWarpAdapter(factory4, &IID_IDXGIAdapter, (void **)adapter);
        factory4->lpVtbl->Release(factory4);
    }
    factory->lpVtbl->Release(factory);
    return hr == DXGI_ERROR_NOT_FOUND ? E_FAIL : hr;
}

/* the basic render driver without a gpu behind it. */
static BOOL software_adapter(IDXGIAdapter *adapter)
{
    IMimeDXGIAdapter *mime = nullptr;
    if (FAILED(adapter->lpVtbl->QueryInterface(adapter, &IID_IMimeDXGIAdapter, (void **)&mime)))
        return FALSE;
    MIME_DXGI_VULKAN v = {};
    mime->lpVtbl->GetVulkan(mime, &v);
    mime->lpVtbl->Release(mime);
    IDXGIAdapter1 *adapter1 = (IDXGIAdapter1 *)adapter;
    DXGI_ADAPTER_DESC1 desc;
    return !v.PhysicalDevice && SUCCEEDED(adapter1->lpVtbl->GetDesc1(adapter1, &desc)) &&
           (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
}

static HRESULT create_device(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                             const D3D_FEATURE_LEVEL *levels, UINT count, BOOL windowed,
                             ID3D11Device **device, D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context)
{
    if (device)
        *device = nullptr;
    if (level)
        *level = 0;
    if (context)
        *context = nullptr;
    if ((adapter && type != D3D_DRIVER_TYPE_UNKNOWN) || (!adapter && type == D3D_DRIVER_TYPE_UNKNOWN)) {
        D3dLog("d3d11: no device, an adapter %p with driver type %u", (void *)adapter, (unsigned)type);
        return E_INVALIDARG;
    }
    if (type == D3D_DRIVER_TYPE_SOFTWARE && !software)
        return E_INVALIDARG;
    if (flags & D3D11_CREATE_DEVICE_DEBUG) {
        D3dLog("d3d11: no device, the debug layer is not installed (flags %x)", flags);
        return DXGI_ERROR_SDK_COMPONENT_MISSING;
    }
    HRESULT hr;
    if (adapter)
        adapter->lpVtbl->AddRef(adapter);
    else if (FAILED(hr = default_adapter(type, &adapter))) {
        D3dLog("d3d11: no device, no adapter, %08lx", (unsigned long)hr);
        return hr;
    }
    if (software_adapter(adapter)) {
        adapter->lpVtbl->Release(adapter);
        if (type != D3D_DRIVER_TYPE_WARP && type != D3D_DRIVER_TYPE_UNKNOWN) {
            D3dLog("d3d11: no device, no gpu");
            return E_FAIL;
        }
        ID3D11Device *warp;
        hr = D3dCreateSoftwareDevice(flags, levels, count, &warp, level);
        if (FAILED(hr))
            return hr;
        if (context)
            warp->lpVtbl->GetImmediateContext(warp, context);
        if (device)
            *device = warp;
        else
            warp->lpVtbl->Release(warp);
        return device ? S_OK : S_FALSE;
    }
    D3dDevice *object;
    ULONGLONG began = GetTickCount64();
    hr = D3dCreateDevice(adapter, flags, levels, count, windowed, &object);
    adapter->lpVtbl->Release(adapter);
    /* each device is a host driver connection, and browsers make several before their first frame. */
    if (GetTickCount64() - began >= 20)
        D3dLog("d3d11: a device took %lu ms", (unsigned long)(GetTickCount64() - began));
    if (FAILED(hr)) {
        D3dLog("d3d11: no device, %08lx, driver type %u, flags %x, %u feature levels from %x", (unsigned long)hr,
               (unsigned)type, flags, count, count ? (unsigned)levels[0] : 0u);
        return hr;
    }
    if (level)
        *level = object->feature_level;
    if (context) {
        object->iface.lpVtbl->GetImmediateContext(&object->iface, context);
    }
    if (device)
        *device = (ID3D11Device *)&object->iface;
    else
        object->iface.lpVtbl->Release(&object->iface);
    return device ? S_OK : S_FALSE;
}

D3D11API HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                                          const D3D_FEATURE_LEVEL *levels, UINT count, UINT sdk,
                                          ID3D11Device **device, D3D_FEATURE_LEVEL *level,
                                          ID3D11DeviceContext **context)
{
    return create_device(adapter, type, software, flags, levels, count, FALSE, device, level, context);
}

D3D11API HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter *adapter, D3D_DRIVER_TYPE type, HMODULE software,
                                                      UINT flags, const D3D_FEATURE_LEVEL *levels, UINT count,
                                                      UINT sdk, const DXGI_SWAP_CHAIN_DESC *desc,
                                                      IDXGISwapChain **swapchain, ID3D11Device **device,
                                                      D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context)
{
    if (swapchain) {
        *swapchain = nullptr;
        if (!desc)
            return E_INVALIDARG;
    }
    ID3D11Device *d = nullptr;
    HRESULT hr = create_device(adapter, type, software, flags, levels, count,
                               swapchain && desc->Windowed && desc->OutputWindow, &d, level, context);
    if (FAILED(hr))
        return hr;
    if (swapchain) {
        IDXGIDevice *dxgi = nullptr;
        IDXGIAdapter *parent = nullptr;
        IDXGIFactory *factory = nullptr;
        /* the software device has no adapter to make window swap chains with. */
        hr = d->lpVtbl->QueryInterface(d, &IID_IDXGIDevice, (void **)&dxgi);
        if (SUCCEEDED(hr))
            hr = dxgi->lpVtbl->GetAdapter(dxgi, &parent);
        if (SUCCEEDED(hr))
            hr = parent->lpVtbl->GetParent(parent, &IID_IDXGIFactory, (void **)&factory);
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC copy = *desc;
            hr = factory->lpVtbl->CreateSwapChain(factory, (IUnknown *)d, &copy, swapchain);
            factory->lpVtbl->Release(factory);
        }
        if (parent)
            parent->lpVtbl->Release(parent);
        if (dxgi)
            dxgi->lpVtbl->Release(dxgi);
        if (FAILED(hr)) {
            if (context && *context) {
                (*context)->lpVtbl->Release(*context);
                *context = nullptr;
            }
            d->lpVtbl->Release(d);
            return hr;
        }
    }
    if (device)
        *device = d;
    else
        d->lpVtbl->Release(d);
    return S_OK;
}

/* direct3d 11 on 12 is not offered. */
D3D11API HRESULT WINAPI D3D11On12CreateDevice(IUnknown *device, UINT flags, const D3D_FEATURE_LEVEL *levels,
                                              UINT count, IUnknown *const *queues, UINT queue_count, UINT node_mask,
                                              ID3D11Device **out, ID3D11DeviceContext **context,
                                              D3D_FEATURE_LEVEL *level)
{
    if (out)
        *out = nullptr;
    if (context)
        *context = nullptr;
    return E_NOTIMPL;
}
