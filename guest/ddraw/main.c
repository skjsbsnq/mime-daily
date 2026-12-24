/*
 * ddraw.dll exports: directdraw objects and clippers, display enumeration,
 * class objects for CoCreateInstance, and internal entry points other system
 * dlls once called.
 *
 * there is one display, the host's, with no guid of its own: Windows
 * enumerates it as the primary display driver and gives monitors guids only
 * on machines with several.
 */
#include "ddraw_private.h"

RTL_CRITICAL_SECTION DdLock;
HINSTANCE DdModule;
LIST_ENTRY DdObjects;
static LONG g_locks;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DdModule = instance;
        RtlInitializeCriticalSection(&DdLock);
        InitializeListHead(&DdObjects);
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ creation */

/* the guids accepted for the display: none, DDCREATE_HARDWAREONLY and DDCREATE_EMULATIONONLY. */
static BOOL our_guid(const GUID *guid)
{
    return guid == nullptr || guid == (const GUID *)DDCREATE_HARDWAREONLY ||
           guid == (const GUID *)DDCREATE_EMULATIONONLY || IsEqualGUID(guid, &GUID_NULL);
}

DDRAWAPI HRESULT WINAPI DirectDrawCreate(GUID *guid, LPDIRECTDRAW *ddraw, IUnknown *outer)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!ddraw)
        return DDERR_INVALIDPARAMS;
    *ddraw = nullptr;
    if (!our_guid(guid))
        return DDERR_INVALIDDIRECTDRAWGUID;
    return DdCreate(guid, DDV1, (void **)ddraw, TRUE);
}

/* only IDirectDraw7 is made this way; the object behaves as directx 7's. */
DDRAWAPI HRESULT WINAPI DirectDrawCreateEx(GUID *guid, LPVOID *ddraw, REFIID iid, IUnknown *outer)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!iid || !IsEqualGUID(iid, &IID_IDirectDraw7) || !ddraw)
        return DDERR_INVALIDPARAMS;
    *ddraw = nullptr;
    if (!our_guid(guid))
        return DDERR_INVALIDDIRECTDRAWGUID;
    return DdCreate(guid, DDV7, ddraw, TRUE);
}

DDRAWAPI HRESULT WINAPI DirectDrawCreateClipper(DWORD flags, LPDIRECTDRAWCLIPPER *clipper, IUnknown *outer)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!clipper)
        return DDERR_INVALIDPARAMS;
    DdEnter();
    DDCLIP *c;
    HRESULT hr = DdCreateClipper(nullptr, flags, &c, TRUE);
    *clipper = SUCCEEDED(hr) ? &c->iface : nullptr;
    return DdLeave(hr);
}

/* ------------------------------------------------------------------ enumeration */

/* only the ansi forms enumerate, the wide ones are not implemented on Windows either. */
DDRAWAPI HRESULT WINAPI DirectDrawEnumerateExA(LPDDENUMCALLBACKEXA callback, LPVOID context, DWORD flags)
{
    if (!callback || (flags & ~(DDENUM_ATTACHEDSECONDARYDEVICES | DDENUM_DETACHEDSECONDARYDEVICES |
                                DDENUM_NONDISPLAYDEVICES)))
        return DDERR_INVALIDPARAMS;
    char description[] = "Primary Display Driver", name[] = "display";
    callback(nullptr, description, name, context, nullptr);
    return DD_OK;
}

typedef struct ENUMA {
    LPDDENUMCALLBACKA callback;
    LPVOID context;
} ENUMA;

static BOOL WINAPI enum_a(GUID *guid, LPSTR description, LPSTR name, LPVOID context, HMONITOR monitor)
{
    ENUMA *e = context;
    return e->callback(guid, description, name, e->context);
}

DDRAWAPI HRESULT WINAPI DirectDrawEnumerateA(LPDDENUMCALLBACKA callback, LPVOID context)
{
    if (!callback)
        return DDERR_INVALIDPARAMS;
    ENUMA e = {callback, context};
    return DirectDrawEnumerateExA(enum_a, &e, DDENUM_NONDISPLAYDEVICES);
}

DDRAWAPI HRESULT WINAPI DirectDrawEnumerateW(LPDDENUMCALLBACKW callback, LPVOID context)
{
    return callback ? DDERR_UNSUPPORTED : DDERR_INVALIDPARAMS;
}

