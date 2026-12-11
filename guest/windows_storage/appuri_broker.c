#include "appuri.h"
#include <mime/win32/objidl.h>
#include <mime/win32/shldisp.h>

/* Broker and query are stateless. Their by-value proxies perform discovery with
 * the receiving caller's effective token. Only immutable strings cross the wire
 * for a view. No path, process handle or launch authority is serialized. */
enum KIND { BROKER=1, QUERY, VIEW, DECODER };
typedef struct OBJECT OBJECT;
typedef struct { void *const *vt; OBJECT *owner; } IFACE;
typedef struct { HSTRING host, progid; } PAIR;
struct OBJECT {
    IFACE main, marshal, activation;
    LONG refs;
    enum KIND kind;
    BOOL can_activate;
    UINT32 count;
    PAIR *items;
};
static void *const broker_methods[], *const query_methods[], *const view_methods[], *const marshal_methods[], *const activation_methods[];
static const IID marshal_iid={3,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static REFIID main_iid(enum KIND kind)
{
    switch (kind) {
    case BROKER: return &IID_AppUriBroker;
    case QUERY: return &IID_AppUriQuery;
    case VIEW: return &IID_AppUriView;
    default: return &marshal_iid;
    }
}

static BOOL value_iid(enum KIND kind, REFIID iid)
{
    return IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, main_iid(kind)) ||
           (kind == BROKER && IsEqualIID(iid, &IID_IServiceProvider)) ||
           ((kind == QUERY || kind == VIEW) && IsEqualIID(iid, &IID_IInspectable));
}

static OBJECT *create(enum KIND kind, UINT32 count)
{
    OBJECT *o=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*o));
    if (!o) return nullptr;
    if (count && !(o->items=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,count*sizeof(PAIR)))) {
        HeapFree(GetProcessHeap(),0,o);
        return nullptr;
    }
    o->refs=1;
    o->count=count;
    o->kind=kind;
    o->main=(IFACE){kind==BROKER ? broker_methods : kind==QUERY ? query_methods : kind==VIEW ? view_methods : marshal_methods,o};
    o->marshal=(IFACE){marshal_methods,o};
    o->activation=(IFACE){activation_methods,o};
    return o;
}

