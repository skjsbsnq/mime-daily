/* B1 D3D9 regression: destroyed shader/vertex declarations evict cached input layouts. */
#include <mime/win32/d3d9.h>
#include <mime/win32/d3dcompiler.h>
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

static ID3DBlob *compile(const char *src, const char *target, const char *entry)
{
    ID3DBlob *blob = nullptr, *errors = nullptr;
    HRESULT hr = D3DCompile(src, lstrlenA(src), "b1", nullptr, nullptr, entry, target, 0, 0, &blob, &errors);
    if (errors) errors->lpVtbl->Release(errors);
    if (FAILED(hr) || !blob) {
        report(FALSE, target);
        return nullptr;
    }
    return blob;
}

static D3DCOLOR sample(IDirect3DDevice9 *dev, IDirect3DSurface9 *back, IDirect3DSurface9 *sys)
{
    if (FAILED(dev->lpVtbl->GetRenderTargetData(dev, back, sys)))
        return 0xFFFFFFFFu;
    D3DLOCKED_RECT lock = {};
    if (FAILED(sys->lpVtbl->LockRect(sys, &lock, nullptr, D3DLOCK_READONLY)))
        return 0xFFFFFFFFu;
    D3DCOLOR color = *(const D3DCOLOR *)((const BYTE *)lock.pBits + 32 * lock.Pitch + 32 * 4);
    sys->lpVtbl->UnlockRect(sys);
    return color;
}