DDRAWAPI HRESULT WINAPI DirectDrawEnumerateExW(
  LPDDENUMCALLBACKEXW callback,
  LPVOID context,
  DWORD flags
)
{
  if (
    !callback ||
    (flags & ~(
      DDENUM_ATTACHEDSECONDARYDEVICES |
      DDENUM_DETACHEDSECONDARYDEVICES |
      DDENUM_NONDISPLAYDEVICES
    ))
  )
    return DDERR_INVALIDPARAMS;

  WCHAR description[] = L"Primary Display Driver";
  WCHAR name[] = L"display";
  callback(nullptr, description, name, context, nullptr);
  return DD_OK;
}

/* ------------------------------------------------------------------ class objects */

typedef struct FACTORY {
    IClassFactory iface;
    LONG ref;
    CLSID clsid;
} FACTORY;

static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IClassFactory)) {
        InterlockedIncrement(&CONTAINING_RECORD(This, FACTORY, iface)->ref);
        *out = This;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE factory_add_ref(IClassFactory *This)
{
    return InterlockedIncrement(&CONTAINING_RECORD(This, FACTORY, iface)->ref);
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *This)
{
    FACTORY *f = CONTAINING_RECORD(This, FACTORY, iface);
    LONG ref = InterlockedDecrement(&f->ref);
    if (!ref) {
        HeapFree(GetProcessHeap(), 0, f);
        InterlockedDecrement(&g_locks);
    }
    return ref;
}

/* objects made here are uninitialized: Initialize makes them usable. */
static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **out)
{
    FACTORY *f = CONTAINING_RECORD(This, FACTORY, iface);
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (!riid)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (IsEqualGUID(&f->clsid, &CLSID_DirectDrawClipper)) {
        DdEnter();
        DDCLIP *c;
        HRESULT hr = DdCreateClipper(nullptr, 0, &c, FALSE);
        if (SUCCEEDED(hr)) {
            hr = c->iface.lpVtbl->QueryInterface(&c->iface, riid, out);
            c->iface.lpVtbl->Release(&c->iface);
        }
        return DdLeave(hr);
    }
    void *dd;
    DWORD version = IsEqualGUID(&f->clsid, &CLSID_DirectDraw7) ? DDV7 : DDV1;
    HRESULT hr = DdCreate(nullptr, version, &dd, FALSE);
    if (FAILED(hr))
        return hr;
    IUnknown *unknown = dd;
    hr = unknown->lpVtbl->QueryInterface(unknown, riid, out);
    unknown->lpVtbl->Release(unknown);
    return hr;
}

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *This, BOOL lock)
{
    if (lock)
        InterlockedIncrement(&g_locks);
    else
        InterlockedDecrement(&g_locks);
    return S_OK;
}

static const IClassFactoryVtbl factory_vtbl = {factory_query, factory_add_ref, factory_release, factory_create,
                                               factory_lock};

static const CLSID CLSID_DirectDrawFactory2 = {0xB9DC4790, 0x4AF1, 0x11D1, {0x8C, 0x4C, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5}};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID *out)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (!clsid || !riid)
        return DDERR_INVALIDPARAMS;
    if (!IsEqualGUID(clsid, &CLSID_DirectDraw) && !IsEqualGUID(clsid, &CLSID_DirectDraw7) &&
        !IsEqualGUID(clsid, &CLSID_DirectDrawClipper) && !IsEqualGUID(clsid, &CLSID_DirectDrawFactory2))
        return E_FAIL;
    if (!IsEqualGUID(riid, &IID_IUnknown) && !IsEqualGUID(riid, &IID_IClassFactory))
        return E_NOINTERFACE;
    FACTORY *f = HeapAlloc(GetProcessHeap(), 0, sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    f->iface.lpVtbl = &factory_vtbl;
    f->ref = 1;
    f->clsid = *clsid;
    InterlockedIncrement(&g_locks);
    *out = &f->iface;
    return S_OK;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return g_locks || !IsListEmpty(&DdObjects) ? S_FALSE : S_OK;
}

/* ------------------------------------------------------------------ internal entry points */

