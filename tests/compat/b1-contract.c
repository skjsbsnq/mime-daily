/* B1 contract: x86/x64 exports, microcode revision, cfgmgr32 properties, RDTSCP aux. */
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/cfgmgr32.h>
#include <mime/win32/setupapi.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    DWORD n;
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(o, s, lstrlenA(s), &n, 0);
    WriteFile(o, "\r\n", 2, &n, 0);
    failures += !ok;
}

typedef BOOL (WINAPI *ImmRegisterClientFn)(PVOID, HINSTANCE);
typedef DWORD (WINAPI *CryptNetConnectivityFn)(void);
typedef BOOL (WINAPI *SaferSearchFn)(DWORD, PBYTE, DWORD, DWORD, PDWORD, PDWORD);
typedef CONFIGRET (WINAPI *CmSetDevNodePropFn)(DEVINST, ULONG, PVOID, ULONG, ULONG);

static void test_exports(void)
{
    HMODULE imm = LoadLibraryW(L"imm32.dll");
    HMODULE crypt = LoadLibraryW(L"cryptnet.dll");
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    HMODULE setup = LoadLibraryW(L"setupapi.dll");
    check(imm && crypt && adv && setup, "load export modules");
    ImmRegisterClientFn reg = (ImmRegisterClientFn)(imm ? GetProcAddress(imm, "ImmRegisterClient") : 0);
    CryptNetConnectivityFn conn = (CryptNetConnectivityFn)(crypt ? GetProcAddress(crypt, "I_CryptNetGetConnectivity") : 0);
    SaferSearchFn safer = (SaferSearchFn)(adv ? GetProcAddress(adv, "SaferiSearchMatchingHashRules") : 0);
    CmSetDevNodePropFn cmprop = (CmSetDevNodePropFn)(setup ? GetProcAddress(setup, "CM_Set_DevNode_Registry_PropertyW") : 0);
    check(reg && conn && safer && cmprop, "B1 exports resolved (imm32/cryptnet/advapi32/setupapi forward)");
    if (reg) {
        check(!reg(nullptr, nullptr), "ImmRegisterClient rejects null arguments");
        static char shared[16];
        check(reg(shared, (HINSTANCE)(ULONG_PTR)0x400000), "ImmRegisterClient accepts shared info and instance");
    }
    if (conn) {
        DWORD c = conn();
        check(c == 0 || c == 2, "I_CryptNetGetConnectivity returns 0 or 2");
    }
    if (safer) {
        BYTE hash[32] = {0};
        DWORD level = 0, flags = 0;
        SetLastError(0);
        check(!safer(0x8003, hash, 15, 1024, &level, &flags) && GetLastError() == ERROR_INVALID_PARAMETER,
              "SaferiSearchMatchingHashRules rejects short md5");
        SetLastError(0);
        check(!safer(0x8003, hash, 16, 1024, &level, &flags) && GetLastError() == RtlNtStatusToDosError(STATUS_NOT_FOUND),
              "SaferiSearchMatchingHashRules reports no policy rule");
        check(!safer(0x800C, hash, 32, 1024, 0, &flags) && GetLastError() == ERROR_NOACCESS,
              "SaferiSearchMatchingHashRules requires output pointers");
    }
    if (cmprop) {
        check(cmprop(0, CM_DRP_DEVICEDESC, nullptr, 0, 1) == CR_INVALID_FLAG,
              "setupapi forwards CM_Set_DevNode_Registry_PropertyW");
    }
    if (imm) FreeLibrary(imm);
    if (crypt) FreeLibrary(crypt);
    if (adv) FreeLibrary(adv);
    if (setup) FreeLibrary(setup);
}

static void test_microcode(void)
{
    HKEY key = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key)) {
        check(FALSE, "open CentralProcessor\\0 for Update Revision");
        return;
    }
    DWORD type = 0, size = 0;
    BYTE data[32] = {0};
    size = sizeof(data);
    LSTATUS st = RegQueryValueExW(key, L"Update Revision", 0, &type, data, &size);
    BOOL nonzero = FALSE;
    for (DWORD i = 0; st == ERROR_SUCCESS && i < size; i++)
        nonzero |= data[i] != 0;
    check(st == ERROR_SUCCESS && size >= 4 && nonzero, "Update Revision is present and non-zero");
    RegCloseKey(key);
}

static DEVPROPKEY key_of(ULONG pid)
{
    static const GUID base = {0xA45C254Eu, 0xDF1Cu, 0x4EFDu,
                              {0x80u, 0x20u, 0x67u, 0xD1u, 0x46u, 0xA8u, 0x50u, 0xE0u}};
    DEVPROPKEY k;
    k.fmtid = base;
    k.pid = pid;
    return k;
}

