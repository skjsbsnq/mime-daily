#include <mime/win32/cfgmgr32.h>
typedef CONFIGRET(WINAPI *LOCATE)(PDEVINST, PCWSTR, ULONG);
typedef CONFIGRET(WINAPI *GETW)(DEVINST, PWSTR, ULONG, ULONG);
typedef CONFIGRET(WINAPI *GETA)(DEVINST, PSTR, ULONG, ULONG);
typedef CONFIGRET(WINAPI *ID_SIZE)(PULONG, DEVINST, ULONG);
typedef CONFIGRET(WINAPI *EXW)(DEVINST, PWSTR, ULONG, ULONG, HMACHINE);
typedef CONFIGRET(WINAPI *EXA)(DEVINST, PSTR, ULONG, ULONG, HMACHINE);
static unsigned failures;
#undef memset
void *memset(void *p, int c, SIZE_T n)
{
    volatile unsigned char *b = p;
    for (SIZE_T i = 0; i < n; i++) b[i] = (unsigned char)c;
    return p;
}
static void report(BOOL ok, const char *s)
{
    DWORD w, n = 0; while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}
static BOOL equal(const WCHAR *a, const WCHAR *b)
{
    for (unsigned i = 0; i < MAX_DEVICE_ID_LEN; i++) {
        if (a[i] != b[i]) return FALSE;
        if (!a[i]) return TRUE;
    }
    return FALSE;
}
void mainCRTStartup(void)
{
    HMODULE cfg = LoadLibraryW(L"cfgmgr32.dll"), setup = LoadLibraryW(L"setupapi.dll");
    LOCATE locate = (LOCATE)GetProcAddress(cfg, "CM_Locate_DevNodeW");
    GETW getw = (GETW)GetProcAddress(cfg, "CM_Get_Device_IDW");
    GETA geta = (GETA)GetProcAddress(cfg, "CM_Get_Device_IDA");
    ID_SIZE size = (ID_SIZE)GetProcAddress(cfg, "CM_Get_Device_ID_Size");
    EXW exw = (EXW)GetProcAddress(cfg, "CM_Get_Device_ID_ExW");
    EXA exa = (EXA)GetProcAddress(cfg, "CM_Get_Device_ID_ExA");
    EXW forward = (EXW)GetProcAddress(setup, "CM_Get_Device_ID_ExW");
    EXA forwarda = (EXA)GetProcAddress(setup, "CM_Get_Device_ID_ExA");
    report(locate && getw && geta && size && exw && exa && forward && forwarda,
           "cfgmgr32 and setupapi device-ID Ex A/W exports resolve");
    if (!locate || !getw || !geta || !size || !exw || !exa || !forward || !forwarda) ExitProcess(1);
    report(exw == forward && exa == forwarda, "setupapi forwards to the same cfgmgr32 DEVINST namespace");
    DEVINST root = 0; ULONG n = 0;
    WCHAR normal[MAX_DEVICE_ID_LEN + 1] = {}, extended[MAX_DEVICE_ID_LEN + 1] = {};
    report(locate(&root, nullptr, 0) == CR_SUCCESS && root && size(&n, root, 0) == CR_SUCCESS && n,
           "locate actual local root and query its ID length");
    report(getw(root, normal, MAX_DEVICE_ID_LEN + 1, 0) == CR_SUCCESS && normal[n] == 0,
           "local base query returns terminated device ID");
    report(exw(root, extended, MAX_DEVICE_ID_LEN + 1, 0, nullptr) == CR_SUCCESS && equal(normal, extended),
           "NULL machine Ex query matches actual root ID");
    report(forward(root, extended, MAX_DEVICE_ID_LEN + 1, 0, nullptr) == CR_SUCCESS && equal(normal, extended),
           "setupapi forwarded ID matches same real device");
    struct { WCHAR Data[MAX_DEVICE_ID_LEN + 1]; WCHAR Guard; } b;
    for (unsigned i = 0; i < MAX_DEVICE_ID_LEN + 1; i++) b.Data[i] = 0x5151;
    b.Guard = 0x6262;
    report(exw(root, b.Data, n, 0, nullptr) == CR_BUFFER_SMALL && b.Data[n] == 0x5151 && b.Guard == 0x6262,
           "buffer lacking terminator space is not false success or overwritten past capacity");
    report(exw(root, b.Data, n + 1, 0, nullptr) == CR_SUCCESS && b.Data[n] == 0 && b.Guard == 0x6262,
           "exact ID plus terminator capacity succeeds");
    report(exw(root, b.Data, 0, 0, nullptr) == CR_BUFFER_SMALL && b.Guard == 0x6262,
           "zero character capacity is rejected");
    report(exw(root, nullptr, 20, 0, nullptr) == CR_INVALID_POINTER, "NULL output rejected");
    report(exw(0, b.Data, 20, 0, nullptr) == CR_INVALID_DEVNODE &&
           exw(0xffffffff, b.Data, 20, 0, nullptr) == CR_INVALID_DEVNODE, "invalid DEVINST rejected");
    report(exw(root, b.Data, 20, 1, nullptr) == CR_INVALID_FLAG && size(&n, root, 1) == CR_INVALID_FLAG,
           "reserved flags rejected");
    b.Data[0] = 0x5151;
    report(exw(root, b.Data, 20, 0, (HMACHINE)(ULONG_PTR)1) == CR_CALL_NOT_IMPLEMENTED && b.Data[0] == 0x5151,
           "unsupported remote machine does not return local ID or alter output");
    char a[MAX_DEVICE_ID_LEN * 4], c[MAX_DEVICE_ID_LEN * 4];
    report(geta(root, a, sizeof(a), 0) == CR_SUCCESS && exa(root, c, sizeof(c), 0, nullptr) == CR_SUCCESS,
           "ANSI base and Ex query succeed with full capacity");
    unsigned len = 0; BOOL same = TRUE;
    while (a[len] && len < sizeof(a) - 1) { if (a[len] != c[len]) same = FALSE; len++; }
    report(same && c[len] == 0, "ANSI base and extended IDs match");
    report(exa(root, c, len, 0, nullptr) == CR_BUFFER_SMALL &&
           exa(root, nullptr, 20, 0, nullptr) == CR_INVALID_POINTER, "ANSI terminator and NULL bounds enforced");
    FreeLibrary(setup); FreeLibrary(cfg);
    report(!failures, "DEVICE ID EX REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
