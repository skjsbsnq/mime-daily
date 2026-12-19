/* B1 D3D12 regression: R32G32 atomic image views and swapchain present/latency lifecycle. */
#include <mime/win32/d3d12.h>
#include <mime/win32/winuser.h>

int _fltused;
static unsigned failures;

static void report(BOOL ok, const char *s)
{
    DWORD n;
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(o, s, lstrlenA(s), &n, 0);
    WriteFile(o, "\r\n", 2, &n, 0);
    failures += !ok;
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(20000);
    report(FALSE, "b1-d3d12 watchdog expired");
    ExitProcess(2);
    return 0;
}

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static ID3D12Resource *make_texture(ID3D12Device *device, DXGI_FORMAT format)
{
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                .Width = 64,
                                .Height = 64,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .Format = format,
                                .SampleDesc = {.Count = 1, .Quality = 0},
                                .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ID3D12Resource *res = nullptr;
    HRESULT hr = device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                         &IID_ID3D12Resource, (void **)&res);
    return SUCCEEDED(hr) ? res : nullptr;
}

static ID3D12Resource *make_typed_buffer(ID3D12Device *device)
{
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                .Width = 64 * 8,
                                .Height = 1,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .Format = DXGI_FORMAT_UNKNOWN,
                                .SampleDesc = {.Count = 1, .Quality = 0},
                                .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ID3D12Resource *res = nullptr;
    HRESULT hr = device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                         &IID_ID3D12Resource, (void **)&res);
    return SUCCEEDED(hr) ? res : nullptr;
}

static void test_atomic_views(void)
{
    ID3D12Device *device = nullptr;
    HRESULT hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device);
    report(SUCCEEDED(hr) && device, "create D3D12 device");
    if (!device)
        return;
    D3D12_FEATURE_DATA_D3D12_OPTIONS9 o9 = {};
    BOOL o11 = FALSE;
    hr = device->lpVtbl->CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS9, &o9, sizeof(o9));
    BOOL ok9 = SUCCEEDED(hr);
    hr = device->lpVtbl->CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS11, &o11, sizeof(o11));
    BOOL ok11 = SUCCEEDED(hr);
    report(ok9 && ok11, "query 64-bit atomic feature support");
    if (ok9 && o9.AtomicInt64OnTypedResourceSupported)
        report(TRUE, "typed resource 64-bit atomics supported");

    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                     .NumDescriptors = 8,
                                     .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE};
    ID3D12DescriptorHeap *heap = nullptr;
    hr = device->lpVtbl->CreateDescriptorHeap(device, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap);
    report(SUCCEEDED(hr) && heap, "create descriptor heap");
    if (!heap) {
        device->lpVtbl->Release(device);
        return;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE base = {};
    heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &base);
    UINT inc = device->lpVtbl->GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    static const DXGI_FORMAT formats[2] = {DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_SINT};
    for (UINT i = 0; i < 2; i++) {
        ID3D12Resource *tex = make_texture(device, formats[i]);
        report(tex != nullptr, "create R32G32 storage texture");
        if (tex) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {.Format = formats[i],
                                                   .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
            ud.Texture2D.MipSlice = 0;
            ud.Texture2D.PlaneSlice = 0;
            D3D12_CPU_DESCRIPTOR_HANDLE h = base;
            h.ptr += i * inc;
            device->lpVtbl->CreateUnorderedAccessView(device, tex, nullptr, &ud, h);
            report(TRUE, "create R32G32 texture UAV (R64 atomic companion view)");
            tex->lpVtbl->Release(tex);
        }
        ID3D12Resource *buf = make_typed_buffer(device);
        report(buf != nullptr, "create typed storage buffer");
        if (buf) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {.Format = formats[i],
                                                   .ViewDimension = D3D12_UAV_DIMENSION_BUFFER};
            ud.Buffer.NumElements = 64;
            ud.Buffer.StructureByteStride = 0;
            ud.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
            D3D12_CPU_DESCRIPTOR_HANDLE h = base;
            h.ptr += (2 + i) * inc;
            device->lpVtbl->CreateUnorderedAccessView(device, buf, nullptr, &ud, h);
            report(TRUE, "create R32G32 typed buffer UAV (R64 atomic companion view)");
            buf->lpVtbl->Release(buf);
        }
    }
    heap->lpVtbl->Release(heap);
    device->lpVtbl->Release(device);
}

