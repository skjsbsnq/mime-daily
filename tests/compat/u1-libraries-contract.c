#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <mime/win32/roapi.h>
#include <mime/winrt_object.h>

MIME_DEFINE_GUID(IID_IGlobalizationPreferencesStatics, 0x01BF4326, 0xED37, 0x4E96, 0xB0, 0xE9, 0xC1, 0x34, 0x0D,
                 0x1E, 0xA1, 0x58);
MIME_DEFINE_GUID(CLSID_SpVoice, 0x96749377, 0x3391, 0x11D2, 0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96);
MIME_DEFINE_GUID(IID_ISpVoice, 0x6C44DF74, 0x72B9, 0x4992, 0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4);
MIME_DEFINE_GUID(CLSID_SpObjectTokenCategory, 0xA910187F, 0x0C7A, 0x45AC, 0x92, 0xCC, 0x59, 0xED, 0xAF, 0xB7,
                 0x7B, 0x53);
MIME_DEFINE_GUID(IID_ISpObjectTokenCategory, 0x2D3D3845, 0x39AF, 0x4850, 0xBB, 0xF9, 0x40, 0xB4, 0x97, 0x80, 0x01,
                 0x1D);

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

typedef struct GLOB_VTBL {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    void *GetIids;
    void *GetRuntimeClassName;
    void *GetTrustLevel;
    HRESULT(STDMETHODCALLTYPE *GetCalendars)(void *, void **);
    HRESULT(STDMETHODCALLTYPE *GetClocks)(void *, void **);
    HRESULT(STDMETHODCALLTYPE *GetCurrencies)(void *, void **);
    HRESULT(STDMETHODCALLTYPE *GetLanguages)(void *, void **);
    HRESULT(STDMETHODCALLTYPE *GetHomeRegion)(void *, HSTRING *);
    HRESULT(STDMETHODCALLTYPE *GetWeekStartsOn)(void *, INT32 *);
} GLOB_VTBL;

typedef struct GLOB_PREFS {
    const GLOB_VTBL *lpVtbl;
} GLOB_PREFS;

static void release_unknown(void *object)
{
    if (object) {
        IUnknown *unknown = object;
        unknown->lpVtbl->Release(unknown);
    }
}

static void test_cabinet(void)
{
    HMODULE module = LoadLibraryW(L"cabinet.dll");
    check(module != nullptr, "load cabinet.dll");
    typedef HRESULT(WINAPI * EXTRACT_FN)(void *, char *);
    typedef void(WINAPI * DELETE_EXTRACTED_FN)(void *);
    EXTRACT_FN extract = module ? (void *)GetProcAddress(module, "Extract") : nullptr;
    DELETE_EXTRACTED_FN remove_files =
        module ? (void *)GetProcAddress(module, "DeleteExtractedFiles") : nullptr;
    check(extract != nullptr, "cabinet Extract export resolves");
    check(remove_files != nullptr, "cabinet DeleteExtractedFiles export resolves");
    check(!extract || extract(nullptr, nullptr) == E_INVALIDARG, "Extract validates null session");
    if (remove_files)
        remove_files(nullptr);
}

static void test_nvapi(void)
{
    HMODULE module = LoadLibraryA(sizeof(void *) == 4 ? "nvapi.dll" : "nvapi64.dll");
    check(module != nullptr, "load nvapi module");
    typedef void *(__cdecl * QUERY_FN)(unsigned int);
    typedef int(__cdecl * INIT_FN)(void);
    QUERY_FN query = module ? (void *)GetProcAddress(module, "nvapi_QueryInterface") : nullptr;
    check(query != nullptr, "nvapi_QueryInterface export resolves");
    INIT_FN init = query ? (INIT_FN)query(0x0150E828u) : nullptr;
    check(init != nullptr && init() == 0, "nvapi initializes");
    check(query && query(0x01053FA5u) != nullptr, "nvapi interface version lookup resolves");
    check(query && query(0xE5AC921Fu) != nullptr, "nvapi physical GPU enumeration resolves");
    check(query && query(0xDEADBEEFu) == nullptr, "nvapi unknown interface returns null");
    typedef int(__cdecl * UNLOAD_FN)(void);
    UNLOAD_FN unload = query ? (UNLOAD_FN)query(0xD22BDD7Eu) : nullptr;
    check(unload != nullptr && unload() == 0, "nvapi unloads");
}

