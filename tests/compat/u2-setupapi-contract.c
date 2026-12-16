/* U2 setupapi class image list stubs and existing class description export. */
#include <mime/win32/setupapi.h>

typedef struct _SP_CLASSIMAGELIST_DATA_LOCAL {
    DWORD cbSize;
    HANDLE ImageList;
    ULONG_PTR Reserved;
} SP_CLASSIMAGELIST_DATA_LOCAL, *PSP_CLASSIMAGELIST_DATA_LOCAL;

typedef BOOL(WINAPI *GET_IMAGE_LIST_FN)(PSP_CLASSIMAGELIST_DATA_LOCAL data);
typedef BOOL(WINAPI *GET_IMAGE_INDEX_FN)(PSP_CLASSIMAGELIST_DATA_LOCAL data, const GUID *guid, PINT index);
typedef BOOL(WINAPI *DESTROY_IMAGE_LIST_FN)(PSP_CLASSIMAGELIST_DATA_LOCAL data);

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    HMODULE module = LoadLibraryW(L"setupapi.dll");
    GET_IMAGE_LIST_FN get_list = module ? (void *)GetProcAddress(module, "SetupDiGetClassImageList") : nullptr;
    GET_IMAGE_INDEX_FN get_index = module ? (void *)GetProcAddress(module, "SetupDiGetClassImageIndex") : nullptr;
    DESTROY_IMAGE_LIST_FN destroy = module ? (void *)GetProcAddress(module, "SetupDiDestroyClassImageList") : nullptr;
    check(module && get_list && get_index && destroy, "class image list exports resolve");

    SP_CLASSIMAGELIST_DATA_LOCAL data = {sizeof(SP_CLASSIMAGELIST_DATA_LOCAL), (HANDLE)(ULONG_PTR)0x1234, 0x5678};
    check(get_list && !get_list(nullptr) && GetLastError() == ERROR_INVALID_PARAMETER,
          "SetupDiGetClassImageList rejects null");
    data.cbSize = sizeof(DWORD);
    check(get_list && !get_list(&data) && GetLastError() == ERROR_INVALID_USER_BUFFER &&
          data.ImageList == (HANDLE)(ULONG_PTR)0x1234 && data.Reserved == 0x5678,
          "class image list rejects a short structure without touching the output");
    data.cbSize = sizeof(data);
    check(get_list && get_list(&data) && data.ImageList == nullptr && data.Reserved == 0,
          "SetupDiGetClassImageList initializes an empty list");
    static const GUID guid = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    INT index = 1;
    check(get_index && get_index(&data, &guid, &index) && index == 0,
          "SetupDiGetClassImageIndex reports index zero");
    check(!get_index || (get_index(&data, &guid, nullptr) && TRUE), "SetupDiGetClassImageIndex tolerates null output");
    check(destroy && destroy(&data) && destroy(nullptr), "SetupDiDestroyClassImageList is idempotent");

    check(module && GetProcAddress(module, "SetupDiGetClassDescriptionA") != nullptr,
          "SetupDiGetClassDescriptionA remains exported");
    if (module)
        FreeLibrary(module);
    check(!failures, "U2 SETUPAPI REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