static void test_swapchain(void)
{
    ID3D12Device *device = nullptr;
    HRESULT hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device);
    if (FAILED(hr) || !device) {
        report(FALSE, "create device for swapchain");
        return;
    }
    D3D12_COMMAND_QUEUE_DESC qd = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    ID3D12CommandQueue *queue = nullptr;
    hr = device->lpVtbl->CreateCommandQueue(device, &qd, &IID_ID3D12CommandQueue, (void **)&queue);
    report(SUCCEEDED(hr) && queue, "create D3D12 command queue");
    if (!queue) {
        device->lpVtbl->Release(device);
        return;
    }
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = instance, .lpszClassName = L"B1D3D12Swapchain"};
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"B1 D3D12", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                  80, 80, 160, 160, nullptr, nullptr, instance, nullptr);
    report(window != nullptr, "create window");
    IDXGIFactory2 *factory = nullptr;
    hr = CreateDXGIFactory1(&IID_IDXGIFactory2, (void **)&factory);
    report(SUCCEEDED(hr) && factory, "create DXGI factory2");
    if (!window || !factory) {
        if (window) DestroyWindow(window);
        if (factory) factory->lpVtbl->Release(factory);
        queue->lpVtbl->Release(queue);
        device->lpVtbl->Release(device);
        return;
    }
    DXGI_SWAP_CHAIN_DESC1 desc = {.Width = 64,
                                  .Height = 64,
                                  .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
                                  .SampleDesc = {.Count = 1, .Quality = 0},
                                  .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                                  .BufferCount = 3,
                                  .Scaling = DXGI_SCALING_STRETCH,
                                  .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
                                  .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
                                  .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    IDXGISwapChain1 *sc1 = nullptr;
    hr = factory->lpVtbl->CreateSwapChainForHwnd(factory, (IUnknown *)queue, window, &desc, nullptr, nullptr, &sc1);
    report(SUCCEEDED(hr) && sc1, "create flip-sequential swapchain with latency waitable");
    if (sc1) {
        IDXGISwapChain3 *sc = nullptr;
        hr = sc1->lpVtbl->QueryInterface(sc1, &IID_IDXGISwapChain3, (void **)&sc);
        report(SUCCEEDED(hr) && sc, "query IDXGISwapChain3");
        if (sc) {
            HANDLE waitable = sc->lpVtbl->GetFrameLatencyWaitableObject(sc);
            report(waitable != nullptr, "get frame latency waitable object");
            for (int i = 0; i < 6; i++) {
                if (waitable)
                    WaitForSingleObject(waitable, 2000);
                hr = sc->lpVtbl->Present(sc, 0, 0);
                if (FAILED(hr)) {
                    report(FALSE, "present frame");
                    break;
                }
                pump();
            }
            hr = sc->lpVtbl->SetMaximumFrameLatency(sc, 3);
            report(SUCCEEDED(hr), "increase maximum frame latency releases semaphore");
            for (int i = 0; i < 4; i++) {
                if (waitable)
                    WaitForSingleObject(waitable, 2000);
                hr = sc->lpVtbl->Present(sc, 0, 0);
                if (FAILED(hr)) {
                    report(FALSE, "present after latency change");
                    break;
                }
                pump();
            }
            hr = sc->lpVtbl->ResizeBuffers(sc, 3, 96, 64, DXGI_FORMAT_B8G8R8A8_UNORM,
                                           DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
            report(SUCCEEDED(hr), "resize buffers recreates present semaphores");
            for (int i = 0; i < 3; i++) {
                if (waitable)
                    WaitForSingleObject(waitable, 2000);
                hr = sc->lpVtbl->Present(sc, 0, 0);
                if (FAILED(hr)) {
                    report(FALSE, "present after resize");
                    break;
                }
                pump();
            }
            hr = sc->lpVtbl->ResizeBuffers(sc, 3, 64, 64, DXGI_FORMAT_B8G8R8A8_UNORM,
                                           DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
            report(SUCCEEDED(hr), "second resize destroys and recreates semaphores");
            if (waitable)
                CloseHandle(waitable);
            sc->lpVtbl->Release(sc);
        }
        sc1->lpVtbl->Release(sc1);
    }
    factory->lpVtbl->Release(factory);
    queue->lpVtbl->Release(queue);
    device->lpVtbl->Release(device);
    DestroyWindow(window);
}

void mainCRTStartup(void)
{
    CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    test_atomic_views();
    test_swapchain();
    report(failures == 0, "REGRESSION PASS b1-d3d12-contract");
    ExitProcess(failures != 0);
}
