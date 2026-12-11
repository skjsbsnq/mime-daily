#include "appuri.h"
#include "../xmllite/xmllite.h"
#include <mime/win32/bcrypt.h>
DECLSPEC_IMPORT HRESULT WINAPI CreateXmlReader(REFIID iid, void **object, void *allocator);
#define FOUNDATION L"http://schemas.microsoft.com/appx/manifest/foundation/windows10"
#define UAP3 L"http://schemas.microsoft.com/appx/manifest/uap/windows10/3"

static BOOL equals(PCWSTR s, UINT n, PCWSTR expected)
{
    return n == wcslen(expected) && !wcsncmp(s, expected, n);
}

static BOOL node(IXmlReader *r, PCWSTR local, PCWSTR ns)
{
    PCWSTR s;
    UINT n;
    return r->lpVtbl->GetLocalName(r,&s,&n) == S_OK && equals(s,n,local) &&
           r->lpVtbl->GetNamespaceUri(r,&s,&n) == S_OK && equals(s,n,ns);
}

static BOOL attribute(IXmlReader *r, PCWSTR key, WCHAR *out, UINT capacity)
{
    out[0] = 0;
    if (r->lpVtbl->MoveToAttributeByName(r, key, L"") != S_OK)
        return FALSE;
    PCWSTR text;
    UINT n;
    BOOL ok = r->lpVtbl->GetValue(r, &text, &n) == S_OK && n && n < capacity;
    if (ok) {
        memcpy(out, text, n*sizeof(WCHAR));
        out[n] = 0;
    }
    r->lpVtbl->MoveToElement(r);
    return ok;
}

static BOOL has_activation_override(IXmlReader *r, PCWSTR key)
{
    HRESULT hr = r->lpVtbl->MoveToAttributeByName(r, key, L"");
    if (hr == S_OK)
        r->lpVtbl->MoveToElement(r);
    return hr != S_FALSE;
}

static BOOL identity(IXmlReader *r, const URI_HANDLER *h)
{
    WCHAR name[52], publisher[8193], version[32], arch[16], resource[32];
    if (!attribute(r,L"Name",name,RTL_NUMBER_OF(name)) ||
        !attribute(r,L"Publisher",publisher,RTL_NUMBER_OF(publisher)) ||
        !attribute(r,L"Version",version,RTL_NUMBER_OF(version)))
        return FALSE;
    if (!attribute(r,L"ProcessorArchitecture",arch,RTL_NUMBER_OF(arch)))
        wcscpy(arch,L"neutral");
    attribute(r,L"ResourceId",resource,RTL_NUMBER_OF(resource));
    BYTE hash[32];
    if (!NT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(BYTE *)publisher,
                              wcslen(publisher)*sizeof(WCHAR),hash,sizeof(hash))))
        return FALSE;
    static const WCHAR alphabet[] = L"0123456789abcdefghjkmnpqrstvwxyz";
    WCHAR publisher_id[14];
    for (unsigned i=0;i<13;i++) {
        unsigned bit=i*5, pair=(unsigned)hash[bit/8]<<8;
        if (bit/8+1 < 8) pair |= hash[bit/8+1];
        publisher_id[i]=alphabet[(pair>>(11-bit%8))&31];
    }
    publisher_id[13]=0;
    WCHAR full[160];
    int n = _snwprintf(full, RTL_NUMBER_OF(full), L"%ls_%ls_%ls_%ls_%ls",name,version,arch,resource,publisher_id);
    return n>0 && n<(int)RTL_NUMBER_OF(full) && !_wcsicmp(full,h->full);
}

static HRESULT append(URI_HANDLERS *list, const URI_HANDLER *handler)
{
    for (UINT32 i=0;i<list->count;i++)
        if (!_wcsicmp(list->items[i].full,handler->full) && !_wcsicmp(list->items[i].app,handler->app) && !_wcsicmp(list->items[i].authority,handler->authority))
            return S_OK;
    if (list->count >= 4096) return E_OUTOFMEMORY;
    SIZE_T bytes = (list->count+1)*sizeof(*handler);
    URI_HANDLER *items = list->items ? HeapReAlloc(GetProcessHeap(),0,list->items,bytes)
                                     : HeapAlloc(GetProcessHeap(),0,bytes);
    if (!items) return E_OUTOFMEMORY;
    list->items = items;
    items[list->count++] = *handler;
    return S_OK;
}