static BOOL draw(IDirect3DDevice9 *dev, IDirect3DSurface9 *back, IDirect3DSurface9 *sys,
                 IDirect3DVertexShader9 *vs, IDirect3DPixelShader9 *ps,
                 IDirect3DVertexDeclaration9 *decl, IDirect3DVertexBuffer9 *vb, UINT stride,
                 D3DCOLOR expect)
{
    dev->lpVtbl->SetRenderTarget(dev, 0, back);
    dev->lpVtbl->Clear(dev, 0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
    if (FAILED(dev->lpVtbl->BeginScene(dev)))
        return FALSE;
    dev->lpVtbl->SetVertexDeclaration(dev, decl);
    dev->lpVtbl->SetVertexShader(dev, vs);
    dev->lpVtbl->SetPixelShader(dev, ps);
    dev->lpVtbl->SetStreamSource(dev, 0, vb, 0, stride);
    HRESULT hr = dev->lpVtbl->DrawPrimitive(dev, D3DPT_TRIANGLELIST, 0, 1);
    dev->lpVtbl->EndScene(dev);
    if (FAILED(hr))
        return FALSE;
    D3DCOLOR got = sample(dev, back, sys);
    return got == expect;
}

void mainCRTStartup(void)
{
    HWND window = CreateWindowExW(0, L"Static", L"b1d3d9", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!window || !d3d) {
        report(FALSE, "create window and d3d9");
        ExitProcess(1);
    }
    D3DPRESENT_PARAMETERS pp = {
        .BackBufferWidth = 64, .BackBufferHeight = 64, .BackBufferFormat = D3DFMT_X8R8G8B8,
        .BackBufferCount = 1, .SwapEffect = D3DSWAPEFFECT_DISCARD, .hDeviceWindow = window, .Windowed = TRUE,
    };
    IDirect3DDevice9 *dev = nullptr;
    if (FAILED(d3d->lpVtbl->CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                         D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev)) || !dev) {
        report(FALSE, "create d3d9 device");
        ExitProcess(1);
    }
    IDirect3DSurface9 *back = nullptr, *sys = nullptr;
    dev->lpVtbl->GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    dev->lpVtbl->CreateOffscreenPlainSurface(dev, 64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    report(back && sys, "create render target and system surface");
    dev->lpVtbl->SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    dev->lpVtbl->SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    dev->lpVtbl->SetRenderState(dev, D3DRS_ZENABLE, 0);

    ID3DBlob *vs1b = compile("float4 main(float3 p : POSITION) : POSITION { return float4(p, 1); }", "vs_3_0", "main");
    ID3DBlob *ps1b = compile("float4 main() : COLOR { return float4(1,0,0,1); }", "ps_3_0", "main");
    ID3DBlob *vs2b = compile("struct In { float3 p : POSITION; float4 c : COLOR0; };"
                             "struct Out { float4 p : POSITION; float4 c : COLOR0; };"
                             "Out main(In i) { Out o; o.p = float4(i.p, 1); o.c = i.c; return o; }",
                             "vs_3_0", "main");
    ID3DBlob *ps2b = compile("float4 main(float4 c : COLOR0) : COLOR { return c; }", "ps_3_0", "main");
    report(vs1b && ps1b && vs2b && ps2b, "compile shaders");
    if (!vs1b || !ps1b || !vs2b || !ps2b) ExitProcess(1);

    D3DVERTEXELEMENT9 decl1[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
        D3DDECL_END(),
    };
    D3DVERTEXELEMENT9 decl2[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
        {0, 12, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
        D3DDECL_END(),
    };
    IDirect3DVertexBuffer9 *vb1 = nullptr, *vb2 = nullptr;
    dev->lpVtbl->CreateVertexBuffer(dev, 3 * 12, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb1, nullptr);
    dev->lpVtbl->CreateVertexBuffer(dev, 3 * 16, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb2, nullptr);
    if (vb1 && vb2) {
        void *p = nullptr;
        if (SUCCEEDED(vb1->lpVtbl->Lock(vb1, 0, 0, &p, 0))) {
            float v[3][3] = {{-1, -1, 0.5f}, {3, -1, 0.5f}, {-1, 3, 0.5f}};
            memcpy(p, v, sizeof(v));
            vb1->lpVtbl->Unlock(vb1);
        }
        if (SUCCEEDED(vb2->lpVtbl->Lock(vb2, 0, 0, &p, 0))) {
            struct { float x, y, z; D3DCOLOR c; } v[3] = {{-1, -1, 0.5f, 0xFF0000FFu},
                                                          {3, -1, 0.5f, 0xFF0000FFu},
                                                          {-1, 3, 0.5f, 0xFF0000FFu}};
            memcpy(p, v, sizeof(v));
            vb2->lpVtbl->Unlock(vb2);
        }
    }
    for (int cycle = 0; cycle < 3; cycle++) {
        IDirect3DVertexShader9 *vs1 = nullptr, *vs2 = nullptr;
        IDirect3DPixelShader9 *ps1 = nullptr, *ps2 = nullptr;
        IDirect3DVertexDeclaration9 *d1 = nullptr, *d2 = nullptr;
        dev->lpVtbl->CreateVertexShader(dev, (const DWORD *)vs1b->lpVtbl->GetBufferPointer(vs1b), &vs1);
        dev->lpVtbl->CreatePixelShader(dev, (const DWORD *)ps1b->lpVtbl->GetBufferPointer(ps1b), &ps1);
        dev->lpVtbl->CreateVertexDeclaration(dev, decl1, &d1);
        BOOL ok1 = vs1 && ps1 && d1 && vb1 && draw(dev, back, sys, vs1, ps1, d1, vb1, 12, 0xFFFF0000u);
        report(ok1, "first shader/declaration draws red");
        if (vs1) vs1->lpVtbl->Release(vs1);
        if (ps1) ps1->lpVtbl->Release(ps1);
        if (d1) d1->lpVtbl->Release(d1);

        dev->lpVtbl->CreateVertexShader(dev, (const DWORD *)vs2b->lpVtbl->GetBufferPointer(vs2b), &vs2);
        dev->lpVtbl->CreatePixelShader(dev, (const DWORD *)ps2b->lpVtbl->GetBufferPointer(ps2b), &ps2);
        dev->lpVtbl->CreateVertexDeclaration(dev, decl2, &d2);
        BOOL ok2 = vs2 && ps2 && d2 && vb2 && draw(dev, back, sys, vs2, ps2, d2, vb2, 16, 0xFF0000FFu);
        report(ok2, "recreated shader/declaration draws blue");
        if (vs2) vs2->lpVtbl->Release(vs2);
        if (ps2) ps2->lpVtbl->Release(ps2);
        if (d2) d2->lpVtbl->Release(d2);
    }
    if (vb1) vb1->lpVtbl->Release(vb1);
    if (vb2) vb2->lpVtbl->Release(vb2);
    if (back) back->lpVtbl->Release(back);
    if (sys) sys->lpVtbl->Release(sys);
    vs1b->lpVtbl->Release(vs1b);
    ps1b->lpVtbl->Release(ps1b);
    vs2b->lpVtbl->Release(vs2b);
    ps2b->lpVtbl->Release(ps2b);
    dev->lpVtbl->Release(dev);
    d3d->lpVtbl->Release(d3d);
    DestroyWindow(window);
    report(failures == 0, "REGRESSION PASS b1-d3d9-layout-contract");
    ExitProcess(failures != 0);
}
