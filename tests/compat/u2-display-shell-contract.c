/* U2 display/monitor DPI, SHWindowsPolicy and stock icon location. */
#include <mime/win32/winbase.h>
#include <mime/win32/shellscalingapi.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/winuser.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL CALLBACK count_monitor(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM param)
{
    (void)monitor;
    (void)dc;
    (void)rect;
    (*(int *)param)++;
    return TRUE;
}

typedef DWORD(WINAPI *POLICY_FN)(const GUID *policy);

static void zero(void *data, unsigned size)
{
    unsigned char *bytes = data;
    while (size--)
        *bytes++ = 0;
}

static BOOL contains(const WCHAR *text, const WCHAR *part)
{
    for (; *text; text++) {
        const WCHAR *a = text, *b = part;
        while (*a && *b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return TRUE;
    }
    return FALSE;
}

void mainCRTStartup(void)
{
    int count = 0;
    check(EnumDisplayMonitors(nullptr, nullptr, count_monitor, (LPARAM)&count) && count >= 1,
          "EnumDisplayMonitors reports the host display");
    HMONITOR primary = MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTONEAREST);
    check(primary != nullptr, "MonitorFromPoint finds the primary monitor");

    UINT x = 0, y = 0;
    check(GetDpiForMonitor(primary, MDT_EFFECTIVE_DPI, &x, &y) == S_OK && x && x == y,
          "GetDpiForMonitor effective DPI succeeds");
    check(GetDpiForMonitor(primary, MDT_RAW_DPI, &x, &y) == S_OK && x && y,
          "GetDpiForMonitor raw DPI derives from monitor size");
    check(GetDpiForMonitor(primary, MDT_ANGULAR_DPI, &x, &y) == S_OK && x && y,
          "GetDpiForMonitor angular DPI succeeds");
    check(GetDpiForMonitor(primary, (MONITOR_DPI_TYPE)99, &x, &y) == HRESULT_FROM_WIN32(ERROR_BAD_ARGUMENTS),
          "GetDpiForMonitor rejects an unknown DPI type");
    check(GetDpiForMonitor((HMONITOR)(ULONG_PTR)0x1234, MDT_EFFECTIVE_DPI, &x, &y) == HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE),
          "GetDpiForMonitor rejects an invalid monitor handle");
    check(GetDpiForMonitor(primary, MDT_EFFECTIVE_DPI, nullptr, &y) == HRESULT_FROM_WIN32(ERROR_INVALID_ADDRESS),
          "GetDpiForMonitor rejects a null output pointer");
    DEVICE_SCALE_FACTOR scale = DEVICE_SCALE_FACTOR_INVALID;
    check(GetScaleFactorForMonitor(primary, &scale) == S_OK && scale >= SCALE_100_PERCENT,
          "GetScaleFactorForMonitor returns a valid factor");

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    POLICY_FN policy = shcore ? (POLICY_FN)GetProcAddress(shcore, (LPCSTR)(ULONG_PTR)190) : nullptr;
    check(shcore && policy, "shcore ordinal 190 resolves");
    check(policy && policy(nullptr) == 0, "SHWindowsPolicy reports unset policy");

    NOTIFYICONDATAA icon;
    zero(&icon, sizeof(icon));
    icon.cbSize = sizeof(DWORD);
    check(!Shell_NotifyIconA(NIM_ADD, &icon) && GetLastError() == ERROR_INVALID_PARAMETER,
          "ANSI tray icon rejects structures shorter than version 1");

    SHSTOCKICONINFO stock;
    zero(&stock, sizeof(stock));
    stock.cbSize = sizeof(stock);
    HRESULT hr = SHGetStockIconInfo(SIID_DOCNOASSOC, SHGSI_ICONLOCATION, &stock);
    check(SUCCEEDED(hr) && stock.iIcon == -2 && contains(stock.szPath, L"imageres.dll"),
          "stock icon table locates the imageres resource");
    zero(&stock, sizeof(stock));
    stock.cbSize = sizeof(stock);
    hr = SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICONLOCATION, &stock);
    check(SUCCEEDED(hr) && stock.iIcon == -3 && contains(stock.szPath, L"imageres.dll"),
          "stock icon table locates another imageres resource");

    if (shcore)
        FreeLibrary(shcore);
    check(!failures, "U2 DISPLAY SHELL REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