/* Require a DNS label boundary. A parent domain is only a candidate here.
 * Its HTTPS document must also opt this package into subdomain activation. */
static BOOL declaration(PCWSTR name, const URI_ADDRESS *address, URI_HANDLER *h)
{
    BOOL wildcard = name[0] == L'*' && name[1] == L'.';
    if (wildcard) name += 2;
    SIZE_T host = wcslen(address->host), n = wcslen(name);
    if (!n || n >= RTL_NUMBER_OF(h->authority) || n > host || (wildcard && n == host) ||
        (n < host && address->host[host - n - 1] != L'.') || _wcsicmp(address->host + host - n, name))
        return FALSE;
    wcscpy(h->authority, name);
    return TRUE;
}

static HRESULT manifest(IXmlReader *r, const URI_ADDRESS *address, URI_HANDLER *h, URI_HANDLERS *list)
{
    BOOL parents[7] = {}, valid = FALSE, seen_id = FALSE, desktop = FALSE;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = r->lpVtbl->Read(r,&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        UINT d;
        if (FAILED(hr=r->lpVtbl->GetDepth(r,&d))) return hr;
        if (d >= RTL_NUMBER_OF(parents)) continue;
        parents[d] = FALSE;
        if (d && !parents[d-1]) continue;
        WCHAR value[256];
        switch (d) {
        case 0: parents[d] = node(r,L"Package",FOUNDATION); break;
        case 1:
            if (node(r,L"Identity",FOUNDATION)) {
                if (seen_id || !identity(r,h)) return S_FALSE;
                valid = seen_id = TRUE;
            }
            parents[d] = node(r,L"Applications",FOUNDATION);
            break;
        case 2:
            parents[d] = node(r,L"Application",FOUNDATION) && attribute(r,L"Id",h->app,RTL_NUMBER_OF(h->app)) && UriValidId(h->app);
            attribute(r,L"Executable",h->executable,RTL_NUMBER_OF(h->executable));
            desktop = attribute(r,L"EntryPoint",value,RTL_NUMBER_OF(value)) && !wcscmp(value,L"Windows.FullTrustApplication");
            break;
        case 3: parents[d] = node(r,L"Extensions",FOUNDATION); break;
        case 4:
            parents[d] = node(r,L"Extension",UAP3) && attribute(r,L"Category",value,RTL_NUMBER_OF(value)) &&
                         !wcscmp(value,L"windows.appUriHandler");
            /* Overrides require packaged activation even for a desktop application. */
            h->desktop=desktop;
            if (parents[d] && (has_activation_override(r, L"Executable") || has_activation_override(r, L"EntryPoint")))
                h->desktop = FALSE;
            break;
        case 5: parents[d] = node(r,L"AppUriHandler",UAP3); break;
        case 6:
            if (node(r,L"Host",UAP3) && attribute(r,L"Name",value,RTL_NUMBER_OF(value)) && declaration(value,address,h)) {
                hr = append(list,h);
                if (FAILED(hr)) return hr;
            }
        }
    }
    return FAILED(hr) ? hr : valid ? S_OK : S_FALSE;
}

HRESULT UriReadManifest(IStream *stream,const URI_ADDRESS *address,URI_HANDLER *h,URI_HANDLERS *list)
{
    STATSTG stat;
    HRESULT hr = stream->lpVtbl->Stat(stream,&stat,STATFLAG_NONAME);
    if (SUCCEEDED(hr) && stat.cbSize.QuadPart>8*1024*1024) hr=E_INVALIDARG;
    IXmlReader *reader = nullptr;
    if (SUCCEEDED(hr)) hr=CreateXmlReader(&IID_IXmlReader,(void **)&reader,nullptr);
    if (SUCCEEDED(hr)) hr=reader->lpVtbl->SetProperty(reader,XmlReaderProperty_ConformanceLevel,XmlConformanceLevel_Document);
    if (SUCCEEDED(hr)) hr=reader->lpVtbl->SetInput(reader,(IUnknown *)stream);
    if (SUCCEEDED(hr)) hr=manifest(reader,address,h,list);
    if (reader) reader->lpVtbl->Release(reader);
    return hr;
}
