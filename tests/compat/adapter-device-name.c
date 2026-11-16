#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

typedef struct { PCWSTR pDeviceName; UINT hAdapter; LUID AdapterLuid; } OPEN_NAME;
typedef struct { LUID AdapterLuid; UINT hAdapter; } OPEN_LUID;
typedef struct { UINT hAdapter; } CLOSE;
typedef struct { UINT hAdapter, Type; PVOID pPrivateDriverData; UINT PrivateDriverDataSize; } QUERY;
typedef struct { ULONGLONG Video, System, Shared; } MEMORY;
typedef NTSTATUS (WINAPI *OPEN_NAME_FN)(OPEN_NAME *);
typedef NTSTATUS (WINAPI *OPEN_LUID_FN)(OPEN_LUID *);
typedef NTSTATUS (WINAPI *CLOSE_FN)(const CLOSE *);
typedef NTSTATUS (WINAPI *QUERY_FN)(const QUERY *);
static_assert(sizeof(OPEN_NAME) == (sizeof(void *) == 8 ? 24 : 16));
static_assert(offsetof(OPEN_NAME, AdapterLuid) == (sizeof(void *) == 8 ? 12 : 8));
static unsigned failures;
#undef memset
void *memset(void *address, int value, SIZE_T size)
{
    volatile unsigned char *p = address;
    for (SIZE_T i = 0; i < size; i++) p[i] = (unsigned char)value;
    return address;
}
static void report(BOOL ok, const char *name)
{
    DWORD w, n = 0;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    while (name[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), name, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}
static BOOL same(LUID a, LUID b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

void mainCRTStartup(void)
{
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    OPEN_NAME_FN open_name = (OPEN_NAME_FN)GetProcAddress(gdi, "D3DKMTOpenAdapterFromDeviceName");
    OPEN_LUID_FN open_luid = (OPEN_LUID_FN)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
    CLOSE_FN close = (CLOSE_FN)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    QUERY_FN query = (QUERY_FN)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    report(open_name && open_luid && close && query, "adapter-name and companion exports resolve");
    if (!open_name || !open_luid || !close || !query) ExitProcess(1);
    report(open_name(nullptr) == STATUS_INVALID_PARAMETER, "reject null request");
    OPEN_NAME bad = {.hAdapter = 0x1234, .AdapterLuid = {0x5678, 0x1234}};
    report(open_name(&bad) == STATUS_INVALID_PARAMETER, "reject null device name");
    bad.pDeviceName = L"";
    report(open_name(&bad) == STATUS_INVALID_PARAMETER, "reject empty device name");
    bad.pDeviceName = L"\\\\.\\DISPLAY99999";
    report(open_name(&bad) == STATUS_NO_SUCH_DEVICE, "unknown display does not select arbitrary adapter");
    report(bad.hAdapter == 0x1234 && bad.AdapterLuid.LowPart == 0x5678 && bad.AdapterLuid.HighPart == 0x1234,
           "failed lookup preserves output fields");
    DISPLAY_DEVICEW display = {.cb = sizeof(display)};
    report(EnumDisplayDevicesW(nullptr, 0, &display, 0), "obtain real host display device name");
    if (!display.DeviceName[0]) ExitProcess(2);
    OPEN_NAME named = {.pDeviceName = display.DeviceName};
    NTSTATUS status = open_name(&named);
    report(status == STATUS_SUCCESS && named.hAdapter, "open actual display adapter by name");
    if (status != STATUS_SUCCESS) ExitProcess(1);
    OPEN_LUID luid = {.AdapterLuid = named.AdapterLuid};
    report(open_luid(&luid) == STATUS_SUCCESS && luid.hAdapter == named.hAdapter,
           "name maps to same DXGI adapter as its LUID");
    MEMORY first = {}, second = {};
    QUERY q1 = {named.hAdapter, 3, &first, sizeof(first)};
    QUERY q2 = {luid.hAdapter, 3, &second, sizeof(second)};
    report(query(&q1) == STATUS_SUCCESS && query(&q2) == STATUS_SUCCESS &&
           first.Video == second.Video && first.System == second.System && first.Shared == second.Shared,
           "named adapter reports consistent real memory information");
    WCHAR lower[32];
    unsigned i = 0;
    for (; display.DeviceName[i] && i < 31; i++) {
        WCHAR c = display.DeviceName[i]; lower[i] = c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
    }
    lower[i] = 0;
    OPEN_NAME casefold = {.pDeviceName = lower};
    report(open_name(&casefold) == STATUS_SUCCESS && same(casefold.AdapterLuid, named.AdapterLuid),
           "device lookup is case-insensitive");
    CLOSE c1 = {named.hAdapter}, c2 = {luid.hAdapter}, c3 = {casefold.hAdapter};
    report(close(&c1) == STATUS_SUCCESS && close(&c2) == STATUS_SUCCESS && close(&c3) == STATUS_SUCCESS,
           "all acquired adapter references close");
    report(query(&q1) == STATUS_INVALID_PARAMETER && close(&c1) == STATUS_INVALID_PARAMETER,
           "closed adapter is invalid after last reference");
    FreeLibrary(gdi);
    report(!failures, "ADAPTER DEVICE NAME REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
