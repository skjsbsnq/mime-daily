#ifndef MIME_APPURIBROKER_H
#define MIME_APPURIBROKER_H

#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>

MIME_DEFINE_GUID(CLSID_AppUriBroker,0x3480a401,0xbde9,0x4407,0xbc,0x02,0x79,0x8a,0x86,0x6a,0xc0,0x51);
MIME_DEFINE_GUID(IID_AppUriBroker,0x0f4accb1,0xd8f9,0x4011,0xba,0x37,0x25,0x57,0x92,0x5a,0x78,0xcf);
MIME_DEFINE_GUID(SID_AppUriQuery,0x9089c807,0xd432,0x4025,0xb7,0xab,0x62,0x2b,0x7a,0x25,0x3e,0xb3);
MIME_DEFINE_GUID(IID_AppUriQuery,0x5cb6a5e8,0xdfa2,0x599c,0xbb,0xcb,0x5c,0xdf,0xb4,0x01,0x64,0x9f);
MIME_DEFINE_GUID(IID_AppUriView,0xfa7937e4,0xaaba,0x5dc9,0xbe,0x17,0x0d,0x54,0x95,0x5a,0xa9,0xb3);
MIME_DEFINE_GUID(CLSID_MimeUriMarshal,0x82c7de58,0x8086,0x4da6,0xa2,0xef,0xc6,0x78,0xce,0xbe,0xe5,0x23);
MIME_DEFINE_GUID(IID_MimeUriActivation,0xa2600338,0xe47d,0x445a,0xa8,0xb0,0x31,0x72,0xcc,0x82,0x79,0x21);

#define MIME_APP_URI_PROGID_PREFIX L"Mime.AppUri."
#define MIME_APP_URI_COMMAND L"\"%ls\\explorer.exe\" /appurihandler %ls \"%%1\""
#define MIME_APP_URI_URL_CHARS 2084
#define MIME_APP_URI_USE_BROWSER S_FALSE

typedef struct IMimeUriActivation IMimeUriActivation;
#define IMimeUriActivation_METHODS(T) MIME_IUNKNOWN_METHODS(T) \
    HRESULT (STDMETHODCALLTYPE *Activate)(T *, PCWSTR address, PCWSTR progid); \
    HRESULT (STDMETHODCALLTYPE *ActivateWithProcess)(T *, PCWSTR address, PCWSTR progid, HANDLE *process);
MIME_COM_INTERFACE(IMimeUriActivation)

static inline HMODULE MimeLoadUriSystemDll(PCWSTR name)
{
    WCHAR path[MAX_PATH + 32];
    UINT n = GetSystemDirectoryW(path, RTL_NUMBER_OF(path));
    if (!n || n >= MAX_PATH) {
        SetLastError(ERROR_PATH_NOT_FOUND);
        return nullptr;
    }
    path[n++] = L'\\';
    lstrcpyW(path + n, name);
    return LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

/* Shell activation must use the ROM broker even when an application has a
 * per-user COM registration for this CLSID. The caller holds the DLL until
 * the interface is released. */
static inline HRESULT MimeOpenUriActivation(HMODULE *module, IMimeUriActivation **broker)
{
    typedef HRESULT (WINAPI *GET_FACTORY)(REFCLSID, REFIID, void **);
    *broker = nullptr;
    *module = MimeLoadUriSystemDll(L"windows.storage.dll");
    if (!*module)
        return HRESULT_FROM_WIN32(GetLastError());
    GET_FACTORY get = (GET_FACTORY)GetProcAddress(*module, "DllGetClassObject");
    IClassFactory *factory = nullptr;
    HRESULT hr = get ? get(&CLSID_AppUriBroker, &IID_IClassFactory, (void **)&factory) : E_NOINTERFACE;
    if (SUCCEEDED(hr)) {
        hr = factory->lpVtbl->CreateInstance(factory, nullptr, &IID_MimeUriActivation, (void **)broker);
        factory->lpVtbl->Release(factory);
    }
    if (hr != S_OK) {
        FreeLibrary(*module);
        *module = nullptr;
    }
    return hr == S_OK || FAILED(hr) ? hr : E_UNEXPECTED;
}
#endif