static void test_cfgmgr(void)
{
    DEVINST root = 0;
    CONFIGRET cr = CM_Locate_DevNodeW(&root, L"HTREE\\ROOT\\0", CM_LOCATE_DEVNODE_NORMAL);
    check(cr == CR_SUCCESS && root, "locate root devnode");
    DEVINST child = 0;
    cr = CM_Get_Child(&child, root, 0);
    check(cr == CR_SUCCESS && child, "root has a child devnode");
    if (cr != CR_SUCCESS || !child)
        return;
    DEVPROPKEY status_key = {.fmtid = {0x4340A6C5u, 0x93FAu, 0x4706u,
                                        {0x97u, 0x2Cu, 0x7Bu, 0x64u, 0x80u, 0x08u, 0xA5u, 0xA7u}},
                             .pid = 2u};
    DEVPROPKEY problem_key = status_key;
    problem_key.pid = 3u;
    DEVPROPTYPE type = 0;
    ULONG size = sizeof(ULONG), value = 0;
    cr = CM_Get_DevNode_PropertyW(child, &status_key, &type, (PBYTE)&value, &size, 0);
    check(cr == CR_SUCCESS && type == DEVPROP_TYPE_UINT32 && size == sizeof(ULONG),
          "DevNode status DEVPKEY returns UINT32");
    size = sizeof(ULONG);
    cr = CM_Get_DevNode_PropertyW(child, &problem_key, &type, (PBYTE)&value, &size, 0);
    check(cr == CR_SUCCESS && type == DEVPROP_TYPE_UINT32 && size == sizeof(ULONG),
          "DevNode problem code DEVPKEY returns UINT32");
    DEVPROPKEY enum_key = key_of(24);
    WCHAR text[512];
    size = sizeof(text);
    cr = CM_Get_DevNode_PropertyW(child, &enum_key, &type, (PBYTE)text, &size, 0);
    check(cr == CR_SUCCESS && type == DEVPROP_TYPE_STRING && size > sizeof(WCHAR),
          "DevNode enumerator DEVPKEY returns string");
    DEVPROPKEY driver_desc = {.fmtid = {0xA8B865DDu, 0x2E3Du, 0x4094u,
                                        {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}},
                              .pid = 4u};
    size = sizeof(text);
    cr = CM_Get_DevNode_PropertyW(child, &driver_desc, &type, (PBYTE)text, &size, 0);
    check(cr == CR_SUCCESS && type == DEVPROP_TYPE_STRING && size > sizeof(WCHAR),
          "DevNode driver description DEVPKEY returns string");

    /* HID interface properties when the tree has a HID interface. */
    GUID hid = {0x4D1E55B2u, 0xF16Fu, 0x11CFu, {0x88u, 0xCBu, 0x00u, 0x11u, 0x11u, 0x00u, 0x00u, 0x30u}};
    ULONG chars = 0;
    if (CM_Get_Device_Interface_List_SizeW(&chars, &hid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS &&
        chars > 1) {
        PWSTR list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, chars * sizeof(WCHAR));
        if (list && CM_Get_Device_Interface_ListW(&hid, nullptr, list, chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) ==
                        CR_SUCCESS && list[0]) {
            DEVPROPKEY usage_page = {.fmtid = {0xCBF38310u, 0x4A17u, 0x4310u,
                                               {0xA1u, 0xEBu, 0x24u, 0x7Fu, 0x0Bu, 0x67u, 0x59u, 0x3Bu}},
                                     .pid = 2u};
            USHORT page = 0;
            size = sizeof(page);
            cr = CM_Get_Device_Interface_PropertyW(list, &usage_page, &type, (PBYTE)&page, &size, 0);
            check(cr == CR_SUCCESS && type == DEVPROP_TYPE_UINT16 && size == sizeof(page),
                  "HID interface usage page DEVPKEY");
        } else {
            check(FALSE, "HID interface list readable");
        }
        if (list) HeapFree(GetProcessHeap(), 0, list);
    } else {
        check(TRUE, "no HID interface present to query");
    }
}

static void test_tsc_aux(void)
{
#ifdef _WIN64
    DWORD expected = GetCurrentProcessorNumber();
    unsigned lo, hi, aux;
    __asm__ volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux));
    check(aux == expected, "RDTSCP TSC_AUX matches current processor number");
    DWORD_PTR old = SetThreadAffinityMask(GetCurrentThread(), 1);
    if (old) {
        DWORD cpu = GetCurrentProcessorNumber();
        __asm__ volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux));
        check(aux == cpu, "RDTSCP TSC_AUX matches after affinity pin");
        SetThreadAffinityMask(GetCurrentThread(), old);
    }
#endif
}

void mainCRTStartup(void)
{
    test_exports();
    test_microcode();
    test_cfgmgr();
    test_tsc_aux();
    check(failures == 0, "REGRESSION PASS b1-contract");
    ExitProcess(failures != 0);
}
