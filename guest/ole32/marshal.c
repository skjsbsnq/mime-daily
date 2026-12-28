/*
 * marshaling within a process. an interface marshaled for another apartment of the same process travels as an OBJREF
 * whose standard part names the object directly, so the unmarshaled pointer is the object itself where windows would
 * build a proxy. objects implementing IMarshal, such as the free threaded marshaler, write custom OBJREFs as on windows.
 */
#include "orpc.h"

#define CO_E_OBJNOTCONNECTED ((HRESULT)0x800401FDL)
#define RPC_E_CALL_COMPLETE ((HRESULT)0x80010117L)
#define RPC_E_INVALID_OBJREF ((HRESULT)0x8001011DL)

typedef struct IMarshal IMarshal;

typedef struct IMarshalVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IMarshal *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IMarshal *);
    ULONG(STDMETHODCALLTYPE *Release)(IMarshal *);
    HRESULT(STDMETHODCALLTYPE *GetUnmarshalClass)(IMarshal *, REFIID, void *, DWORD, void *, DWORD, CLSID *);
    HRESULT(STDMETHODCALLTYPE *GetMarshalSizeMax)(IMarshal *, REFIID, void *, DWORD, void *, DWORD, DWORD *);
    HRESULT(STDMETHODCALLTYPE *MarshalInterface)(IMarshal *, IStream *, REFIID, void *, DWORD, void *, DWORD);
    HRESULT(STDMETHODCALLTYPE *UnmarshalInterface)(IMarshal *, IStream *, REFIID, void **);
    HRESULT(STDMETHODCALLTYPE *ReleaseMarshalData)(IMarshal *, IStream *);
    HRESULT(STDMETHODCALLTYPE *DisconnectObject)(IMarshal *, DWORD);
} IMarshalVtbl;

struct IMarshal {
    const IMarshalVtbl *lpVtbl;
};