/* the lock every directdraw call takes, which d3d once took around its own calls. */
void WINAPI AcquireDDThreadLock(void)
{
    RtlEnterCriticalSection(&DdLock);
}

void WINAPI ReleaseDDThreadLock(void)
{
    RtlLeaveCriticalSection(&DdLock);
}

typedef struct DSOUND_HOOK {
  HWND window;
  void *proc;
  DWORD pid;
} DSOUND_HOOK;

typedef struct SPECIAL_CASE {
  DDPIXELFORMAT src;
  DDPIXELFORMAT dst;
  void *fn;
  DWORD flags;
} SPECIAL_CASE;

static DSOUND_HOOK g_dsound_hooks[16];
static SPECIAL_CASE g_special_cases[32];
static UINT g_special_case_count;
static HANDLE g_ole_thunk_handle;

static DDRAW *find_ddraw_locked(void *ptr)
{
  if (!ptr)
    return nullptr;

  for (LIST_ENTRY *o = DdObjects.Flink; o != &DdObjects; o = o->Flink) {
    DDRAW *dd = CONTAINING_RECORD(o, DDRAW, links);
    if (
      ptr == dd ||
      ptr == &dd->iface1 ||
      ptr == &dd->iface2 ||
      ptr == &dd->iface4 ||
      ptr == &dd->iface7
    )
      return dd;
  }
  return nullptr;
}

static DDSURF *find_surface_locked(void *ptr)
{
  if (!ptr)
    return nullptr;

  for (LIST_ENTRY *o = DdObjects.Flink; o != &DdObjects; o = o->Flink) {
    DDRAW *dd = CONTAINING_RECORD(o, DDRAW, links);
    for (LIST_ENTRY *e = dd->surfaces.Flink; e != &dd->surfaces; e = e->Flink) {
      DDSURF *s = CONTAINING_RECORD(e, DDSURF, links);
      if (
        ptr == s ||
        ptr == &s->iface1 ||
        ptr == &s->iface2 ||
        ptr == &s->iface3 ||
        ptr == &s->iface4 ||
        ptr == &s->iface7
      )
        return s;
    }
  }
  return nullptr;
}

HRESULT WINAPI CompleteCreateSysmemSurface(void *surface)
{
  if (!surface)
    return DDERR_INVALIDPARAMS;

  DdEnter();
  DDSURF *s = find_surface_locked(surface);
  if (!s)
    return DdLeave(DDERR_INVALIDOBJECT);

  if (s->memory) {
    s->sysmem_requested = TRUE;
    return DdLeave(DD_OK);
  }

  if (!s->bytes)
    return DdLeave(DDERR_INVALIDPARAMS);

  DDMEM *mem = HeapAlloc(GetProcessHeap(), 0, sizeof(*mem));
  if (!mem)
    return DdLeave(DDERR_OUTOFMEMORY);

  BYTE *base = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, s->bytes);
  if (!base) {
    HeapFree(GetProcessHeap(), 0, mem);
    return DdLeave(DDERR_OUTOFMEMORY);
  }

  mem->ref = 1;
  mem->base = base;
  s->mem = mem;
  s->memory = base;
  s->sysmem_requested = TRUE;
  return DdLeave(DD_OK);
}

/* dp2 opcodes and payload sizes match Windows ddraw.dll. */
HRESULT WINAPI D3DParseUnknownCommand(void *command, void **next)
{
  if (!command || !next)
    return DDERR_INVALIDPARAMS;

  *next = command;
  const BYTE *p = (const BYTE *)command;
  BYTE op = p[0];
  WORD count = *(const WORD *)(p + 2);

  switch (op) {
    case 4:
    case 5:
    case 6:
    case 7:
    case 9:
    case 10:
    case 11:
    case 12:
    case 14:
      return (HRESULT)0x88760BB8;

    case 13:
      *next = (void *)(p + 4 + (SIZE_T)count * p[1]);
      return DD_OK;

    case 28:
      *next = (void *)(p + 4 + (SIZE_T)count * 16);
      return DD_OK;

    case 29:
      *next = (void *)(p + 4 + (SIZE_T)count * 8);
      return DD_OK;

    default:
      return E_FAIL;
  }
}

