/*
 * Batch 2 (SYS-54) compatibility regressions:
 * 1. SPI menu/combo/tooltip animation & fade defaults disabled while flat menu,
 *    drop shadow, hot tracking, full-window drag, and hover time stay enabled.
 * 2. Popup menu TrackPopupMenuEx lifecycle with bold default item font caching.
 * 3. Cross-apartment OrpcRunInApartment thread-local event cache + nested reentrancy.
 * 4. D2D1 DXGI surface write-serial readback skip + external D3D11 invalidation.
 */
#include <mime/win32/d2d1.h>
#include <mime/win32/d3d11.h>
#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

int _fltused;
static unsigned failures;

static void report(BOOL ok, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    DWORD written = 0;
    HANDLE out = GetStdHandle((DWORD)-11);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(out, buf, (DWORD)n, &written, 0);
    WriteFile(out, "\r\n", 2, &written, 0);
    if (!ok)
        failures++;
}

/* ------------------------------------------------------------------ 1. SPI */

static void test_spi_defaults(void)
{
    static const struct {
        UINT action;
        BOOL expected;
        const char *name;
    } bool_cases[] = {
        {0x1002 /* SPI_GETMENUANIMATION */, FALSE, "SPI_GETMENUANIMATION is FALSE"},
        {0x1012 /* SPI_GETMENUFADE */, FALSE, "SPI_GETMENUFADE is FALSE"},
        {0x1014 /* SPI_GETSELECTIONFADE */, FALSE, "SPI_GETSELECTIONFADE is FALSE"},
        {0x1004 /* SPI_GETCOMBOBOXANIMATION */, FALSE, "SPI_GETCOMBOBOXANIMATION is FALSE"},
        {0x1006 /* SPI_GETLISTBOXSMOOTHSCROLLING */, FALSE, "SPI_GETLISTBOXSMOOTHSCROLLING is FALSE"},
        {0x1016 /* SPI_GETTOOLTIPANIMATION */, FALSE, "SPI_GETTOOLTIPANIMATION is FALSE"},
        {0x1018 /* SPI_GETTOOLTIPFADE */, FALSE, "SPI_GETTOOLTIPFADE is FALSE"},
        {0x1042 /* SPI_GETCLIENTAREAANIMATION */, FALSE, "SPI_GETCLIENTAREAANIMATION is FALSE"},
        {0x0026 /* SPI_GETDRAGFULLWINDOWS */, TRUE, "SPI_GETDRAGFULLWINDOWS stays TRUE"},
        {0x100E /* SPI_GETHOTTRACKING */, TRUE, "SPI_GETHOTTRACKING stays TRUE"},
        {0x103E /* SPI_GETUIEFFECTS */, TRUE, "SPI_GETUIEFFECTS stays TRUE"},
        {0x1022 /* SPI_GETFLATMENU */, TRUE, "SPI_GETFLATMENU stays TRUE"},
        {0x1024 /* SPI_GETDROPSHADOW */, TRUE, "SPI_GETDROPSHADOW stays TRUE"},
    };
    for (unsigned i = 0; i < sizeof(bool_cases) / sizeof(bool_cases[0]); i++) {
        BOOL val = !bool_cases[i].expected;
        BOOL ok = SystemParametersInfoW(bool_cases[i].action, 0, &val, 0);
        report(ok && (!!val == !!bool_cases[i].expected), "%s (got=%d)", bool_cases[i].name, (int)val);
    }

    struct {
        UINT cbSize;
        int iMinAnimate;
    } anim = {sizeof(anim), 99};
    BOOL ok = SystemParametersInfoW(0x0048 /* SPI_GETANIMATION */, sizeof(anim), &anim, 0);
    report(ok && anim.iMinAnimate == 0, "SPI_GETANIMATION iMinAnimate is 0 (got=%d)", anim.iMinAnimate);

    DWORD show_delay = 9999, hover_time = 0;
    ok = SystemParametersInfoW(0x006A /* SPI_GETMENUSHOWDELAY */, 0, &show_delay, 0);
    report(ok && show_delay == 100, "SPI_GETMENUSHOWDELAY is 100ms (got=%u)", (unsigned)show_delay);
    ok = SystemParametersInfoW(0x0066 /* SPI_GETMOUSEHOVERTIME */, 0, &hover_time, 0);
    report(ok && hover_time == 400, "SPI_GETMOUSEHOVERTIME stays 400ms (got=%u)", (unsigned)hover_time);
}

/* ------------------------------------------------------------------ 2. Menu */