static ULONG STDMETHODCALLTYPE addref(IFACE *self) { return InterlockedIncrement(&self->owner->refs); }
static ULONG STDMETHODCALLTYPE release(IFACE *self)
{
    OBJECT *o=self->owner;
    ULONG refs=InterlockedDecrement(&o->refs);
    if (!refs) {
        for (UINT32 i=0;i<o->count;i++) {
            WindowsDeleteString(o->items[i].host);
            WindowsDeleteString(o->items[i].progid);
        }
        if (o->items) HeapFree(GetProcessHeap(),0,o->items);
        HeapFree(GetProcessHeap(),0,o);
    }
    return refs;
}
static HRESULT STDMETHODCALLTYPE qi(IFACE *self,REFIID iid,void **out)
{
    if (!out) return E_POINTER;
    *out=nullptr;
    OBJECT *o=self->owner;
    if (value_iid(o->kind, iid)) *out=&o->main;
    else if (IsEqualIID(iid,&marshal_iid)) *out=&o->marshal;
    else if (o->can_activate && IsEqualIID(iid,&IID_MimeUriActivation)) *out=&o->activation;
    else return E_NOINTERFACE;
    addref(self);
    return S_OK;
}
static HRESULT make(enum KIND kind,REFIID iid,void **out)
{
    OBJECT *o=create(kind,0);
    if (!o) return E_OUTOFMEMORY;
    o->can_activate = kind == BROKER;
    HRESULT hr=qi(&o->main,iid,out);
    release(&o->main);
    return hr;
}
HRESULT UriBrokerCreate(IUnknown *outer,REFIID iid,void **out)
{
    return outer ? CLASS_E_NOAGGREGATION : make(BROKER,iid,out);
}
HRESULT UriMarshalCreate(IUnknown *outer,REFIID iid,void **out)
{
    return outer ? CLASS_E_NOAGGREGATION : make(DECODER,iid,out);
}
static HRESULT STDMETHODCALLTYPE service(IFACE *self,REFGUID sid,REFIID iid,void **out)
{
    if (!out) return E_POINTER;
    *out=nullptr;
    return sid && IsEqualGUID(sid,&SID_AppUriQuery) ? make(QUERY,iid,out) : E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE activate(IFACE *self, PCWSTR url, PCWSTR progid)
{ return UriActivate(url, progid, nullptr); }
static HRESULT STDMETHODCALLTYPE activate_with_process(IFACE *self, PCWSTR url, PCWSTR progid, HANDLE *process)
{ return UriActivate(url, progid, process); }
static HRESULT STDMETHODCALLTYPE iids(IFACE *self,ULONG *count,IID **out)
{
    if (!count || !out) return E_POINTER;
    *count=0;
    *out=CoTaskMemAlloc(sizeof(IID));
    if (!*out) return E_OUTOFMEMORY;
    **out=*main_iid(self->owner->kind);
    *count=1;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE class_name(IFACE *self,HSTRING *out)
{
    PCWSTR name=self->owner->kind==QUERY ? L"Mime.AppUriHandlerQuery" : L"Mime.AppUriHandlerView";
    return WindowsCreateString(name,wcslen(name),out);
}
static HRESULT STDMETHODCALLTYPE trust(IFACE *self,TrustLevel *out)
{
    if (!out) return E_POINTER;
    *out=BaseTrust;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE find_handlers(IFACE *self,HSTRING url,HSTRING user,void **out)
{
    if (!out) return E_POINTER;
    *out=nullptr;
    UINT32 n,m;
    PCWSTR address=WindowsGetStringRawBuffer(url,&n), sid=WindowsGetStringRawBuffer(user,&m);
    if (wcslen(address)!=n || wcslen(sid)!=m) return E_INVALIDARG;
    URI_HANDLERS result={};
    HRESULT hr=UriDiscover(address,sid,TRUE,&result);
    if (FAILED(hr)) return hr;
    OBJECT *view=create(VIEW,result.count);
    if (!view) hr=E_OUTOFMEMORY;
    for (UINT32 i=0;SUCCEEDED(hr) && i<result.count;i++) {
        URI_HANDLER *h=&result.items[i];
        hr=WindowsCreateString(h->host,wcslen(h->host),&view->items[i].host);
        if (SUCCEEDED(hr)) hr=WindowsCreateString(h->progid,wcslen(h->progid),&view->items[i].progid);
    }
    UriClear(&result);
    if (SUCCEEDED(hr)) *out=&view->main;
    else if (view) release(&view->main);
    return hr;
}
static HRESULT STDMETHODCALLTYPE get_at(IFACE *self,UINT32 index,PAIR *out)
{
    if (!out) return E_POINTER;
    *out=(PAIR){};
    if (index>=self->owner->count) return E_BOUNDS;
    PAIR *p=&self->owner->items[index];
    HRESULT hr=WindowsDuplicateString(p->host,&out->host);
    if (SUCCEEDED(hr)) hr=WindowsDuplicateString(p->progid,&out->progid);
    if (FAILED(hr)) { WindowsDeleteString(out->host); *out=(PAIR){}; }
    return hr;
}
static HRESULT STDMETHODCALLTYPE size(IFACE *self,UINT32 *out)
{
    if (!out) return E_POINTER;
    *out=self->owner->count;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE index_of(IFACE *self,PAIR value,UINT32 *index,BOOLEAN *found)
{
    if (!index || !found) return E_POINTER;
    *index=0; *found=FALSE;
    for (UINT32 i=0;i<self->owner->count;i++) {
        INT32 a,b;
        WindowsCompareStringOrdinal(value.host,self->owner->items[i].host,&a);
        WindowsCompareStringOrdinal(value.progid,self->owner->items[i].progid,&b);
        if (!a && !b) { *index=i; *found=TRUE; break; }
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE many(IFACE *self,UINT32 start,UINT32 capacity,PAIR *items,UINT32 *actual)
{
    if (!actual || (capacity && !items)) return E_POINTER;
    *actual=0;
    if (start>self->owner->count) return E_BOUNDS;
    while (*actual<capacity && start+*actual<self->owner->count) {
        HRESULT hr=get_at(self,start+*actual,&items[*actual]);
        if (FAILED(hr)) {
            while (*actual) { PAIR *p=&items[--*actual]; WindowsDeleteString(p->host); WindowsDeleteString(p->progid); *p=(PAIR){}; }
            return hr;
        }
        ++*actual;
    }
    return S_OK;
}

/* Other private service operations have distinct x86 stack layouts. */
static HRESULT STDMETHODCALLTYPE other2(IFACE *self,HSTRING a,HSTRING b,void **out)
{ if (!out) return E_POINTER; *out=nullptr; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other3(IFACE *self,HSTRING a,HSTRING b,HSTRING c,void **out)
{ if (!out) return E_POINTER; *out=nullptr; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other_choice(IFACE *self,HSTRING a,HSTRING b,HSTRING c,BOOLEAN d,HSTRING *x,HSTRING *y)
{ if (!x || !y) return E_POINTER; *x=*y=nullptr; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other_list(IFACE *self,HSTRING a,HSTRING b,HSTRING c,BOOLEAN d,void **out)
{ if (!out) return E_POINTER; *out=nullptr; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other_bool(IFACE *self,HSTRING a,HSTRING b,BOOLEAN *out)
{ if (!out) return E_POINTER; *out=FALSE; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other_async(IFACE *self,HSTRING a,HSTRING b,void *c,INT_PTR d,void **out)
{ if (!out) return E_POINTER; *out=nullptr; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE other_set(IFACE *self,HSTRING a,void *b) { return E_NOTIMPL; }

static void *const broker_methods[]={qi,addref,release,service};
static void *const activation_methods[]={qi,addref,release,activate,activate_with_process};
static void *const query_methods[]={qi,addref,release,iids,class_name,trust,other2,other2,other2,other3,
    other_choice,other_list,other_bool,other2,find_handlers,other_bool,other_async,other_set};
static void *const view_methods[]={qi,addref,release,iids,class_name,trust,get_at,size,index_of,many};

/* Wire v1 is three little-endian uint32 fields followed by length-prefixed UTF-16.
 * The protocol has no native-sized fields or transferable object references. */
typedef struct { UINT32 version,kind,count; } WIRE;
static HRESULT transfer(IStream *s,void *p,ULONG bytes,BOOL write)
{
    ULONG n=0;
    HRESULT hr=write ? s->lpVtbl->Write(s,p,bytes,&n) : s->lpVtbl->Read(s,p,bytes,&n);
    return FAILED(hr) ? hr : n==bytes ? S_OK : write ? STG_E_WRITEFAULT : STG_E_READFAULT;
}

/* The recipient may perform its own queries. It cannot activate through a
 * broker reconstructed from a marshaled reference, even under IUnknown. */
static HRESULT marshal_context(IFACE *self, REFIID iid, DWORD dest)
{
    if (self->owner->kind == DECODER || dest == MSHCTX_DIFFERENTMACHINE)
        return E_ACCESSDENIED;
    return iid && value_iid(self->owner->kind, iid) ? S_OK : E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE unmarshal_class(IFACE *self,REFIID iid,void *obj,DWORD dest,void *ctx,DWORD flags,CLSID *out)
{
    if (!out) return E_POINTER;
    HRESULT hr = marshal_context(self, iid, dest);
    if (SUCCEEDED(hr))
        *out = CLSID_MimeUriMarshal;
    return hr;
}
static HRESULT STDMETHODCALLTYPE wire_size(IFACE *self,REFIID iid,void *obj,DWORD dest,void *ctx,DWORD flags,DWORD *out)
{
    if (!out) return E_POINTER;
    HRESULT hr = marshal_context(self, iid, dest);
    if (FAILED(hr))
        return hr;
    *out=sizeof(WIRE);
    for (UINT32 i=0;i<self->owner->count;i++) {
        PAIR *p=&self->owner->items[i];
        *out+=8+2*(WindowsGetStringLen(p->host)+WindowsGetStringLen(p->progid));
    }
    return S_OK;
}
static HRESULT put_string(IStream *s,HSTRING h)
{
    UINT32 n;
    PCWSTR str=WindowsGetStringRawBuffer(h,&n);
    HRESULT hr=transfer(s,&n,sizeof(n),TRUE);
    return FAILED(hr) ? hr : transfer(s,(void *)str,n*sizeof(WCHAR),TRUE);
}
static HRESULT STDMETHODCALLTYPE pack(IFACE *self,IStream *s,REFIID iid,void *obj,DWORD dest,void *ctx,DWORD flags)
{
    if (!s) return E_POINTER;
    HRESULT hr = marshal_context(self, iid, dest);
    if (FAILED(hr))
        return hr;
    WIRE head={1,self->owner->kind,self->owner->count};
    hr=transfer(s,&head,sizeof(head),TRUE);
    for (UINT32 i=0;SUCCEEDED(hr) && i<head.count;i++) {
        hr=put_string(s,self->owner->items[i].host);
        if (SUCCEEDED(hr)) hr=put_string(s,self->owner->items[i].progid);
    }
    return hr;
}
static HRESULT read_string(IStream *s,HSTRING *out,UINT32 limit)
{
    UINT32 n;
    WCHAR text[254];
    HRESULT hr=transfer(s,&n,sizeof(n),FALSE);
    if (FAILED(hr)) return hr;
    if (!n || n>limit) return E_INVALIDARG;
    hr=transfer(s,text,n*sizeof(WCHAR),FALSE);
    if (FAILED(hr)) return hr;
    for (UINT32 i=0;i<n;i++) if (!text[i]) return E_INVALIDARG;
    return out ? WindowsCreateString(text,n,out) : S_OK;
}
static HRESULT decode(IStream *s,REFIID iid,void **out)
{
    if (!s) return E_POINTER;
    WIRE head;
    HRESULT hr=transfer(s,&head,sizeof(head),FALSE);
    if (FAILED(hr)) return hr;
    if (head.version!=1 || head.kind<BROKER || head.kind>VIEW || head.count>4096 ||
        (head.kind!=VIEW && head.count)) return E_INVALIDARG;
    if (out && (!iid || !value_iid(head.kind, iid)))
        return E_NOINTERFACE;
    OBJECT *o = out ? create(head.kind, head.count) : nullptr;
    if (out && !o) return E_OUTOFMEMORY;
    for (UINT32 i=0;SUCCEEDED(hr) && i<head.count;i++) {
        hr=read_string(s,o ? &o->items[i].host : nullptr,253);
        if (SUCCEEDED(hr)) hr=read_string(s,o ? &o->items[i].progid : nullptr,127);
    }
    if (o) {
        if (SUCCEEDED(hr)) hr=qi(&o->main,iid,out);
        release(&o->main);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE unpack(IFACE *self,IStream *s,REFIID iid,void **out)
{
    if (!out) return E_POINTER;
    *out=nullptr;
    return decode(s,iid,out);
}
static HRESULT STDMETHODCALLTYPE release_data(IFACE *self,IStream *s) { return decode(s,nullptr,nullptr); }
static HRESULT STDMETHODCALLTYPE disconnect(IFACE *self,DWORD reserved) { return S_OK; }
static void *const marshal_methods[]={qi,addref,release,unmarshal_class,wire_size,pack,unpack,release_data,disconnect};
