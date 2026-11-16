/* NetworkListManager's adapter enumeration, backed by IP Helper's host snapshot.
 * NCSI internet classification, network profiles and change subscriptions are
 * unavailable: explicitly reject them instead of inventing an online state. */
#include "ole32_private.h"
#include <mime/win32/iphlpapi.h>

typedef struct Snap { LONG refs; HMODULE module; PMIB_IF_TABLE2 table; void (WINAPI *free_table)(PVOID); } Snap;
typedef struct Obj { const void *const *vt; LONG refs; ULONG kind, index; Snap *snap; } Obj;
static const GUID clsid = {0xdcb00c01,0x570f,0x4a9b,{0x8d,0x69,0x19,0x9f,0xdb,0xa5,0x72,0x3b}};
static GUID iid_for(ULONG kind) { GUID g=clsid;g.Data1=kind==0?0xdcb00000:kind==1?0xdcb00006:0xdcb00005;return g; }
static ULONG STDMETHODCALLTYPE add(Obj *o) { return InterlockedIncrement(&o->refs); }
static void snap_release(Snap *s) { if(s && !InterlockedDecrement(&s->refs)){s->free_table(s->table);FreeLibrary(s->module);HeapFree(GetProcessHeap(),0,s);} }
static ULONG STDMETHODCALLTYPE release(Obj *o) { ULONG n=InterlockedDecrement(&o->refs);if(!n){snap_release(o->snap);HeapFree(GetProcessHeap(),0,o);}return n; }
static HRESULT STDMETHODCALLTYPE query(Obj *o, REFIID iid, void **out) {
 if(!out)return E_POINTER;*out=nullptr;if(!iid)return E_INVALIDARG;
 GUID own=iid_for(o->kind);
 static const GUID dispatch={0x00020400,0,0,{0xc0,0,0,0,0,0,0,0x46}};
 if(!IsEqualGUID(iid,&IID_IUnknown)&&!IsEqualGUID(iid,&dispatch)&&!IsEqualGUID(iid,&own))return E_NOINTERFACE;
 *out=o;add(o);return S_OK;
}
static HRESULT STDMETHODCALLTYPE type_count(Obj *o,UINT *n){if(!n)return E_POINTER;*n=0;return S_OK;}
static HRESULT STDMETHODCALLTYPE type_info(Obj *o,UINT n,LCID l,void **out){if(!out)return E_POINTER;*out=nullptr;return E_NOTIMPL;}
static HRESULT STDMETHODCALLTYPE names(Obj *o,REFIID iid,LPOLESTR *n,UINT count,LCID l,DISPID *ids){return E_NOTIMPL;}
static HRESULT STDMETHODCALLTYPE invoke(Obj *o,DISPID id,REFIID iid,LCID l,WORD flags,DISPPARAMS *p,VARIANT *v,EXCEPINFO *e,UINT *a){return E_NOTIMPL;}
static HRESULT unavailable_out(void **p){if(!p)return E_POINTER;*p=nullptr;return E_NOTIMPL;}
static HRESULT STDMETHODCALLTYPE object_out(Obj *o,void **p){return unavailable_out(p);}
static HRESULT STDMETHODCALLTYPE guid_out(Obj *o,GUID id,void **p){return unavailable_out(p);}
static HRESULT STDMETHODCALLTYPE networks(Obj *o,DWORD f,void **p){return unavailable_out(p);}
static HRESULT STDMETHODCALLTYPE internet(Obj *o,VARIANT_BOOL *v){if(!v)return E_POINTER;return E_NOTIMPL;}
static HRESULT STDMETHODCALLTYPE connectivity(Obj *o,DWORD *v){if(!v)return E_POINTER;return E_NOTIMPL;}
static HRESULT STDMETHODCALLTYPE domain(Obj *o,DWORD *v){if(!v)return E_POINTER;return E_NOTIMPL;}
static HRESULT snapshot(Snap **out) {
 *out=nullptr;HMODULE m=LoadLibraryW(L"iphlpapi.dll");if(!m)return HRESULT_FROM_WIN32(GetLastError());
 DWORD (WINAPI *get)(PMIB_IF_TABLE2*)=(void*)GetProcAddress(m,"GetIfTable2");
 void (WINAPI *free_table)(PVOID)=(void*)GetProcAddress(m,"FreeMibTable");
 if(!get||!free_table){FreeLibrary(m);return E_NOTIMPL;}
 Snap *s=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*s));if(!s){FreeLibrary(m);return E_OUTOFMEMORY;}
 DWORD e=get(&s->table);if(e){HeapFree(GetProcessHeap(),0,s);FreeLibrary(m);return HRESULT_FROM_WIN32(e);}
 s->refs=1;s->module=m;s->free_table=free_table;*out=s;return S_OK;
}
static const void *const manager_vt[14];
static const void *const enum_vt[12];
static const void *const connection_vt[14];
static Obj *make(ULONG kind,Snap *s,ULONG index) {
 Obj *o=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*o));if(!o)return nullptr;
 o->vt=kind==0?manager_vt:kind==1?enum_vt:connection_vt;o->refs=1;o->kind=kind;o->snap=s;o->index=index;
 if(s)InterlockedIncrement(&s->refs);return o;
}
static GUID connection_id(GUID a){a.Data1^=0x4d494d45;return a;}
static HRESULT STDMETHODCALLTYPE get_id(Obj *o,GUID *g){if(!g)return E_POINTER;*g=connection_id(o->snap->table->Table[o->index].InterfaceGuid);return S_OK;}
static HRESULT STDMETHODCALLTYPE adapter_id(Obj *o,GUID *g){if(!g)return E_POINTER;*g=o->snap->table->Table[o->index].InterfaceGuid;return S_OK;}
static HRESULT STDMETHODCALLTYPE connected(Obj *o,VARIANT_BOOL *v) {
 if(!v)return E_POINTER;Snap *s;HRESULT hr=snapshot(&s);if(FAILED(hr))return hr;
 *v=0;GUID wanted={0};if(o->kind==2)wanted=o->snap->table->Table[o->index].InterfaceGuid;
 for(ULONG i=0;i<s->table->NumEntries;i++){MIB_IF_ROW2 *r=&s->table->Table[i];if(r->Type!=24 && r->OperStatus==IfOperStatusUp && (o->kind==0||IsEqualGUID(&wanted,&r->InterfaceGuid))){*v=(VARIANT_BOOL)-1;break;}}
 snap_release(s);return S_OK;
}
static HRESULT STDMETHODCALLTYPE next(Obj *o,ULONG n,Obj **items,ULONG *fetched) {
 if(!items||(!fetched&&n!=1))return E_POINTER;if(fetched)*fetched=0;
 ULONG done=0;while(done<n && o->index<o->snap->table->NumEntries){ULONG i=o->index++;if(o->snap->table->Table[i].Type==24)continue;Obj *c=make(2,o->snap,i);if(!c){for(ULONG j=0;j<done;j++){release(items[j]);items[j]=nullptr;}return E_OUTOFMEMORY;}items[done++]=c;}
 if(done<n)items[done]=nullptr;if(fetched)*fetched=done;return done==n?S_OK:S_FALSE;
}
static HRESULT STDMETHODCALLTYPE skip(Obj *o,ULONG n){ULONG done=0;while(done<n&&o->index<o->snap->table->NumEntries){if(o->snap->table->Table[o->index++].Type!=24)done++;}return done==n?S_OK:S_FALSE;}
static HRESULT STDMETHODCALLTYPE reset(Obj *o){o->index=0;return S_OK;}
static HRESULT STDMETHODCALLTYPE clone(Obj *o,Obj **out){if(!out)return E_POINTER;*out=make(1,o->snap,o->index);return *out?S_OK:E_OUTOFMEMORY;}
static HRESULT STDMETHODCALLTYPE get_connections(Obj *o,Obj **out){if(!out)return E_POINTER;*out=nullptr;Snap *s;HRESULT hr=snapshot(&s);if(FAILED(hr))return hr;*out=make(1,s,0);snap_release(s);return *out?S_OK:E_OUTOFMEMORY;}
static HRESULT STDMETHODCALLTYPE get_connection(Obj *o,GUID id,Obj **out){
 if(!out)return E_POINTER;*out=nullptr;Snap *s;HRESULT hr=snapshot(&s);if(FAILED(hr))return hr;
 for(ULONG i=0;i<s->table->NumEntries;i++){GUID g=connection_id(s->table->Table[i].InterfaceGuid);if(s->table->Table[i].Type!=24&&IsEqualGUID(&g,&id)){*out=make(2,s,i);break;}}
 snap_release(s);return *out?S_OK:HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
#define DISPATCH (void*)query,(void*)add,(void*)release,(void*)type_count,(void*)type_info,(void*)names,(void*)invoke
static const void *const manager_vt[]={DISPATCH,(void*)networks,(void*)guid_out,(void*)get_connections,(void*)get_connection,(void*)internet,(void*)connected,(void*)connectivity};
static const void *const enum_vt[]={DISPATCH,(void*)object_out,(void*)next,(void*)skip,(void*)reset,(void*)clone};
static const void *const connection_vt[]={DISPATCH,(void*)object_out,(void*)internet,(void*)connected,(void*)connectivity,(void*)get_id,(void*)adapter_id,(void*)domain};
static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *f,REFIID iid,void **out){if(!out)return E_POINTER;*out=nullptr;if(!IsEqualGUID(iid,&IID_IUnknown)&&!IsEqualGUID(iid,&IID_IClassFactory))return E_NOINTERFACE;*out=f;return S_OK;}
static ULONG STDMETHODCALLTYPE factory_ref(IClassFactory *f){return 2;}
static HRESULT STDMETHODCALLTYPE create(IClassFactory *f,IUnknown *outer,REFIID iid,void **out){if(!out)return E_POINTER;*out=nullptr;if(outer)return CLASS_E_NOAGGREGATION;Obj *o=make(0,nullptr,0);if(!o)return E_OUTOFMEMORY;HRESULT hr=query(o,iid,out);release(o);return hr;}
static HRESULT STDMETHODCALLTYPE lock_server(IClassFactory *f,BOOL lock){return S_OK;}
static const IClassFactoryVtbl factory_vt={factory_query,factory_ref,factory_ref,create,lock_server};
static IClassFactory factory={&factory_vt};
BOOL OleNetworkListClassObject(REFCLSID c,REFIID iid,void **out,HRESULT *hr){if(!IsEqualGUID(c,&clsid))return FALSE;*hr=factory_query(&factory,iid,out);return TRUE;}
