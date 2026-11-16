/* Visual regression: legacy DXGI discard alpha follows
 * DwmEnableBlurBehindWindow. See dwm-legacy-alpha.md: a successful Present
 * alone is not a visual PASS. */
#include <mime/win32/d3d11.h>
#include <mime/win32/dwmapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
int _fltused;
static void out(const char *s) {
  DWORD n = 0, w;
  while (s[n])
    n++;
  WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static DWORD WINAPI watchdog(void *p) {
  Sleep(15000);
  out("FAIL present hung >15s\r\n");
  ExitProcess(3);
  return 0;
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_PAINT) {
    PAINTSTRUCT p;
    HDC dc = BeginPaint(h, &p);
    RECT r;
    GetClientRect(h, &r);
    HBRUSH b = CreateSolidBrush(RGB(0, 180, 90));
    FillRect(dc, &r, b);
    DeleteObject(b);
    EndPaint(h, &p);
    return 0;
  }
  return DefWindowProcW(h, m, w, l);
}
void mainCRTStartup(void) {
  HANDLE t = CreateThread(0, 0, watchdog, 0, 0, 0);
  CloseHandle(t);
  HMODULE mod = GetModuleHandleW(0);
  WNDCLASSW wc = {.lpfnWndProc = proc,
                  .hInstance = mod,
                  .lpszClassName = L"MimePresentRepro"};
  RegisterClassW(&wc);
  HWND bg =
      CreateWindowExW(0, wc.lpszClassName, L"Mime alpha background",
                      WS_POPUP | WS_VISIBLE, 100, 200, 640, 440, 0, 0, mod, 0);
  UpdateWindow(bg);
  HWND h =
      CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName, L"Mime alpha regression",
                      WS_POPUP | WS_VISIBLE, 140, 240, 560, 360, bg, 0, mod, 0);
  SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
  RECT r;
  GetClientRect(h, &r);
  DXGI_SWAP_CHAIN_DESC desc = {0};
  desc.BufferDesc.Width = r.right;
  desc.BufferDesc.Height = r.bottom;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.OutputWindow = h;
  desc.Windowed = 1;
  desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  ID3D11Device *d = 0;
  ID3D11DeviceContext *c = 0;
  IDXGISwapChain *s = 0;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(
      0, D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT, 0, 0,
      D3D11_SDK_VERSION, &desc, &s, &d, 0, &c);
  if (FAILED(hr)) {
    out("FAIL create device\r\n");
    ExitProcess(1);
  }
  ID3D11Texture2D *b = 0;
  hr = s->lpVtbl->GetBuffer(s, 0, &IID_ID3D11Texture2D, (void **)&b);
  if (FAILED(hr)) {
    out("FAIL get buffer\r\n");
    ExitProcess(1);
  }
  ID3D11RenderTargetView *v = 0;
  hr = d->lpVtbl->CreateRenderTargetView(d, (ID3D11Resource *)b, 0, &v);
  if (FAILED(hr)) {
    out("FAIL create view\r\n");
    ExitProcess(1);
  }
  for (UINT phase = 0; phase < 3; phase++) {
    DWM_BLURBEHIND blur = {.dwFlags = DWM_BB_ENABLE, .fEnable = phase == 1};
    if (FAILED(DwmEnableBlurBehindWindow(h, &blur))) {
      out("FAIL blur\r\n");
      ExitProcess(2);
    }
    for (UINT i = 0; i < 4; i++) {
      MSG m;
      while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
      }
      FLOAT color[4] = {0, 0, 0, 0};
      c->lpVtbl->ClearRenderTargetView(c, v, color);
      hr = s->lpVtbl->Present(s, 1, 0);
      if (FAILED(hr)) {
        out("FAIL present\r\n");
        ExitProcess(2);
      }
    }
    out(phase == 0   ? "PHASE opaque\r\n"
        : phase == 1 ? "PHASE transparent\r\n"
                     : "PHASE disabled\r\n");
    Sleep(1800);
  }
  v->lpVtbl->Release(v);
  b->lpVtbl->Release(b);
  s->lpVtbl->Release(s);
  c->lpVtbl->Release(c);
  d->lpVtbl->Release(d);
  DestroyWindow(h);
  DestroyWindow(bg);
  out("PASS API phases; verify screenshot pixels separately\r\n");
  ExitProcess(0);
}