HRESULT WINAPI DDGetAttachedSurfaceLcl(
  void *surface,
  void *caps_in,
  void **attached
)
{
  if (!surface || !caps_in || !attached)
    return DDERR_INVALIDPARAMS;
  *attached = nullptr;

  DdEnter();
  DDSURF *s = find_surface_locked(surface);
  if (!s)
    return DdLeave(DDERR_INVALIDOBJECT);
  if (s->lost)
    return DdLeave(DDERR_SURFACELOST);

  DDSCAPS2 want = *(const DDSCAPS2 *)caps_in;
  for (LIST_ENTRY *e = s->attached.Flink; e != &s->attached; e = e->Flink) {
    DDSURF *a = CONTAINING_RECORD(e, DDATTACH, links)->surface;
    const DDSCAPS2 *c = &a->desc.ddsCaps;
    BOOL any =
      (want.dwCaps & c->dwCaps) ||
      (want.dwCaps2 & c->dwCaps2) ||
      (want.dwCaps3 & c->dwCaps3) ||
      (want.dwCaps4 & c->dwCaps4);
    BOOL all =
      (want.dwCaps & c->dwCaps) == want.dwCaps &&
      (want.dwCaps2 & c->dwCaps2) == want.dwCaps2 &&
      (want.dwCaps3 & c->dwCaps3) == want.dwCaps3 &&
      (want.dwCaps4 & c->dwCaps4) == want.dwCaps4;
    if (any && all) {
      *attached = a;
      return DdLeave(DD_OK);
    }
  }
  return DdLeave(DDERR_NOTFOUND);
}

HRESULT WINAPI DDInternalLock(void *surface, void **bits)
{
  if (bits)
    *bits = nullptr;
  if (!surface)
    return DDERR_INVALIDPARAMS;

  DdEnter();
  DDSURF *s = find_surface_locked(surface);
  if (!s)
    return DdLeave(DDERR_INVALIDOBJECT);
  if (s->lost || !s->memory)
    return DdLeave(DDERR_SURFACELOST);
  if (s->usage)
    return DdLeave(DDERR_SURFACEBUSY);

  DdSurfSync(s);
  s->usage++;
  if (bits)
    *bits = s->memory;
  return DdLeave(DD_OK);
}

HRESULT WINAPI DDInternalUnlock(void *surface)
{
  if (!surface)
    return DDERR_INVALIDPARAMS;

  DdEnter();
  DDSURF *s = find_surface_locked(surface);
  if (!s)
    return DdLeave(DDERR_INVALIDOBJECT);
  if (!s->usage)
    return DdLeave(DDERR_NOTLOCKED);

  s->usage--;
  if (s->uniqueness) {
    s->uniqueness++;
    if (!s->uniqueness)
      s->uniqueness = 1;
  }

  RECT full = {0, 0, (LONG)s->desc.dwWidth, (LONG)s->desc.dwHeight};
  DdSurfWritten(s, &full);
  return DdLeave(s->lost ? DDERR_SURFACELOST : DD_OK);
}

HRESULT WINAPI DSoundHelp(HWND window, void *proc, DWORD pid)
{
  if (!window)
    return DDERR_INVALIDPARAMS;
  if (!pid)
    pid = GetCurrentProcessId();

  DdEnter();
  UINT free_slot = RTL_NUMBER_OF(g_dsound_hooks);
  for (UINT i = 0; i < RTL_NUMBER_OF(g_dsound_hooks); i++) {
    DSOUND_HOOK *h = &g_dsound_hooks[i];
    if (h->window == window && h->pid == pid) {
      if (!proc) {
        h->window = nullptr;
        h->proc = nullptr;
        h->pid = 0;
      }
      else {
        h->proc = proc;
      }
      return DdLeave(DD_OK);
    }
    if (!h->window && free_slot == RTL_NUMBER_OF(g_dsound_hooks))
      free_slot = i;
  }

  if (!proc)
    return DdLeave(DD_OK);

  if (free_slot == RTL_NUMBER_OF(g_dsound_hooks))
    return DdLeave(DDERR_OUTOFMEMORY);

  g_dsound_hooks[free_slot] = (DSOUND_HOOK){window, proc, pid};
  return DdLeave(DD_OK);
}

