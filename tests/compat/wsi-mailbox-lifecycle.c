/* Liveness/API regression only: no capture and no assertion of physical display. */
#include <mime/win32/d3d11.h>
#include <mime/win32/winuser.h>

int _fltused;
static ID3D11Device *device;
static ID3D11DeviceContext *context;
static unsigned failures;

static void report(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(out, text, lstrlenA(text), &written, 0);
    WriteFile(out, "\r\n", 2, &written, 0);
    failures += !ok;
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(20000);
    report(FALSE, "lifecycle watchdog expired");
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

static BOOL frames(IDXGISwapChain *sc, UINT count, UINT interval)
{
    for (UINT i = 0; i < count; i++) {
        ID3D11Texture2D *back = 0;
        ID3D11RenderTargetView *view = 0;
        HRESULT hr = sc->lpVtbl->GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
        if (FAILED(hr)) return FALSE;
        hr = device->lpVtbl->CreateRenderTargetView(device, (ID3D11Resource *)back, 0, &view);
        back->lpVtbl->Release(back);
        if (FAILED(hr)) return FALSE;
        const FLOAT color[4] = {i & 1 ? 0.2f : 0.7f, 0.25f, 0.4f, 1.0f};
        context->lpVtbl->ClearRenderTargetView(context, view, color);
        view->lpVtbl->Release(view);
        hr = sc->lpVtbl->Present(sc, interval, 0);
        if (FAILED(hr)) return FALSE;
        pump();
    }
    return TRUE;
}

void mainCRTStartup(void)
{
    CreateThread(0, 0, watchdog, 0, 0, 0);
    SetProcessDPIAware();
    HINSTANCE instance = GetModuleHandleW(0);
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = instance, .lpszClassName = L"MimeMailboxLifecycle"};
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"Mime WSI lifecycle",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, 80, 80, 400, 300, 0, 0, instance, 0);
    DXGI_SWAP_CHAIN_DESC desc = {.BufferDesc = {320, 240, {60, 1}, DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 3, .OutputWindow = window, .Windowed = TRUE, .SwapEffect = DXGI_SWAP_EFFECT_DISCARD};
    IDXGISwapChain *sc = 0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0,
        D3D11_SDK_VERSION, &desc, &sc, &device, 0, &context);
    report(SUCCEEDED(hr) && sc && device && context, "create lifecycle swapchain");
    if (FAILED(hr) || !sc) ExitProcess(1);
    report(frames(sc, 600, 0), "MAILBOX submission burst completes");
    ShowWindow(window, SW_HIDE); pump();
    report(frames(sc, 12, 0), "hidden image releases complete");
    ShowWindow(window, SW_SHOW); pump(); Sleep(30);
    report(frames(sc, 120, 0), "reshow completes");
    for (UINT i = 0; i < 4; i++) {
        UINT width = 320 + i * 32, height = 240 + i * 24;
        SetWindowPos(window, 0, 0, 0, width + 40, height + 60, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        hr = sc->lpVtbl->ResizeBuffers(sc, 3, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        report(SUCCEEDED(hr) && frames(sc, 90, 0), "resize generation drains and presents");
    }
    report(frames(sc, 12, 1), "FIFO mode transition completes");
    report(frames(sc, 120, 0), "return to immediate request completes");
    IDXGIFactory *factory = 0;
    hr = sc->lpVtbl->GetParent(sc, &IID_IDXGIFactory, (void **)&factory);
    report(SUCCEEDED(hr) && factory, "get swapchain factory");
    if (factory) {
        HWND second = CreateWindowExW(0, wc.lpszClassName, L"Mime WSI second",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 500, 80, 400, 300, 0, 0, instance, 0);
        desc.OutputWindow = second;
        IDXGISwapChain *other = 0;
        hr = factory->lpVtbl->CreateSwapChain(factory, (IUnknown *)device, &desc, &other);
        report(SUCCEEDED(hr) && other, "second swapchain uses same device");
        if (other) {
            BOOL ok = TRUE;
            for (UINT i = 0; i < 60; i++) ok = frames(sc, 2, 0) && frames(other, 2, 0) && ok;
            report(ok, "two swapchains do not strand releases");
            other->lpVtbl->Release(other);
        }
        DestroyWindow(second); factory->lpVtbl->Release(factory);
    }
    sc->lpVtbl->Release(sc);
    context->lpVtbl->ClearState(context); context->lpVtbl->Flush(context);
    context->lpVtbl->Release(context); device->lpVtbl->Release(device);
    DestroyWindow(window);
    if (!failures) report(TRUE, "REGRESSION PASS wsi-mailbox-lifecycle");
    ExitProcess(failures != 0);
}