static LRESULT CALLBACK menu_owner_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ENTERIDLE || (msg == WM_TIMER && wp == 1)) {
        KillTimer(hwnd, 1);
        EndMenu();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_popup_menu_lifecycle(void)
{
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = menu_owner_proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"MimePopupOwnerTest";
    RegisterClassW(&wc);

    HWND owner = CreateWindowExW(0, wc.lpszClassName, L"MenuOwner", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 40, 40, 200, 140, 0, 0, wc.hInstance, 0);
    UpdateWindow(owner);
    SetForegroundWindow(owner);

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 101, L"Open Drawing");
    AppendMenuW(menu, MF_STRING, 102, L"Properties");
    SetMenuDefaultItem(menu, 101, FALSE);

    DWORD gdi_after_first = 0, gdi_after_last = 0;
    BOOL all_closed = TRUE;
    for (int i = 0; i < 3; i++) {
        SetTimer(owner, 1, 20, 0);
        DWORD t0 = GetTickCount();
        TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, 60, 60, owner, 0);
        if (GetTickCount() - t0 > 3000)
            all_closed = FALSE;
        MSG msg;
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (i == 0)
            gdi_after_first = GetGuiResources(GetCurrentProcess(), 0 /* GR_GDIOBJECTS */);
        if (i == 2)
            gdi_after_last = GetGuiResources(GetCurrentProcess(), 0 /* GR_GDIOBJECTS */);
    }
    report(all_closed, "TrackPopupMenuEx default-bold popup opens and cancels cleanly x3");
    report(gdi_after_last <= gdi_after_first + 1,
           "bold menu font cache does not leak GDI objects (first=%u last=%u)",
           (unsigned)gdi_after_first, (unsigned)gdi_after_last);

    DestroyMenu(menu);
    DestroyWindow(owner);
}

/* ------------------------------------------------------------------ 3. ORPC */

typedef struct CB_DATA {
    DWORD id, reserved;
    void *user;
} CB_DATA;
typedef HRESULT(WINAPI *PFN_CB)(CB_DATA *);
typedef struct CTX_CB CTX_CB;
typedef struct CTX_VT {
    HRESULT(WINAPI *QueryInterface)(CTX_CB *, REFIID, void **);
    ULONG(WINAPI *AddRef)(CTX_CB *);
    ULONG(WINAPI *Release)(CTX_CB *);
    HRESULT(WINAPI *ContextCallback)(CTX_CB *, PFN_CB, CB_DATA *, REFIID, int, IUnknown *);
} CTX_VT;
struct CTX_CB {
    const CTX_VT *lpVtbl;
};

DECLSPEC_IMPORT HRESULT WINAPI CoGetObjectContext(REFIID, void **);
DECLSPEC_IMPORT HRESULT WINAPI CoWaitForMultipleHandles(DWORD, DWORD, ULONG, const HANDLE *, DWORD *);