void *WINAPI GetDDSurfaceLocal(void *ddraw, DWORD handle, void *is_new)
{
  if (is_new)
    *(BOOL *)is_new = FALSE;
  if (!ddraw || !handle)
    return nullptr;

  DdEnter();
  DDRAW *dd = find_ddraw_locked(ddraw);
  DDSURF *found = nullptr;
  if (dd) {
    DWORD idx = 1;
    for (
      LIST_ENTRY *e = dd->surfaces.Flink;
      e != &dd->surfaces;
      e = e->Flink, idx++
    ) {
      DDSURF *s = CONTAINING_RECORD(e, DDSURF, links);
      if (idx == handle || (DWORD)(ULONG_PTR)s == handle) {
        found = s;
        break;
      }
    }
  }
  DdLeave(DD_OK);
  return found;
}

ULONG_PTR WINAPI GetOLEThunkData(int index)
{
  switch (index) {
    case 1:
      return (ULONG_PTR)__atomic_load_n(&g_locks, __ATOMIC_ACQUIRE);

    case 2: {
      DdEnter();
      ULONG_PTR first = IsListEmpty(&DdObjects)
        ? 0
        : (ULONG_PTR)CONTAINING_RECORD(DdObjects.Flink, DDRAW, links);
      DdLeave(DD_OK);
      return first;
    }

    case 3:
      return (ULONG_PTR)DdModule;

    case 4:
      return 0;

    case 5:
      return (ULONG_PTR)(void *)AcquireDDThreadLock;

    case 6: {
      HANDLE h = __atomic_exchange_n(
        &g_ole_thunk_handle,
        nullptr,
        __ATOMIC_ACQ_REL
      );
      if (h)
        CloseHandle(h);
      return 0;
    }

    default:
      return 0;
  }
}

/* the surface an IDirectDrawSurface dc belongs to, as IDirectDraw4::GetSurfaceFromDC finds it. */
HRESULT WINAPI GetSurfaceFromDC(HDC dc, LPDIRECTDRAWSURFACE *surface, HDC *device)
{
    if (!surface)
        return DDERR_INVALIDPARAMS;
    *surface = nullptr;
    DdEnter();
    for (LIST_ENTRY *o = DdObjects.Flink; o != &DdObjects; o = o->Flink) {
        DDRAW *dd = CONTAINING_RECORD(o, DDRAW, links);
        for (LIST_ENTRY *e = dd->surfaces.Flink; e != &dd->surfaces; e = e->Flink) {
            DDSURF *s = CONTAINING_RECORD(e, DDSURF, links);
            if (s->dc && s->dc == dc) {
                *surface = &s->iface1;
                DdSurfAddRef(s, &s->ref1);
                if (device)
                    *device = nullptr;
                return DdLeave(DD_OK);
            }
        }
    }
    return DdLeave(DDERR_NOTFOUND);
}

HRESULT WINAPI RegisterSpecialCase(
  const DDPIXELFORMAT *src,
  const DDPIXELFORMAT *dst,
  void *fn,
  DWORD flags
)
{
  if (!src || !dst || !fn)
    return DDERR_INVALIDPARAMS;
  if (
    src->dwSize != sizeof(DDPIXELFORMAT) ||
    dst->dwSize != sizeof(DDPIXELFORMAT)
  )
    return DDERR_INVALIDPIXELFORMAT;

  DdEnter();
  for (UINT i = 0; i < g_special_case_count; i++) {
    SPECIAL_CASE *sc = &g_special_cases[i];
    if (
      !memcmp(&sc->src, src, sizeof(*src)) &&
      !memcmp(&sc->dst, dst, sizeof(*dst))
    ) {
      sc->fn = fn;
      sc->flags = flags;
      return DdLeave(DD_OK);
    }
  }

  if (g_special_case_count >= RTL_NUMBER_OF(g_special_cases))
    return DdLeave(DDERR_OUTOFMEMORY);

  g_special_cases[g_special_case_count++] =
    (SPECIAL_CASE){*src, *dst, fn, flags};
  return DdLeave(DD_OK);
}

/* shims from the Windows application compatibility database, which mime has none of. */
HRESULT WINAPI SetAppCompatData(DWORD index, DWORD data)
{
    return index > 12 ? DDERR_INVALIDPARAMS : DD_OK;
}