static const IID IID_IMarshal = {0x00000003, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const IID IID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
static const IID IID_IAgileReference = {0xc03f6a43, 0x65a4, 0x9818, {0x98, 0x7e, 0xe0, 0xb8, 0x10, 0xd2, 0xa6, 0xf2}};
static const CLSID CLSID_StdMarshal = {0x00000017, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const CLSID CLSID_InProcFreeMarshaler = {0x0000033A, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

/* the standard part: where windows names an exporter, this names the object and how it was marshaled. */
typedef struct OBJREF_DIRECT {
    DWORD MarshalFlags;
    DWORD ProcessId;
    ULONG64 Object;
    ULONG64 Reserved[2];
} OBJREF_DIRECT;

typedef struct OBJREF_CUSTOM_HEAD {
    CLSID Unmarshaler;
    DWORD Extension;
    DWORD Size;
} OBJREF_CUSTOM_HEAD;

static HRESULT write_all(IStream *stream, const void *data, ULONG size)
{
    ULONG done = 0;
    HRESULT hr = stream->lpVtbl->Write(stream, data, size, &done);
    return FAILED(hr) ? hr : done == size ? S_OK : STG_E_MEDIUMFULL;
}

static HRESULT read_all(IStream *stream, void *data, ULONG size)
{
    ULONG done = 0;
    HRESULT hr = stream->lpVtbl->Read(stream, data, size, &done);
    return FAILED(hr) ? hr : done == size ? S_OK : STG_E_READFAULT;
}

/* ------------------------------------------------------------------ free threaded marshaler */

/*
 * in process, the marshaler writes the object pointer itself so every apartment calls the object directly. other
 * contexts get standard marshaling, as on windows.
 */
typedef struct FTM {
    IMarshal Marshal;
    IUnknown Inner;
    IUnknown *Outer;
    LONG Refs;
} FTM;

typedef struct FTM_DATA {
    DWORD Flags;
    DWORD Reserved;
    ULONG64 Object;
    GUID Check;
} FTM_DATA;

static const GUID g_ftm_check = {0x4d494d45, 0x4654, 0x4d31, {0x6d, 0x69, 0x6d, 0x65, 0x66, 0x74, 0x6d, 0x31}};

static HRESULT marshal_standard(IStream *stream, REFIID iid, IUnknown *object, DWORD destination, DWORD flags);

static FTM *ftm_from_marshal(IMarshal *m)
{
    return CONTAINING_RECORD(m, FTM, Marshal);
}

static HRESULT STDMETHODCALLTYPE ftm_inner_qi(IUnknown *self, REFIID iid, void **out)
{
    FTM *f = CONTAINING_RECORD(self, FTM, Inner);
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown))
        *out = &f->Inner;
    else if (IsEqualGUID(iid, &IID_IMarshal))
        *out = &f->Marshal;
    else {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ((IUnknown *)*out)->lpVtbl->AddRef((IUnknown *)*out);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE ftm_inner_add_ref(IUnknown *self)
{
    return InterlockedIncrement(&CONTAINING_RECORD(self, FTM, Inner)->Refs);
}

static ULONG STDMETHODCALLTYPE ftm_inner_release(IUnknown *self)
{
    FTM *f = CONTAINING_RECORD(self, FTM, Inner);
    ULONG refs = InterlockedDecrement(&f->Refs);
    if (!refs)
        OleFree(f);
    return refs;
}

static const IUnknownVtbl g_ftm_inner_vtbl = {ftm_inner_qi, ftm_inner_add_ref, ftm_inner_release};

static HRESULT STDMETHODCALLTYPE ftm_qi(IMarshal *self, REFIID iid, void **out)
{
    FTM *f = ftm_from_marshal(self);
    return f->Outer->lpVtbl->QueryInterface(f->Outer, iid, out);
}

static ULONG STDMETHODCALLTYPE ftm_add_ref(IMarshal *self)
{
    FTM *f = ftm_from_marshal(self);
    return f->Outer->lpVtbl->AddRef(f->Outer);
}

static ULONG STDMETHODCALLTYPE ftm_release(IMarshal *self)
{
    FTM *f = ftm_from_marshal(self);
    return f->Outer->lpVtbl->Release(f->Outer);
}

static HRESULT STDMETHODCALLTYPE ftm_get_unmarshal_class(IMarshal *self, REFIID iid, void *object, DWORD context,
                                                          void *reserved, DWORD flags, CLSID *clsid)
{
    if (!clsid)
        return E_POINTER;
    *clsid = context == MSHCTX_INPROC || context == MSHCTX_CROSSCTX ? CLSID_InProcFreeMarshaler : CLSID_StdMarshal;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ftm_get_marshal_size_max(IMarshal *self, REFIID iid, void *object, DWORD context,
                                                           void *reserved, DWORD flags, DWORD *size)
{
    if (!size)
        return E_POINTER;
    if (context != MSHCTX_INPROC && context != MSHCTX_CROSSCTX) {
        IUnknown *unknown = object ? object : ftm_from_marshal(self)->Outer;
        return OrpcMarshalSizeMax(size, iid, unknown, context, flags);
    }
    *size = sizeof(FTM_DATA);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ftm_marshal_interface(IMarshal *self, IStream *stream, REFIID iid, void *object,
                                                       DWORD context, void *reserved, DWORD flags)
{
    IUnknown *target = object ? object : ftm_from_marshal(self)->Outer;
    if (context != MSHCTX_INPROC && context != MSHCTX_CROSSCTX)
        return marshal_standard(stream, iid, target, context, flags);
    IUnknown *unknown;
    HRESULT hr = target->lpVtbl->QueryInterface(target, iid, (void **)&unknown);
    if (FAILED(hr))
        return hr;
    FTM_DATA data = {flags, 0, (ULONG64)(ULONG_PTR)unknown, g_ftm_check};
    hr = write_all(stream, &data, sizeof(data));
    if (FAILED(hr) || flags == MSHLFLAGS_TABLEWEAK)
        unknown->lpVtbl->Release(unknown);
    return hr;
}

static HRESULT ftm_read(IStream *stream, FTM_DATA *data)
{
    HRESULT hr = read_all(stream, data, sizeof(*data));
    if (SUCCEEDED(hr) && !IsEqualGUID(&data->Check, &g_ftm_check))
        hr = E_UNEXPECTED;
    return hr;
}

static HRESULT STDMETHODCALLTYPE ftm_unmarshal_interface(IMarshal *self, IStream *stream, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    FTM_DATA data;
    HRESULT hr = ftm_read(stream, &data);
    if (FAILED(hr))
        return hr;
    IUnknown *unknown = (IUnknown *)(ULONG_PTR)data.Object;
    hr = unknown->lpVtbl->QueryInterface(unknown, iid, out);
    if (data.Flags == MSHLFLAGS_NORMAL)
        unknown->lpVtbl->Release(unknown);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ftm_release_marshal_data(IMarshal *self, IStream *stream)
{
    FTM_DATA data;
    HRESULT hr = ftm_read(stream, &data);
    if (SUCCEEDED(hr) && data.Flags != MSHLFLAGS_TABLEWEAK)
        ((IUnknown *)(ULONG_PTR)data.Object)->lpVtbl->Release((IUnknown *)(ULONG_PTR)data.Object);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ftm_disconnect_object(IMarshal *self, DWORD reserved)
{
    return S_OK;
}

static const IMarshalVtbl g_ftm_vtbl = {
    ftm_qi,
    ftm_add_ref,
    ftm_release,
    ftm_get_unmarshal_class,
    ftm_get_marshal_size_max,
    ftm_marshal_interface,
    ftm_unmarshal_interface,
    ftm_release_marshal_data,
    ftm_disconnect_object,
};

static FTM *new_ftm(IUnknown *outer)
{
    FTM *f = OleAllocZero(sizeof(*f));
    if (!f)
        return nullptr;
    f->Marshal.lpVtbl = &g_ftm_vtbl;
    f->Inner.lpVtbl = &g_ftm_inner_vtbl;
    f->Outer = outer ? outer : &f->Inner;
    f->Refs = 1;
    return f;
}

WINOLEAPI HRESULT WINAPI CoCreateFreeThreadedMarshaler(IUnknown *outer, IUnknown **result)
{
    if (!result)
        return E_INVALIDARG;
    FTM *f = new_ftm(outer);
    *result = f ? &f->Inner : nullptr;
    return f ? S_OK : E_OUTOFMEMORY;
}

/* the free threaded and standard unmarshalers are built in. */
WINOLEAPI HRESULT WINAPI CoGetStandardMarshal(REFIID iid, IUnknown *object, DWORD destination, void *context,
                                              DWORD flags, IMarshal **marshal);
static HRESULT unmarshaler(REFCLSID clsid, IMarshal **out)
{
    if (IsEqualGUID(clsid, &CLSID_InProcFreeMarshaler)) {
        FTM *f = new_ftm(nullptr);
        if (!f)
            return E_OUTOFMEMORY;
        *out = &f->Marshal;
        return S_OK;
    }
    if (IsEqualGUID(clsid, &CLSID_StdMarshal))
        return CoGetStandardMarshal(&IID_IUnknown, nullptr, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL, out);
    return CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, &IID_IMarshal, (void **)out);
}

/* ------------------------------------------------------------------ OBJREFs */

static HRESULT marshal_standard(IStream *stream, REFIID iid, IUnknown *object, DWORD destination, DWORD flags)
{
    IUnknown *unknown;
    HRESULT hr = object->lpVtbl->QueryInterface(object, iid, (void **)&unknown);
    if (FAILED(hr))
        return hr;
    /*
     * outside the process the object is served over rpc through the interface's stub, so an interface without one
     * cannot be marshaled: a raw pointer means nothing to the other process and would hold the object forever.
     */
    if (destination != MSHCTX_INPROC) {
        hr = OrpcMarshal(stream, iid, unknown, destination, flags);
        unknown->lpVtbl->Release(unknown);
        return hr == E_NOINTERFACE ? REGDB_E_IIDNOTREG : hr;
    }
    OBJREF_HEAD head = {OBJREF_SIGNATURE, OBJREF_MIME_DIRECT, *iid};
    OBJREF_DIRECT direct = {flags, GetCurrentProcessId(), (ULONG64)(ULONG_PTR)unknown, {}};
    hr = write_all(stream, &head, sizeof(head));
    if (SUCCEEDED(hr))
        hr = write_all(stream, &direct, sizeof(direct));
    if (FAILED(hr) || flags == MSHLFLAGS_TABLEWEAK)
        unknown->lpVtbl->Release(unknown);
    return hr;
}

static IMarshal *custom_marshal(IUnknown *object)
{
    IMarshal *marshal = nullptr;
    if (FAILED(object->lpVtbl->QueryInterface(object, &IID_IMarshal, (void **)&marshal)))
        return nullptr;
    return marshal;
}

/* ------------------------------------------------------------------ the standard marshaler */

/*
 * the marshaler that goes with an object that has none of its own: it writes the OBJREF of the object as
 * CoMarshalInterface does, and reads one as CoUnmarshalInterface does. programs ask for it to marshal by hand, or to
 * have their own marshaler stand in for it.
 */
typedef struct STDMARSHAL {
    IMarshal Marshal;
    LONG Refs;
    IUnknown *Object;
} STDMARSHAL;

static HRESULT STDMETHODCALLTYPE std_qi(IMarshal *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IMarshal)) {
        *out = self;
        InterlockedIncrement(&CONTAINING_RECORD(self, STDMARSHAL, Marshal)->Refs);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE std_add_ref(IMarshal *self)
{
    return InterlockedIncrement(&CONTAINING_RECORD(self, STDMARSHAL, Marshal)->Refs);
}

static ULONG STDMETHODCALLTYPE std_release(IMarshal *self)
{
    STDMARSHAL *m = CONTAINING_RECORD(self, STDMARSHAL, Marshal);
    ULONG refs = InterlockedDecrement(&m->Refs);
    if (!refs) {
        if (m->Object)
            m->Object->lpVtbl->Release(m->Object);
        OleFree(m);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE std_unmarshal_class(IMarshal *self, REFIID iid, void *object, DWORD destination,
                                                     void *context, DWORD flags, CLSID *clsid)
{
    if (!clsid)
        return E_POINTER;
    *clsid = CLSID_StdMarshal;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_size_max(IMarshal *self, REFIID iid, void *object, DWORD destination, void *context,
                                              DWORD flags, DWORD *size)
{
    STDMARSHAL *m = CONTAINING_RECORD(self, STDMARSHAL, Marshal);
    IUnknown *unknown = object ? object : m->Object;
    if (!size)
        return E_POINTER;
    *size = sizeof(OBJREF_HEAD) + sizeof(OBJREF_DIRECT);
    if (unknown && destination != MSHCTX_INPROC) {
        ULONG standard;
        if (SUCCEEDED(OrpcMarshalSizeMax(&standard, iid, unknown, destination, flags)) && standard > *size)
            *size = standard;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_marshal(IMarshal *self, IStream *stream, REFIID iid, void *object, DWORD destination,
                                             void *context, DWORD flags)
{
    STDMARSHAL *m = CONTAINING_RECORD(self, STDMARSHAL, Marshal);
    IUnknown *unknown = object ? object : m->Object;
    if (!stream || !unknown)
        return E_INVALIDARG;
    return marshal_standard(stream, iid, unknown, destination, flags);
}

static HRESULT STDMETHODCALLTYPE std_unmarshal(IMarshal *self, IStream *stream, REFIID iid, void **out)
{
    return CoUnmarshalInterface(stream, iid, out);
}

static HRESULT STDMETHODCALLTYPE std_release_data(IMarshal *self, IStream *stream)
{
    return CoReleaseMarshalData(stream);
}

static HRESULT STDMETHODCALLTYPE std_disconnect(IMarshal *self, DWORD reserved)
{
    return S_OK;
}

static const IMarshalVtbl g_std_vtbl = {std_qi,        std_add_ref,   std_release,    std_unmarshal_class,
                                        std_size_max,  std_marshal,   std_unmarshal,  std_release_data,
                                        std_disconnect};

WINOLEAPI HRESULT WINAPI CoGetStandardMarshal(REFIID iid, IUnknown *object, DWORD destination, void *context,
                                              DWORD flags, IMarshal **marshal)
{
    if (!marshal)
        return E_POINTER;
    *marshal = nullptr;
    STDMARSHAL *m = OleAllocZero(sizeof(*m));
    if (!m)
        return E_OUTOFMEMORY;
    memset(m, 0, sizeof(*m));
    m->Marshal.lpVtbl = &g_std_vtbl;
    m->Refs = 1;
    if (object) {
        HRESULT hr = object->lpVtbl->QueryInterface(object, &IID_IUnknown, (void **)&m->Object);
        if (FAILED(hr)) {
            OleFree(m);
            return hr;
        }
    }
    *marshal = &m->Marshal;
    return S_OK;
}

WINOLEAPI HRESULT WINAPI CoGetMarshalSizeMax(ULONG *size, REFIID iid, IUnknown *object, DWORD destination,
                                             void *context, DWORD flags)
{
    if (!size)
        return E_POINTER;
    *size = 0;
    if (!object)
        return E_INVALIDARG;
    IMarshal *marshal = custom_marshal(object);
    if (marshal) {
        CLSID clsid;
        DWORD custom = 0;
        HRESULT hr = marshal->lpVtbl->GetUnmarshalClass(marshal, iid, object, destination, context, flags, &clsid);
        if (SUCCEEDED(hr) && IsEqualGUID(&clsid, &CLSID_StdMarshal)) {
            marshal->lpVtbl->Release(marshal);
        } else {
            if (SUCCEEDED(hr))
                hr = marshal->lpVtbl->GetMarshalSizeMax(marshal, iid, object, destination, context, flags, &custom);
            marshal->lpVtbl->Release(marshal);
            if (SUCCEEDED(hr)) {
                *size = sizeof(OBJREF_HEAD) + sizeof(OBJREF_CUSTOM_HEAD) + custom;
                return S_OK;
            }
        }
    }
    *size = sizeof(OBJREF_HEAD) + sizeof(OBJREF_DIRECT);
    if (destination != MSHCTX_INPROC) {
        ULONG standard;
        if (SUCCEEDED(OrpcMarshalSizeMax(&standard, iid, object, destination, flags)) && standard > *size)
            *size = standard;
    }
    return S_OK;
}

WINOLEAPI HRESULT WINAPI CoMarshalInterface(IStream *stream, REFIID iid, IUnknown *object, DWORD destination,
                                            void *context, DWORD flags)
{
    if (!stream || !object || !iid)
        return E_INVALIDARG;
    HRESULT hr = OleCheckApartment();
    if (FAILED(hr))
        return hr;
    IMarshal *marshal = custom_marshal(object);
    if (marshal) {
        CLSID clsid;
        DWORD size = 0;
        hr = marshal->lpVtbl->GetUnmarshalClass(marshal, iid, object, destination, context, flags, &clsid);
        if (SUCCEEDED(hr) && IsEqualGUID(&clsid, &CLSID_StdMarshal)) {
            marshal->lpVtbl->Release(marshal);
            return marshal_standard(stream, iid, object, destination, flags);
        }
        if (SUCCEEDED(hr))
            hr = marshal->lpVtbl->GetMarshalSizeMax(marshal, iid, object, destination, context, flags, &size);
        if (SUCCEEDED(hr)) {
            OBJREF_HEAD head = {OBJREF_SIGNATURE, OBJREF_CUSTOM, *iid};
            OBJREF_CUSTOM_HEAD custom = {clsid, 0, size};
            hr = write_all(stream, &head, sizeof(head));
            if (SUCCEEDED(hr))
                hr = write_all(stream, &custom, sizeof(custom));
            if (SUCCEEDED(hr))
                hr = marshal->lpVtbl->MarshalInterface(marshal, stream, iid, object, destination, context, flags);
            marshal->lpVtbl->Release(marshal);
            return hr;
        }
        marshal->lpVtbl->Release(marshal);
    }
    return marshal_standard(stream, iid, object, destination, flags);
}

static HRESULT read_objref(IStream *stream, OBJREF_HEAD *head)
{
    HRESULT hr = read_all(stream, head, sizeof(*head));
    if (FAILED(hr))
        return hr;
    if (head->Signature != OBJREF_SIGNATURE ||
        (head->Flags != OBJREF_STANDARD && head->Flags != OBJREF_CUSTOM && head->Flags != OBJREF_MIME_DIRECT))
        return RPC_E_INVALID_OBJREF;
    /* Never activate a caller-supplied marshaler or dereference its private
     * address in a strong-policy service's inbound ORPC call. */
    if (head->Flags != OBJREF_STANDARD && OleStrongUnmarshal()) {
        OLE_THREAD *t = OleThreadState(FALSE);
        if (t && t->OrpcCall)
            return RPC_E_INVALID_OBJREF;
    }
    return S_OK;
}

WINOLEAPI HRESULT WINAPI CoUnmarshalInterface(IStream *stream, REFIID iid, void **result)
{
    if (!result)
        return E_POINTER;
    *result = nullptr;
    if (!stream || !iid)
        return E_INVALIDARG;
    HRESULT hr = OleCheckApartment();
    if (FAILED(hr))
        return hr;
    OBJREF_HEAD head;
    hr = read_objref(stream, &head);
    if (FAILED(hr))
        return hr;
    REFIID wanted = IsEqualGUID(iid, &GUID_NULL) ? &head.Iid : iid;
    if (head.Flags == OBJREF_CUSTOM) {
        OBJREF_CUSTOM_HEAD custom;
        IMarshal *marshal;
        hr = read_all(stream, &custom, sizeof(custom));
        if (SUCCEEDED(hr))
            hr = unmarshaler(&custom.Unmarshaler, &marshal);
        if (FAILED(hr))
            return hr;
        hr = marshal->lpVtbl->UnmarshalInterface(marshal, stream, wanted, result);
        marshal->lpVtbl->Release(marshal);
        return hr;
    }
    if (head.Flags == OBJREF_STANDARD)
        return OrpcUnmarshalAfterHead(stream, &head, wanted, result);
    OBJREF_DIRECT direct;
    hr = read_all(stream, &direct, sizeof(direct));
    if (FAILED(hr))
        return hr;
    if (direct.ProcessId != GetCurrentProcessId())
        return CO_E_OBJNOTCONNECTED;
    IUnknown *unknown = (IUnknown *)(ULONG_PTR)direct.Object;
    hr = unknown->lpVtbl->QueryInterface(unknown, wanted, result);
    if (direct.MarshalFlags == MSHLFLAGS_NORMAL)
        unknown->lpVtbl->Release(unknown);
    return hr;
}

WINOLEAPI HRESULT WINAPI CoReleaseMarshalData(IStream *stream)
{
    if (!stream)
        return E_INVALIDARG;
    OBJREF_HEAD head;
    HRESULT hr = read_objref(stream, &head);
    if (FAILED(hr))
        return hr;
    if (head.Flags == OBJREF_CUSTOM) {
        OBJREF_CUSTOM_HEAD custom;
        IMarshal *marshal;
        hr = read_all(stream, &custom, sizeof(custom));
        if (SUCCEEDED(hr))
            hr = unmarshaler(&custom.Unmarshaler, &marshal);
        if (FAILED(hr))
            return hr;
        hr = marshal->lpVtbl->ReleaseMarshalData(marshal, stream);
        marshal->lpVtbl->Release(marshal);
        return hr;
    }
    if (head.Flags == OBJREF_STANDARD)
        return OrpcReleaseMarshalData(stream);
    OBJREF_DIRECT direct;
    hr = read_all(stream, &direct, sizeof(direct));
    if (FAILED(hr))
        return hr;
    if (direct.ProcessId != GetCurrentProcessId())
        return CO_E_OBJNOTCONNECTED;
    if (direct.MarshalFlags != MSHLFLAGS_TABLEWEAK)
        ((IUnknown *)(ULONG_PTR)direct.Object)->lpVtbl->Release((IUnknown *)(ULONG_PTR)direct.Object);
    return S_OK;
}

WINOLEAPI HRESULT WINAPI CoMarshalInterThreadInterfaceInStream(REFIID iid, IUnknown *object, IStream **stream)
{
    if (!stream)
        return E_INVALIDARG;
    *stream = nullptr;
    IStream *s;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &s);
    if (FAILED(hr))
        return hr;
    hr = CoMarshalInterface(s, iid, object, MSHCTX_INPROC, nullptr, MSHLFLAGS_NORMAL);
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        s->lpVtbl->Seek(s, zero, 0, nullptr);
        *stream = s;
    } else {
        s->lpVtbl->Release(s);
    }
    return hr;
}

WINOLEAPI HRESULT WINAPI CoGetInterfaceAndReleaseStream(IStream *stream, REFIID iid, void **result)
{
    if (!stream)
        return E_INVALIDARG;
    HRESULT hr = CoUnmarshalInterface(stream, iid, result);
    stream->lpVtbl->Release(stream);
    return hr;
}

/* ------------------------------------------------------------------ agile references */

typedef struct IAgileReference IAgileReference;

typedef struct IAgileReferenceVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAgileReference *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IAgileReference *);
    ULONG(STDMETHODCALLTYPE *Release)(IAgileReference *);
    HRESULT(STDMETHODCALLTYPE *Resolve)(IAgileReference *, REFIID, void **);
} IAgileReferenceVtbl;

struct IAgileReference {
    const IAgileReferenceVtbl *lpVtbl;
};


typedef struct AGILE_REF {
    IAgileReference Interface;
    LONG Refs;
    IUnknown *Object;
    IStream *Stream;
    APARTMENT *Origin;
} AGILE_REF;

static HRESULT STDMETHODCALLTYPE agile_qi(IAgileReference *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IAgileReference) &&
        !IsEqualIID(iid, &IID_IAgileObject))
        return E_NOINTERFACE;
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE agile_add_ref(IAgileReference *self)
{
    return InterlockedIncrement(&((AGILE_REF *)self)->Refs);
}

static ULONG STDMETHODCALLTYPE agile_release(IAgileReference *self)
{
    AGILE_REF *reference = (AGILE_REF *)self;
    ULONG refs = InterlockedDecrement(&reference->Refs);
    if (!refs) {
        if (reference->Object)
            reference->Object->lpVtbl->Release(reference->Object);
        if (reference->Stream) {
            LARGE_INTEGER zero = {};
            reference->Stream->lpVtbl->Seek(reference->Stream, zero, STREAM_SEEK_SET, nullptr);
            CoReleaseMarshalData(reference->Stream);
            reference->Stream->lpVtbl->Release(reference->Stream);
        }
        OleFree(reference);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE agile_resolve(IAgileReference *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    AGILE_REF *reference = (AGILE_REF *)self;
    if (reference->Object)
        return reference->Object->lpVtbl->QueryInterface(reference->Object, iid, out);
    if (reference->Origin && reference->Origin->Dead)
        return RPC_E_DISCONNECTED_HR;
    IStream *clone = nullptr;
    HRESULT hr = reference->Stream->lpVtbl->Clone(reference->Stream, &clone);
    if (FAILED(hr))
        return hr;
    LARGE_INTEGER zero = {};
    hr = clone->lpVtbl->Seek(clone, zero, STREAM_SEEK_SET, nullptr);
    if (SUCCEEDED(hr))
        hr = CoUnmarshalInterface(clone, iid, out);
    clone->lpVtbl->Release(clone);
    return hr;
}

static const IAgileReferenceVtbl g_agile_vtbl = {agile_qi, agile_add_ref, agile_release, agile_resolve};

static HRESULT marshal_agile_reference(AGILE_REF *reference, REFIID iid, IUnknown *object, IUnknown *held)
{
    const DWORD flags = MSHLFLAGS_TABLESTRONG;
    IStream *stream = reference->Stream;
    IMarshal *custom = custom_marshal(object);
    if (custom) {
        const DWORD destination = MSHCTX_INPROC;
        CLSID clsid;
        HRESULT hr = custom->lpVtbl->GetUnmarshalClass(custom, iid, held, destination, nullptr, flags, &clsid);
        if (FAILED(hr) || !IsEqualGUID(&clsid, &CLSID_StdMarshal)) {
            DWORD size = 0;
            if (SUCCEEDED(hr))
                hr = custom->lpVtbl->GetMarshalSizeMax(custom, iid, held, destination, nullptr, flags, &size);
            if (SUCCEEDED(hr)) {
                OBJREF_HEAD head = {OBJREF_SIGNATURE, OBJREF_CUSTOM, *iid};
                OBJREF_CUSTOM_HEAD payload = {clsid, 0, size};
                hr = write_all(stream, &head, sizeof(head));
                if (SUCCEEDED(hr))
                    hr = write_all(stream, &payload, sizeof(payload));
                if (SUCCEEDED(hr))
                    hr = custom->lpVtbl->MarshalInterface(custom, stream, iid, held, destination, nullptr, flags);
            }
            custom->lpVtbl->Release(custom);
            return hr;
        }
        custom->lpVtbl->Release(custom);
    }
    reference->Origin = OrpcCurrentApartment();
    return OrpcMarshal(stream, iid, held, MSHCTX_LOCAL, flags);
}

WINOLEAPI HRESULT WINAPI RoGetAgileReference(DWORD options, REFIID iid, IUnknown *object, IAgileReference **result)
{
    if (!result)
        return E_POINTER;
    *result = nullptr;
    if (options > 1 || !object || !iid)
        return E_INVALIDARG;
    HRESULT hr = OleCheckApartment();
    if (FAILED(hr))
        return hr;
    IUnknown *held = nullptr;
    hr = object->lpVtbl->QueryInterface(object, iid, (void **)&held);
    if (FAILED(hr))
        return hr;
    AGILE_REF *reference = OleAllocZero(sizeof(*reference));
    if (!reference) {
        held->lpVtbl->Release(held);
        return E_OUTOFMEMORY;
    }
    reference->Interface.lpVtbl = &g_agile_vtbl;
    reference->Refs = 1;
    IUnknown *agile = nullptr;
    if (SUCCEEDED(object->lpVtbl->QueryInterface(object, &IID_IAgileObject, (void **)&agile))) {
        agile->lpVtbl->Release(agile);
        reference->Object = held;
    } else {
        hr = CreateStreamOnHGlobal(nullptr, TRUE, &reference->Stream);
        if (SUCCEEDED(hr))
            hr = marshal_agile_reference(reference, iid, object, held);
        held->lpVtbl->Release(held);
    }
    if (FAILED(hr)) {
        if (reference->Stream)
            reference->Stream->lpVtbl->Release(reference->Stream);
        OleFree(reference);
        return hr;
    }
    *result = &reference->Interface;
    return S_OK;
}

/* ------------------------------------------------------------------ global interface table */

/*
 * each registration is table strong marshal data in its own stream, unmarshaled again by every get. cookies count up
 * from 0x100 like windows' and are not reused.
 */
typedef struct IGlobalInterfaceTable IGlobalInterfaceTable;

typedef struct IGlobalInterfaceTableVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IGlobalInterfaceTable *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IGlobalInterfaceTable *);
    ULONG(STDMETHODCALLTYPE *Release)(IGlobalInterfaceTable *);
    HRESULT(STDMETHODCALLTYPE *RegisterInterfaceInGlobal)(IGlobalInterfaceTable *, IUnknown *, REFIID, DWORD *);
    HRESULT(STDMETHODCALLTYPE *RevokeInterfaceFromGlobal)(IGlobalInterfaceTable *, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetInterfaceFromGlobal)(IGlobalInterfaceTable *, DWORD, REFIID, void **);
} IGlobalInterfaceTableVtbl;

struct IGlobalInterfaceTable {
    const IGlobalInterfaceTableVtbl *lpVtbl;
};

static const CLSID CLSID_StdGlobalInterfaceTable_ = {0x00000323, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const IID IID_IGlobalInterfaceTable_ = {0x00000146, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

typedef struct GIT_ENTRY {
    struct GIT_ENTRY *Next;
    LONG Refs;
    DWORD Cookie;
    IStream *Stream;
} GIT_ENTRY;

static SRWLOCK g_git_lock = SRWLOCK_INIT;
static GIT_ENTRY *g_git_entries;
static DWORD g_git_next = 0x100;

static HRESULT STDMETHODCALLTYPE git_qi(IGlobalInterfaceTable *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IGlobalInterfaceTable_) ||
        IsEqualGUID(iid, &IID_IAgileObject)) {
        *out = self;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE git_add_ref(IGlobalInterfaceTable *self)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE git_release(IGlobalInterfaceTable *self)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE git_register(IGlobalInterfaceTable *self, IUnknown *object, REFIID iid, DWORD *cookie)
{
    if (!cookie)
        return E_INVALIDARG;
    *cookie = 0;
    if (!object || !iid)
        return E_INVALIDARG;
    GIT_ENTRY *e = OleAllocZero(sizeof(*e));
    if (!e)
        return E_OUTOFMEMORY;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &e->Stream);
    if (SUCCEEDED(hr))
        hr = CoMarshalInterface(e->Stream, iid, object, MSHCTX_INPROC, nullptr, MSHLFLAGS_TABLESTRONG);
    if (FAILED(hr)) {
        if (e->Stream)
            e->Stream->lpVtbl->Release(e->Stream);
        OleFree(e);
        return hr;
    }
    e->Refs = 1;
    AcquireSRWLockExclusive(&g_git_lock);
    e->Cookie = g_git_next++;
    e->Next = g_git_entries;
    g_git_entries = e;
    *cookie = e->Cookie;
    ReleaseSRWLockExclusive(&g_git_lock);
    return S_OK;
}

static void git_entry_release(GIT_ENTRY *e)
{
    if (InterlockedDecrement(&e->Refs))
        return;
    LARGE_INTEGER zero = {};
    e->Stream->lpVtbl->Seek(e->Stream, zero, STREAM_SEEK_SET, nullptr);
    CoReleaseMarshalData(e->Stream);
    e->Stream->lpVtbl->Release(e->Stream);
    OleFree(e);
}

static HRESULT STDMETHODCALLTYPE git_revoke(IGlobalInterfaceTable *self, DWORD cookie)
{
    AcquireSRWLockExclusive(&g_git_lock);
    GIT_ENTRY **link = &g_git_entries;
    while (*link && (*link)->Cookie != cookie)
        link = &(*link)->Next;
    GIT_ENTRY *e = *link;
    if (e)
        *link = e->Next;
    ReleaseSRWLockExclusive(&g_git_lock);
    if (!e)
        return E_INVALIDARG;
    git_entry_release(e);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE git_get(IGlobalInterfaceTable *self, DWORD cookie, REFIID iid, void **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    /* A clone retains the bytes. Pin the table marshal as well until unmarshal returns. */
    AcquireSRWLockShared(&g_git_lock);
    GIT_ENTRY *e = g_git_entries;
    while (e && e->Cookie != cookie)
        e = e->Next;
    if (e)
        InterlockedIncrement(&e->Refs);
    ReleaseSRWLockShared(&g_git_lock);
    if (!e)
        return E_INVALIDARG;
    IStream *clone;
    HRESULT hr = e->Stream->lpVtbl->Clone(e->Stream, &clone);
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        hr = clone->lpVtbl->Seek(clone, zero, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(hr))
            hr = CoUnmarshalInterface(clone, iid, out);
        clone->lpVtbl->Release(clone);
    }
    git_entry_release(e);
    return hr;
}

static const IGlobalInterfaceTableVtbl g_git_vtbl = {git_qi, git_add_ref, git_release, git_register, git_revoke, git_get};
static IGlobalInterfaceTable g_git = {&g_git_vtbl};

static HRESULT STDMETHODCALLTYPE gitf_query(IClassFactory *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IClassFactory)) {
        *out = self;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE gitf_add_ref(IClassFactory *self)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE gitf_release(IClassFactory *self)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE gitf_create(IClassFactory *self, IUnknown *outer, REFIID iid, void **out)
{
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return git_qi(&g_git, iid, out);
}

static HRESULT STDMETHODCALLTYPE gitf_lock(IClassFactory *self, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_gitf_vtbl = {gitf_query, gitf_add_ref, gitf_release, gitf_create, gitf_lock};
static IClassFactory g_gitf = {&g_gitf_vtbl};

BOOL OleGitClassObject(REFCLSID clsid, REFIID iid, void **object, HRESULT *hr)
{
    if (!IsEqualGUID(clsid, &CLSID_StdGlobalInterfaceTable_))
        return FALSE;
    *hr = gitf_query(&g_gitf, iid, object);
    return TRUE;
}

/* ------------------------------------------------------------------ servers */

static LONG g_server_refs;

/* the last release suspends the local server's class objects. */
WINOLEAPI ULONG WINAPI CoAddRefServerProcess(void)
{
    return (ULONG)InterlockedIncrement(&g_server_refs);
}

WINOLEAPI ULONG WINAPI CoReleaseServerProcess(void)
{
    LONG refs = InterlockedDecrement(&g_server_refs);
    if (refs < 0) {
        InterlockedIncrement(&g_server_refs);
        return 0;
    }
    return (ULONG)refs;
}

WINOLEAPI HRESULT WINAPI CoResumeClassObjects(void)
{
    OleLocalServersResume();
    return S_OK;
}

WINOLEAPI HRESULT WINAPI CoSuspendClassObjects(void)
{
    return S_OK;
}

/* the object CoSwitchCallContext set, or RPC_E_CALL_COMPLETE. */
WINOLEAPI HRESULT WINAPI CoGetCallContext(REFIID iid, void **context)
{
    if (!context)
        return E_INVALIDARG;
    *context = nullptr;
    OLE_THREAD *t = OleThreadState(FALSE);
    if (!t || !t->CallContext)
        return RPC_E_CALL_COMPLETE;
    return t->CallContext->lpVtbl->QueryInterface(t->CallContext, iid, context);
}

/* only a proxy has a server process to allow, a direct pointer has none. */
WINOLEAPI HRESULT WINAPI CoAllowSetForegroundWindow(IUnknown *object, void *reserved)
{
    if (reserved || !object)
        return E_INVALIDARG;
    return E_NOINTERFACE;
}

/* ------------------------------------------------------------------ proxy and stub classes */

/*
 * a class registered with CoRegisterPSClsid in this process wins over the interface's ProxyStubClsid32 in the
 * registry. nothing here marshals through these, the answer only serves programs that ask. an interface with nothing
 * registered gives REGDB_E_IIDNOTREG.
 */
#define PS_MAX 128

static struct {
    IID Interface;
    CLSID Class;
} g_ps_table[PS_MAX];
static ULONG g_ps_count;
static SRWLOCK g_ps_lock = SRWLOCK_INIT;

WINOLEAPI HRESULT WINAPI CoRegisterPSClsid(REFIID iid, REFCLSID clsid)
{
    if (!iid || !clsid)
        return E_INVALIDARG;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&g_ps_lock);
    ULONG i;
    for (i = 0; i < g_ps_count; i++)
        if (IsEqualIID(&g_ps_table[i].Interface, iid))
            break;
    if (i == g_ps_count && g_ps_count == PS_MAX) {
        hr = E_OUTOFMEMORY;
    } else {
        g_ps_table[i].Interface = *iid;
        g_ps_table[i].Class = *clsid;
        if (i == g_ps_count)
            g_ps_count++;
    }
    ReleaseSRWLockExclusive(&g_ps_lock);
    return hr;
}

WINOLEAPI HRESULT WINAPI CoGetPSClsid(REFIID iid, CLSID *clsid)
{
    if (!iid || !clsid)
        return E_INVALIDARG;
    AcquireSRWLockShared(&g_ps_lock);
    for (ULONG i = 0; i < g_ps_count; i++) {
        if (IsEqualIID(&g_ps_table[i].Interface, iid)) {
            *clsid = g_ps_table[i].Class;
            ReleaseSRWLockShared(&g_ps_lock);
            return S_OK;
        }
    }
    ReleaseSRWLockShared(&g_ps_lock);
    if (OrpcBuiltinClass(iid, clsid))
        return S_OK;
    WCHAR path[96], text[64];
    wcscpy(path, L"Interface\\");
    OleFormatGuid(iid, path + 10);
    wcscat(path, L"\\ProxyStubClsid32");
    DWORD size = sizeof(text);
    if (!RegGetValueW(HKEY_CLASSES_ROOT, path, nullptr, RRF_RT_REG_SZ, nullptr, text, &size) && OleParseGuid(text, clsid))
        return S_OK;
    /* automation interfaces have classes the system registers itself, so they need no registration here. */
    return OrpcAutomationClass(iid, clsid) ? S_OK : REGDB_E_IIDNOTREG;
}