static const IID iid_ctx_cb = {0x000001da, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static CTX_CB *g_main_ctx;
static CTX_CB *g_worker_ctx;
static HANDLE g_worker_ready;
static HANDLE g_worker_stop;
static LONG g_inner_hits;

static HRESULT WINAPI inner_on_worker(CB_DATA *d)
{
    InterlockedIncrement(&g_inner_hits);
    return S_OK;
}

static HRESULT WINAPI outer_on_main(CB_DATA *d)
{
    CB_DATA inner = {0};
    return g_worker_ctx->lpVtbl->ContextCallback(g_worker_ctx, inner_on_worker, &inner, &IID_IUnknown, 0, 0);
}

static DWORD WINAPI sta_worker_proc(void *arg)
{
    if (FAILED(CoInitializeEx(0, COINIT_APARTMENTTHREADED)))
        return 1;
    if (FAILED(CoGetObjectContext(&iid_ctx_cb, (void **)&g_worker_ctx)) || !g_worker_ctx) {
        CoUninitialize();
        return 2;
    }
    SetEvent(g_worker_ready);

    /* Wait until main signals ready to run 24 nested cross-apartment calls from worker -> main -> worker. */
    DWORD idx = 0;
    CoWaitForMultipleHandles(0, 5000, 1, &g_worker_stop, &idx);

    DWORD handles_before = 0, handles_after = 0;
    for (int i = 0; i < 24; i++) {
        CB_DATA data = {0};
        HRESULT hr = g_main_ctx->lpVtbl->ContextCallback(g_main_ctx, outer_on_main, &data, &IID_IUnknown, 0, 0);
        if (FAILED(hr)) {
            g_worker_ctx->lpVtbl->Release(g_worker_ctx);
            g_worker_ctx = 0;
            CoUninitialize();
            return 3;
        }
        if (i == 1)
            GetProcessHandleCount(GetCurrentProcess(), &handles_before);
    }
    GetProcessHandleCount(GetCurrentProcess(), &handles_after);
    g_worker_ctx->lpVtbl->Release(g_worker_ctx);
    g_worker_ctx = 0;
    CoUninitialize();
    return (handles_after <= handles_before + 2) ? 0 : 4;
}

static void test_orpc_event_cache(void)
{
    HRESULT hr = CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    report(SUCCEEDED(hr), "CoInitializeEx STA");
    hr = CoGetObjectContext(&iid_ctx_cb, (void **)&g_main_ctx);
    report(hr == S_OK && g_main_ctx != 0, "CoGetObjectContext main STA");

    g_worker_ready = CreateEventW(0, TRUE, FALSE, 0);
    g_worker_stop = CreateEventW(0, TRUE, FALSE, 0);
    g_inner_hits = 0;

    HANDLE th = CreateThread(0, 0, sta_worker_proc, 0, 0, 0);
    DWORD idx = 0;
    CoWaitForMultipleHandles(0, 5000, 1, &g_worker_ready, &idx);
    SetEvent(g_worker_stop);

    hr = CoWaitForMultipleHandles(0, 5000, 1, &th, &idx);
    DWORD code = 99;
    GetExitCodeThread(th, &code);
    report(hr == S_OK && code == 0 && g_inner_hits == 24,
           "OrpcRunInApartment event cache + nested reentrancy x24 without handle leak (code=%u hits=%d)",
           (unsigned)code, (int)g_inner_hits);

    CloseHandle(th);
    CloseHandle(g_worker_ready);
    CloseHandle(g_worker_stop);
    if (g_main_ctx)
        g_main_ctx->lpVtbl->Release(g_main_ctx);
    CoUninitialize();
}

/* ------------------------------------------------------------------ 4. D2D1 DXGI */

static UINT32 read_tex_pixel(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, UINT x, UINT y)
{
    D3D11_TEXTURE2D_DESC sd = {0};
    tex->lpVtbl->GetDesc(tex, &sd);
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D *stage = 0;
    if (FAILED(dev->lpVtbl->CreateTexture2D(dev, &sd, 0, &stage)))
        return 0;
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)stage, (ID3D11Resource *)tex);
    D3D11_MAPPED_SUBRESOURCE map = {0};
    UINT32 px = 0;
    if (SUCCEEDED(ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &map))) {
        px = *(const UINT32 *)((const BYTE *)map.pData + y * map.RowPitch + x * 4);
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stage, 0);
    }
    stage->lpVtbl->Release(stage);
    return px;
}

