/* DX11 windowed FIFO: resize and re-show while the native route is active. */
#include <mime/win32/d3d11.h>
#include <mime/win32/winuser.h>

int _fltused;

static void report(const char *s)
{
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &n, nullptr);
}

static void check(BOOL ok, const char *where)
{
    if (!ok) {
        report("REGRESSION FAIL wsi-dx11-fifo: ");
        report(where);
        report("\r\n");
        ExitProcess(1);
    }
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(15000);
    check(FALSE, "lifecycle timed out");
    return 0;
}

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void frames(IDXGISwapChain *sc, ID3D11Device *d, ID3D11DeviceContext *ctx, UINT n, UINT interval)
{
    ID3D11Texture2D *back = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    check(SUCCEEDED(sc->lpVtbl->GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back)) && back, "get buffer");
    check(SUCCEEDED(d->lpVtbl->CreateRenderTargetView(d, (ID3D11Resource *)back, nullptr, &view)) && view, "create RTV");
    back->lpVtbl->Release(back);
    for (UINT i = 0; i < n; i++) {
        FLOAT color[4] = {i & 1 ? 0.25f : 0.75f, 0.25f, 0.5f, 1.0f};
        ctx->lpVtbl->ClearRenderTargetView(ctx, view, color);
        check(SUCCEEDED(sc->lpVtbl->Present(sc, interval, 0)), "present");
        pump();
    }
    view->lpVtbl->Release(view);
}

void mainCRTStartup(void)
{
    check(CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr) != nullptr, "start watchdog");
    SetProcessDPIAware();
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = instance, .lpszClassName = L"MimeDx11Fifo"};
    check(RegisterClassW(&wc) != 0, "register window");
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"Mime DX11 FIFO lifecycle", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                  100, 100, 460, 350, nullptr, nullptr, instance, nullptr);
    check(window != nullptr, "create window");
    DXGI_SWAP_CHAIN_DESC desc = {.BufferDesc = {420, 285, {60, 1}, DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .OutputWindow = window,
        .Windowed = TRUE, .SwapEffect = DXGI_SWAP_EFFECT_DISCARD};
    IDXGISwapChain *sc = nullptr;
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    check(SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &desc, &sc, &device, nullptr, &ctx)) && sc && device && ctx, "create device and chain");
    IDXGIDevice1 *dxgi = nullptr;
    UINT latency = 0;
    check(SUCCEEDED(device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice1, (void **)&dxgi)) && dxgi, "DXGI device");
    check(SUCCEEDED(dxgi->lpVtbl->GetMaximumFrameLatency(dxgi, &latency)) && latency == 3, "default latency");
    dxgi->lpVtbl->Release(dxgi);
    frames(sc, device, ctx, 48, 1);
    for (UINT i = 0; i < 3; i++) {
        UINT w = 450 + i * 31, h = 330 + i * 21;
        check(SetWindowPos(window, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE), "resize HWND");
        pump();
        check(SUCCEEDED(sc->lpVtbl->ResizeBuffers(sc, 3, 0, 0, DXGI_FORMAT_UNKNOWN, 0)), "resize buffers under FIFO");
        frames(sc, device, ctx, 36, 1);
    }
    ShowWindow(window, SW_HIDE);
    pump();
    frames(sc, device, ctx, 12, 1);
    ShowWindow(window, SW_SHOW);
    pump();
    Sleep(50);
    frames(sc, device, ctx, 36, 1);
    frames(sc, device, ctx, 36, 0);
    frames(sc, device, ctx, 36, 1);
    check(device->lpVtbl->GetDeviceRemovedReason(device) == S_OK, "device still present");
    sc->lpVtbl->Release(sc);
    ctx->lpVtbl->ClearState(ctx);
    ctx->lpVtbl->Flush(ctx);
    ctx->lpVtbl->Release(ctx);
    device->lpVtbl->Release(device);
    DestroyWindow(window);
    report("REGRESSION PASS wsi-dx11-fifo resize=3 hide=1 mode_switch=2 latency=3\r\n");
    ExitProcess(0);
}