static void test_globalization(void)
{
    static const WCHAR name[] = L"Windows.System.UserProfile.GlobalizationPreferences";
    HSTRING cls = nullptr;
    check(SUCCEEDED(WindowsCreateString(name, lstrlenW(name), &cls)) && cls, "create Globalization class name");
    GLOB_PREFS *prefs = nullptr;
    HRESULT hr = cls ? RoGetActivationFactory(cls, &IID_IGlobalizationPreferencesStatics, (void **)&prefs) : E_FAIL;
    check(SUCCEEDED(hr) && prefs, "activate GlobalizationPreferences statics");
    if (prefs) {
        void *view = nullptr;
        check(prefs->lpVtbl->GetLanguages(prefs, &view) == S_OK && view, "Globalization languages view");
        release_unknown(view);
        view = nullptr;
        check(prefs->lpVtbl->GetCalendars(prefs, &view) == S_OK && view, "Globalization calendars view");
        release_unknown(view);
        INT32 first = -1;
        check(prefs->lpVtbl->GetWeekStartsOn(prefs, &first) == S_OK && first >= 0 && first <= 6,
              "Globalization first day of week");
        HSTRING region = nullptr;
        check(prefs->lpVtbl->GetHomeRegion(prefs, &region) == S_OK && region, "Globalization home region");
        if (region)
            WindowsDeleteString(region);
        release_unknown(prefs);
    }
    if (cls)
        WindowsDeleteString(cls);

    static const WCHAR missing[] = L"Windows.System.UserProfile.MissingClass";
    HSTRING bad = nullptr;
    if (SUCCEEDED(WindowsCreateString(missing, lstrlenW(missing), &bad)) && bad) {
        IActivationFactory *factory = (IActivationFactory *)(ULONG_PTR)1;
        check(RoGetActivationFactory(bad, &IID_IActivationFactory, (void **)&factory) ==
                      REGDB_E_CLASSNOTREG && factory == nullptr,
              "Globalization rejects unknown class");
        WindowsDeleteString(bad);
    } else {
        check(FALSE, "create missing Globalization class name");
    }
}

static void test_sapi(void)
{
#ifdef _WIN64
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "initialize COM for SAPI");
    void *voice = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_SpVoice, nullptr, CLSCTX_INPROC_SERVER, &IID_ISpVoice, &voice);
    check(hr == S_OK && voice, "activate SAPI voice class");
    if (voice) {
        IUnknown *unknown = voice;
        IUnknown *same = nullptr;
        check(unknown->lpVtbl->QueryInterface(unknown, &IID_IUnknown, (void **)&same) == S_OK && same,
              "SAPI voice is a COM object");
        release_unknown(same);
        release_unknown(voice);
    }
    void *category = nullptr;
    hr = CoCreateInstance(&CLSID_SpObjectTokenCategory, nullptr, CLSCTX_INPROC_SERVER, &IID_ISpObjectTokenCategory,
                          &category);
    check(hr == S_OK && category, "activate SAPI token category class");
    release_unknown(category);

    HMODULE module = LoadLibraryW(L"sapi.dll");
    check(module != nullptr, "load sapi.dll");
    if (module) {
        FARPROC get_class = GetProcAddress(module, "DllGetClassObject");
        check(get_class != nullptr, "sapi DllGetClassObject export resolves");
    }
#endif
}

void mainCRTStartup(void)
{
    test_cabinet();
    test_nvapi();
    test_globalization();
    test_sapi();
    check(!failures, "U1 LIBRARIES REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