static void test_d2d_dxgi_serial(void)
{
    ID3D11Device *dev = 0;
    ID3D11DeviceContext *ctx = 0;
    HRESULT hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx);
    report(SUCCEEDED(hr) && dev && ctx, "D3D11CreateDevice BGRA (hr=0x%08x)", (unsigned)hr);
    if (FAILED(hr) || !dev || !ctx)
        return;

    D3D11_TEXTURE2D_DESC td = {
        .Width = 64,
        .Height = 64,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
    };
    ID3D11Texture2D *tex = 0;
    ID3D11RenderTargetView *rtv = 0;
    IDXGISurface *surf = 0;
    hr = dev->lpVtbl->CreateTexture2D(dev, &td, 0, &tex);
    if (SUCCEEDED(hr))
        hr = dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)tex, 0, &rtv);
    if (SUCCEEDED(hr))
        hr = tex->lpVtbl->QueryInterface(tex, &IID_IDXGISurface, (void **)&surf);
    report(SUCCEEDED(hr) && surf, "create BGRA texture + IDXGISurface");

    ID2D1Factory *factory = 0;
    ID2D1RenderTarget *rt = 0;
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, 0, (void **)&factory);
    if (SUCCEEDED(hr)) {
        D2D1_RENDER_TARGET_PROPERTIES props = {
            .type = D2D1_RENDER_TARGET_TYPE_DEFAULT,
            .pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED},
        };
        hr = factory->lpVtbl->CreateDxgiSurfaceRenderTarget(factory, surf, &props, &rt);
    }
    report(SUCCEEDED(hr) && rt, "CreateDxgiSurfaceRenderTarget");

    if (rt && rtv) {
        /* Pass 1: D3D11 clears to blue, D2D draws red in top-left. */
        const FLOAT blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, blue);

        ID2D1SolidColorBrush *brush = 0;
        D2D1_COLOR_F c_red = {1.0f, 0.0f, 0.0f, 1.0f};
        rt->lpVtbl->CreateSolidColorBrush(rt, &c_red, 0, &brush);

        rt->lpVtbl->BeginDraw(rt);
        D2D1_RECT_F r1 = {0.0f, 0.0f, 32.0f, 32.0f};
        rt->lpVtbl->FillRectangle(rt, &r1, (ID2D1Brush *)brush);
        hr = rt->lpVtbl->EndDraw(rt, 0, 0);

        /* Pass 2: No external D3D11 writes -> hits dxgi_serial skip, draws green in top-right. */
        D2D1_COLOR_F c_green = {0.0f, 1.0f, 0.0f, 1.0f};
        brush->lpVtbl->SetColor(brush, &c_green);
        rt->lpVtbl->BeginDraw(rt);
        D2D1_RECT_F r2 = {32.0f, 0.0f, 64.0f, 32.0f};
        rt->lpVtbl->FillRectangle(rt, &r2, (ID2D1Brush *)brush);
        hr = rt->lpVtbl->EndDraw(rt, 0, 0);

        UINT32 p_tl = read_tex_pixel(dev, ctx, tex, 8, 8);
        UINT32 p_tr = read_tex_pixel(dev, ctx, tex, 48, 8);
        UINT32 p_bl = read_tex_pixel(dev, ctx, tex, 8, 48);
        report(SUCCEEDED(hr) && p_tl == 0xFFFF0000u && p_tr == 0xFF00FF00u && p_bl == 0xFF0000FFu,
               "consecutive D2D BeginDraw/EndDraw preserves red/green/blue (tl=%08x tr=%08x bl=%08x)",
               p_tl, p_tr, p_bl);

        /* Pass 3: External D3D11 ClearRenderTargetView to yellow MUST invalidate cached D2D surface! */
        const FLOAT yellow[4] = {1.0f, 1.0f, 0.0f, 1.0f};
        ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, yellow);

        D2D1_COLOR_F c_white = {1.0f, 1.0f, 1.0f, 1.0f};
        brush->lpVtbl->SetColor(brush, &c_white);
        rt->lpVtbl->BeginDraw(rt);
        D2D1_RECT_F r3 = {0.0f, 0.0f, 16.0f, 16.0f};
        rt->lpVtbl->FillRectangle(rt, &r3, (ID2D1Brush *)brush);
        hr = rt->lpVtbl->EndDraw(rt, 0, 0);

        UINT32 p_w = read_tex_pixel(dev, ctx, tex, 8, 8);
        UINT32 p_y1 = read_tex_pixel(dev, ctx, tex, 48, 8);
        UINT32 p_y2 = read_tex_pixel(dev, ctx, tex, 8, 48);
        report(SUCCEEDED(hr) && p_w == 0xFFFFFFFFu && p_y1 == 0xFFFFFF00u && p_y2 == 0xFFFFFF00u,
               "external D3D11 ClearRenderTargetView invalidates D2D cache (w=%08x y1=%08x y2=%08x)",
               p_w, p_y1, p_y2);

        /* A full texture copy must also invalidate the pixels cached by BeginDraw. */
        ID3D11Texture2D *src = 0;
        ID3D11RenderTargetView *src_rtv = 0;
        hr = dev->lpVtbl->CreateTexture2D(dev, &td, 0, &src);
        if (SUCCEEDED(hr))
            hr = dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)src, 0, &src_rtv);
        report(SUCCEEDED(hr) && src_rtv, "create CopyResource source");
        if (src_rtv) {
            ctx->lpVtbl->ClearRenderTargetView(ctx, src_rtv, blue);
            ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)tex, (ID3D11Resource *)src);
            brush->lpVtbl->SetColor(brush, &c_red);
            rt->lpVtbl->BeginDraw(rt);
            rt->lpVtbl->FillRectangle(rt, &r3, (ID2D1Brush *)brush);
            hr = rt->lpVtbl->EndDraw(rt, 0, 0);
            UINT32 drawn = read_tex_pixel(dev, ctx, tex, 8, 8);
            UINT32 copied = read_tex_pixel(dev, ctx, tex, 48, 48);
            report(SUCCEEDED(hr) && drawn == 0xFFFF0000u && copied == 0xFF0000FFu,
                   "CopyResource invalidates D2D cache (drawn=%08x copied=%08x)", drawn, copied);
            src_rtv->lpVtbl->Release(src_rtv);
        }
        if (src)
            src->lpVtbl->Release(src);

        brush->lpVtbl->Release(brush);
    }

    if (rt)
        rt->lpVtbl->Release(rt);
    if (factory)
        factory->lpVtbl->Release(factory);
    if (surf)
        surf->lpVtbl->Release(surf);
    if (rtv)
        rtv->lpVtbl->Release(rtv);
    if (tex)
        tex->lpVtbl->Release(tex);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(15000);
    report(FALSE, "watchdog timeout");
    ExitProcess(1);
    return 0;
}

void mainCRTStartup(void)
{
    CreateThread(0, 0, watchdog, 0, 0, 0);
    test_spi_defaults();
    test_popup_menu_lifecycle();
    test_orpc_event_cache();
    test_d2d_dxgi_serial();

    DWORD written = 0;
    const char *tail = failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n";
    DWORD len = 0;
    while (tail[len])
        len++;
    WriteFile(GetStdHandle((DWORD)-11), tail, len, &written, 0);
    ExitProcess(!!failures);
}
