#ifndef MIME_STORAGE_APPURI_H
#define MIME_STORAGE_APPURI_H
#include <mime/win32/appuribroker.h>
#include <mime/win32/winbase.h>
#include <mime/win32/objidl.h>
#include <rtl.h>

typedef struct {
    WCHAR host[254], authority[254], full[160], family[80], app[66], root[520], executable[260], progid[128];
    FILETIME enrollment, package, location;
    BY_HANDLE_FILE_INFORMATION manifest;
    BOOL desktop, preferred;
} URI_HANDLER;
typedef struct {
    URI_HANDLER *items;
    UINT32 count;
} URI_HANDLERS;
typedef struct {
    WCHAR host[254];
    PCWSTR path;
    UINT32 path_length;
} URI_ADDRESS;

static inline BOOL UriValidId(PCWSTR s)
{
    if (!*s) return FALSE;
    for (; *s; s++)
        if (!((*s>=L'A' && *s<=L'Z') || (*s>=L'a' && *s<=L'z') || (*s>=L'0' && *s<=L'9') || *s==L'-') && *s != L'.') return FALSE;
    return TRUE;
}

HRESULT UriReadManifest(IStream *stream,const URI_ADDRESS *address,URI_HANDLER *h,URI_HANDLERS *list);
HRESULT UriClassName(URI_HANDLER *handler);
HRESULT UriSelectionName(URI_HANDLER *handler, PCWSTR url, PCWSTR sid, HANDLE token);
HRESULT UriRegisterClass(HANDLE token, PCWSTR sid, PCWSTR progid);
HRESULT UriDiscover(PCWSTR url, PCWSTR requested_user, BOOL publish, URI_HANDLERS *result);
HRESULT UriAuthorizePolicy(const URI_ADDRESS *address, PCWSTR family, HSTRING text, BOOL subdomain);
HRESULT UriReadPolicy(PCWSTR host, HSTRING *document);
HRESULT UriActivate(PCWSTR url, PCWSTR progid, HANDLE *process);
HRESULT UriCheckBackend(const URI_HANDLER *handler);
HRESULT UriBrokerCreate(IUnknown *outer, REFIID iid, void **out);
HRESULT UriMarshalCreate(IUnknown *outer, REFIID iid, void **out);
static inline void UriClear(URI_HANDLERS *handlers)
{
    if (handlers->items)
        HeapFree(GetProcessHeap(), 0, handlers->items);
    *handlers = (URI_HANDLERS){};
}
#endif
