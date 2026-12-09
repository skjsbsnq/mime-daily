/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Mime BITS proxy/stub. The public vtables are BITS; method payloads are a
 * private, little-endian format shared by the x86 and x64 DLLs. ORPC still
 * supplies the channel, object identity, apartment routing, and references. */
#include <mime/win32/bits_service.h>
#include <mime/win32/rpcproxy.h>

#define PS_MAGIC 0x31535442u /* BTS1 */
#define PS_MAX_BODY (4u * 1024u * 1024u)
#define PS_MAX_REPLY (1024u * 1024u) /* qmgrsvc's GetReplyData limit */
#define PS_MAX_ENTRIES 4096u
#define PS_MAX_WCHARS 65536u         /* excluding the terminator */
#define PS_MAX_OBJREF 256u            /* Mime standard OBJREF, local binding */
#define PS_MAX_ARGS 6u
#define PS_HASH_SIZE 20u

static_assert(sizeof(ULONG) == 4 && sizeof(DWORD) == 4 && sizeof(BOOL) == 4 && sizeof(HRESULT) == 4, "scalars");
static_assert(sizeof(GUID) == 16 && sizeof(WCHAR) == 2 && sizeof(UINT64) == 8, "scalar layout");
static_assert(sizeof(BG_JOB_TYPE) == 4 && sizeof(BG_JOB_STATE) == 4 && sizeof(BG_JOB_PRIORITY) == 4 &&
                  sizeof(BG_JOB_PROXY_USAGE) == 4 && sizeof(BG_ERROR_CONTEXT) == 4 && sizeof(BG_AUTH_TARGET) == 4 &&
                  sizeof(BG_AUTH_SCHEME) == 4 && sizeof(BG_CERT_STORE_LOCATION) == 4,
              "enum layout");
static_assert(sizeof(BG_JOB_PROGRESS) == 24 && offsetof(BG_JOB_PROGRESS, FilesTotal) == 16 &&
                  offsetof(BG_JOB_PROGRESS, FilesTransferred) == 20,
              "job progress layout");
static_assert(offsetof(BG_FILE_PROGRESS, Completed) == 16 && sizeof(BG_FILE_PROGRESS) <= 24,
              "file progress layout");
static_assert(sizeof(BG_JOB_TIMES) == 24 && offsetof(BG_JOB_TIMES, ModificationTime) == 8 &&
                  offsetof(BG_JOB_TIMES, TransferCompletionTime) == 16,
              "job times layout");
static_assert(sizeof(BG_JOB_REPLY_PROGRESS) == 16 && offsetof(BG_JOB_REPLY_PROGRESS, BytesTransferred) == 8 &&
                  sizeof(BG_FILE_RANGE) == 16 && offsetof(BG_FILE_RANGE, Length) == 8,
              "reply progress and file range layout");

/* Only the IMarshal prefix used here is needed. CoGetStandardMarshal bypasses
 * caller-supplied custom marshalers, including for [in] callback parameters. */
typedef struct IMarshal IMarshal;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IMarshal *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IMarshal *);
    ULONG (STDMETHODCALLTYPE *Release)(IMarshal *);
    HRESULT (STDMETHODCALLTYPE *GetUnmarshalClass)(IMarshal *, REFIID, void *, DWORD, void *, DWORD, CLSID *);
    HRESULT (STDMETHODCALLTYPE *GetMarshalSizeMax)(IMarshal *, REFIID, void *, DWORD, void *, DWORD, DWORD *);
    HRESULT (STDMETHODCALLTYPE *MarshalInterface)(IMarshal *, IStream *, REFIID, void *, DWORD, void *, DWORD);
} PS_MARSHAL_VTBL;
struct IMarshal { const PS_MARSHAL_VTBL *lpVtbl; };
WINOLEAPI HRESULT WINAPI CoGetStandardMarshal(REFIID iid, IUnknown *object, DWORD context, void *reserved, DWORD flags,
                                              IMarshal **marshal);

typedef enum {
    PS_FIXED, PS_STRING, PS_OBJECT, PS_FILES, PS_RANGES, PS_REPLY, PS_ITEMS, PS_CREDENTIALS, PS_HASH,
} PS_KIND;

typedef struct {
    BYTE kind, out, ref, capacity;
    USHORT size, native;
    const IID *iid;
} PS_PARAM;

typedef struct {
    const BYTE *at;
    ULONG left;
    HRESULT error;
} PS_READER;

typedef struct PS_REFERENCE {
    struct PS_REFERENCE *next;
    IStream *stream;
    BOOL table;
} PS_REFERENCE;

typedef struct {
    BYTE *data;
    ULONG used, capacity;
    HRESULT error;
    PS_REFERENCE *refs;
    BOOL sensitive;
} PS_WRITER;

typedef HRESULT (*PS_METHOD)(void *, PS_READER *, PS_WRITER *);

static void ps_forget(void *data, SIZE_T size)
{
    volatile BYTE *p = data;
    while (size--)
        *p++ = 0;
}

static BYTE *ps_reserve(PS_WRITER *w, ULONG n)
{
    if (FAILED(w->error))
        return nullptr;
    if (n > PS_MAX_BODY - w->used) {
        w->error = BG_E_TOO_LARGE;
        return nullptr;
    }
    ULONG total = w->used + n;
    if (total > w->capacity) {
        ULONG cap = w->capacity ? w->capacity : 128;
        while (cap < total)
            cap *= 2;
        BYTE *data = HeapAlloc(GetProcessHeap(), 0, cap);
        if (!data) {
            w->error = E_OUTOFMEMORY;
            return nullptr;
        }
        if (w->data) {
            memcpy(data, w->data, w->used);
            if (w->sensitive)
                ps_forget(w->data, w->used);
            HeapFree(GetProcessHeap(), 0, w->data);
        }
        w->data = data;
        w->capacity = cap;
    }
    BYTE *at = w->data + w->used;
    w->used = total;
    return at;
}

static void ps_put(PS_WRITER *w, const void *data, ULONG n)
{
    if (!n || FAILED(w->error))
        return;
    if (!data) {
        w->error = E_INVALIDARG;
        return;
    }
    BYTE *at = ps_reserve(w, n);
    if (at)
        memcpy(at, data, n);
}

static void ps_put_u32(PS_WRITER *w, ULONG n)
{
    ps_put(w, &n, sizeof(n));
}

static const BYTE *ps_take(PS_READER *r, ULONG n)
{
    if (FAILED(r->error))
        return nullptr;
    if (n > r->left) {
        r->error = RPC_E_INVALID_DATA;
        return nullptr;
    }
    const BYTE *at = r->at;
    r->at += n;
    r->left -= n;
    return at;
}

static ULONG ps_u32(const void *at)
{
    ULONG n;
    memcpy(&n, at, sizeof(n));
    return n;
}

static USHORT ps_u16(const void *at)
{
    USHORT n;
    memcpy(&n, at, sizeof(n));
    return n;
}

static ULONG ps_get_u32(PS_READER *r)
{
    const BYTE *at = ps_take(r, sizeof(ULONG));
    return at ? ps_u32(at) : 0;
}

static void *ps_pointer(const void *at)
{
    void *p;
    memcpy(&p, at, sizeof(p));
    return p;
}

static void ps_store_pointer(void *at, void *p)
{
    memcpy(at, &p, sizeof(p));
}

static void *ps_alloc(PS_READER *r, SIZE_T size)
{
    void *data = CoTaskMemAlloc(size);
    if (!data)
        r->error = E_OUTOFMEMORY;
    return data;
}

static void ps_put_string(PS_WRITER *w, const WCHAR *s, ULONG limit)
{
    if (FAILED(w->error))
        return;
    ULONG n = 0;
    if (s) {
        while (n <= limit && s[n])
            ++n;
        if (n > limit) {
            w->error = BG_E_TOO_LARGE;
            return;
        }
        ++n; /* include the terminator, even for an empty non-null string */
    }
    ps_put_u32(w, n);
    ps_put(w, s, n * sizeof(WCHAR));
}

static WCHAR *ps_get_string(PS_READER *r, ULONG limit)
{
    ULONG n = ps_get_u32(r);
    if (!n)
        return nullptr;
    if (n > limit + 1) {
        r->error = RPC_E_INVALID_DATA;
        return nullptr;
    }
    ULONG bytes = n * sizeof(WCHAR);
    const BYTE *data = ps_take(r, bytes);
    if (!data)
        return nullptr;
    for (ULONG i = 0; i < n; ++i) {
        if ((ps_u16(data + i * sizeof(WCHAR)) == 0) != (i + 1 == n)) {
            r->error = RPC_E_INVALID_DATA;
            return nullptr;
        }
    }
    WCHAR *s = ps_alloc(r, bytes);
    if (s)
        memcpy(s, data, bytes);
    return s;
}

/* Validate the form and IID before handing bytes to COM. In particular, neither
 * OBJREF_CUSTOM nor OBJREF_MIME_DIRECT from an RPC peer reaches COM here. */
static BOOL ps_standard_ref(const BYTE *p, ULONG size, REFIID iid, BOOL *table)
{
    const ULONG bindings = 24 + 40; /* OBJREF header + STDOBJREF */
    if (size < bindings + 4 || size > PS_MAX_OBJREF || ps_u32(p) != 0x574F454Du || ps_u32(p + 4) != 1 ||
        memcmp(p + 8, iid, sizeof(*iid)))
        return FALSE;
    ULONG flags = ps_u32(p + 24), refs = ps_u32(p + 28);
    if ((flags != 0 && flags != 1) || (flags ? refs != 0 : refs != 5))
        return FALSE;
    ULONG n = ps_u16(p + bindings), security = ps_u16(p + bindings + 2);
    if (n * sizeof(WCHAR) != size - bindings - 4 || security < 4 || security >= n)
        return FALSE;
    /* Mime emits one ncalrpc binding, OLE followed by 16 hexadecimal digits,
     * then a string terminator, binding terminator, and empty security data. */
    const BYTE *entries = p + bindings + 4;
    if (n != 24 || security != 22 || ps_u16(entries) != 0x10 || ps_u16(entries + 2) != 'O' ||
        ps_u16(entries + 4) != 'L' || ps_u16(entries + 6) != 'E')
        return FALSE;
    for (ULONG i = 4; i < 20; ++i) {
        USHORT c = ps_u16(entries + i * sizeof(WCHAR));
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return FALSE;
    }
    for (ULONG i = 20; i < n; ++i)
        if (ps_u16(entries + i * sizeof(WCHAR)))
            return FALSE;
    *table = flags != 0;
    return TRUE;
}

static void ps_release_marshal(IStream *stream)
{
    LARGE_INTEGER zero = {0};
    if (SUCCEEDED(stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr)))
        CoReleaseMarshalData(stream);
}

static void ps_drop_writer(PS_WRITER *w, BOOL handed_off)
{
    while (w->refs) {
        PS_REFERENCE *ref = w->refs;
        w->refs = ref->next;
        if (!handed_off || ref->table)
            ps_release_marshal(ref->stream);
        ref->stream->lpVtbl->Release(ref->stream);
        HeapFree(GetProcessHeap(), 0, ref);
    }
    if (w->data) {
        if (w->sensitive)
            ps_forget(w->data, w->used);
        HeapFree(GetProcessHeap(), 0, w->data);
    }
}

static void ps_put_object(PS_WRITER *w, IUnknown *object, REFIID iid, BOOL input)
{
    if (FAILED(w->error))
        return;
    if (!object) {
        ps_put_u32(w, 0);
        return;
    }
    PS_REFERENCE *ref = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ref));
    if (!ref) {
        w->error = E_OUTOFMEMORY;
        return;
    }
    DWORD flags = input ? MSHLFLAGS_TABLESTRONG : MSHLFLAGS_NORMAL;
    IMarshal *marshal = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &ref->stream);
    if (SUCCEEDED(hr))
        hr = CoGetStandardMarshal(iid, object, MSHCTX_LOCAL, nullptr, flags, &marshal);
    if (SUCCEEDED(hr)) {
        hr = marshal->lpVtbl->MarshalInterface(marshal, ref->stream, iid, object, MSHCTX_LOCAL, nullptr, flags);
        marshal->lpVtbl->Release(marshal);
    }
    if (FAILED(hr)) {
        if (ref->stream)
            ref->stream->lpVtbl->Release(ref->stream);
        HeapFree(GetProcessHeap(), 0, ref);
        w->error = hr;
        return;
    }
    ref->next = w->refs;
    w->refs = ref; /* all subsequent failures release this pending marshal */
    LARGE_INTEGER zero = {0};
    ULARGE_INTEGER end = {0};
    BYTE blob[PS_MAX_OBJREF];
    ULONG got = 0;
    hr = ref->stream->lpVtbl->Seek(ref->stream, zero, STREAM_SEEK_END, &end);
    if (SUCCEEDED(hr) && (!end.QuadPart || end.QuadPart > sizeof(blob)))
        hr = RPC_E_INVALID_OBJREF;
    if (SUCCEEDED(hr))
        hr = ref->stream->lpVtbl->Seek(ref->stream, zero, STREAM_SEEK_SET, nullptr);
    if (SUCCEEDED(hr))
        hr = ref->stream->lpVtbl->Read(ref->stream, blob, (ULONG)end.QuadPart, &got);
    if (SUCCEEDED(hr) && (got != end.QuadPart || !ps_standard_ref(blob, got, iid, &ref->table)))
        hr = RPC_E_INVALID_OBJREF;
    if (FAILED(hr)) {
        w->error = hr;
        return;
    }
    ps_put_u32(w, got);
    ps_put(w, blob, got);
}

static IUnknown *ps_get_object(PS_READER *r, REFIID iid, BOOL input)
{
    ULONG size = ps_get_u32(r);
    if (!size)
        return nullptr;
    const BYTE *data = ps_take(r, size);
    BOOL table = FALSE;
    if (!data || !ps_standard_ref(data, size, iid, &table) || (table && !input)) {
        r->error = RPC_E_INVALID_OBJREF;
        return nullptr;
    }
    IStream *stream = nullptr;
    IUnknown *out = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (SUCCEEDED(hr)) {
        ULONG done = 0;
        hr = stream->lpVtbl->Write(stream, data, size, &done);
        if (SUCCEEDED(hr) && done != size)
            hr = E_FAIL;
        LARGE_INTEGER zero = {0};
        if (SUCCEEDED(hr))
            hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(hr))
            hr = CoUnmarshalInterface(stream, iid, (void **)&out);
        stream->lpVtbl->Release(stream);
    }
    if (FAILED(hr) || !out)
        r->error = FAILED(hr) ? hr : RPC_E_INVALID_OBJREF;
    return out;
}

static BOOL ps_auth_valid(ULONG target, ULONG scheme)
{
    return target >= BG_AUTH_TARGET_SERVER && target <= BG_AUTH_TARGET_PROXY &&
           scheme >= BG_AUTH_SCHEME_BASIC && scheme <= BG_AUTH_SCHEME_PASSPORT;
}

static void ps_put_credentials(PS_WRITER *w, const BG_AUTH_CREDENTIALS *c)
{
    if (!c || !ps_auth_valid(c->Target, c->Scheme)) {
        w->error = E_INVALIDARG;
        return;
    }
    w->sensitive = TRUE;
    ps_put_u32(w, c->Target);
    ps_put_u32(w, c->Scheme);
    ps_put_string(w, c->Credentials.Basic.UserName, 300);
    ps_put_string(w, c->Credentials.Basic.Password, PS_MAX_WCHARS);
}

static BG_AUTH_CREDENTIALS *ps_get_credentials(PS_READER *r)
{
    ULONG target = ps_get_u32(r), scheme = ps_get_u32(r);
    if (FAILED(r->error) || !ps_auth_valid(target, scheme)) {
        r->error = RPC_E_INVALID_DATA;
        return nullptr;
    }
    BG_AUTH_CREDENTIALS *c = ps_alloc(r, sizeof(*c));
    if (c) {
        c->Target = (BG_AUTH_TARGET)target;
        c->Scheme = (BG_AUTH_SCHEME)scheme;
        c->Credentials.Basic.UserName = ps_get_string(r, 300);
        c->Credentials.Basic.Password = ps_get_string(r, PS_MAX_WCHARS);
    }
    return c;
}

static void ps_drop_credentials(BG_AUTH_CREDENTIALS *c)
{
    WCHAR *pass = c->Credentials.Basic.Password;
    if (pass) {
        SIZE_T n = 0;
        while (pass[n])
            ++n;
        ps_forget(pass, (n + 1) * sizeof(WCHAR));
        CoTaskMemFree(pass);
    }
    CoTaskMemFree(c->Credentials.Basic.UserName);
    CoTaskMemFree(c);
}

static BOOL ps_enum_valid(const PS_PARAM *p, void *const *args, HRESULT result)
{
    ULONG count = ps_u32(args[p->capacity]), fetched = ps_u32(args[p->ref]);
    return count <= PS_MAX_ENTRIES && fetched <= count && result == (count == fetched ? S_OK : S_FALSE);
}

static UINT64 ps_reply_size(const void *at)
{
    UINT64 length;
    memcpy(&length, at, sizeof(length));
    return length;
}

static void ps_encode(PS_WRITER *w, const PS_PARAM *p, void *const *args, ULONG i)
{
    if (FAILED(w->error))
        return;
    if (p->kind == PS_FIXED) {
        ps_put(w, args[i], p->size);
        return;
    }
    const void *data = ps_pointer(args[i]);
    switch (p->kind) {
    case PS_STRING:
        ps_put_string(w, data, PS_MAX_WCHARS);
        break;
    case PS_OBJECT:
        ps_put_object(w, (IUnknown *)data, p->iid, !p->out);
        break;
    case PS_FILES: {
        ULONG n = ps_u32(args[p->ref]);
        if (n > PS_MAX_ENTRIES || (n && !data)) {
            w->error = E_INVALIDARG;
            break;
        }
        const BG_FILE_INFO *files = data;
        for (ULONG j = 0; j < n && SUCCEEDED(w->error); ++j) {
            ps_put_string(w, files[j].RemoteName, PS_MAX_WCHARS);
            ps_put_string(w, files[j].LocalName, PS_MAX_WCHARS);
        }
        break;
    }
    case PS_RANGES: {
        ULONG n = ps_u32(args[p->ref]);
        if (n > PS_MAX_ENTRIES)
            w->error = E_INVALIDARG;
        else
            ps_put(w, data, n * sizeof(BG_FILE_RANGE));
        break;
    }
    case PS_REPLY: {
        UINT64 n = ps_reply_size(args[p->ref]);
        if (n > PS_MAX_REPLY)
            w->error = BG_E_TOO_LARGE;
        else
            ps_put(w, data, (ULONG)n);
        break;
    }
    case PS_ITEMS: {
        ULONG n = ps_u32(args[p->ref]); /* validated by ps_reply */
        for (ULONG j = 0; j < n && SUCCEEDED(w->error); ++j) {
            IUnknown *item = ps_pointer((const BYTE *)data + j * sizeof(void *));
            if (!item)
                w->error = RPC_E_INVALID_DATA;
            else
                ps_put_object(w, item, p->iid, FALSE);
        }
        break;
    }
    case PS_CREDENTIALS:
        ps_put_credentials(w, data);
        break;
    case PS_HASH:
        ps_put_u32(w, data ? PS_HASH_SIZE : 0);
        if (data)
            ps_put(w, data, PS_HASH_SIZE);
        break;
    }
}

static void *ps_get_block(PS_READER *r, ULONG size)
{
    if (!size)
        return nullptr;
    const BYTE *src = ps_take(r, size);
    void *dst = src ? ps_alloc(r, size) : nullptr;
    if (dst)
        memcpy(dst, src, size);
    return dst;
}

static void ps_decode(PS_READER *r, const PS_PARAM *p, void *const *args, ULONG i)
{
    if (FAILED(r->error))
        return;
    void *data = nullptr;
    switch (p->kind) {
    case PS_FIXED: {
        const BYTE *src = ps_take(r, p->size);
        if (src)
            memcpy(args[i], src, p->size);
        return;
    }
    case PS_STRING:
        data = ps_get_string(r, PS_MAX_WCHARS);
        break;
    case PS_OBJECT:
        data = ps_get_object(r, p->iid, !p->out);
        break;
    case PS_FILES: {
        ULONG n = ps_u32(args[p->ref]);
        if (n > PS_MAX_ENTRIES || n > r->left / (2 * sizeof(ULONG))) {
            r->error = RPC_E_INVALID_DATA;
            break;
        }
        if (!n)
            break;
        BG_FILE_INFO *files = ps_alloc(r, n * sizeof(*files));
        data = files;
        if (files) {
            memset(files, 0, n * sizeof(*files));
            for (ULONG j = 0; j < n && SUCCEEDED(r->error); ++j) {
                files[j].RemoteName = ps_get_string(r, PS_MAX_WCHARS);
                files[j].LocalName = ps_get_string(r, PS_MAX_WCHARS);
            }
        }
        break;
    }
    case PS_RANGES: {
        ULONG n = ps_u32(args[p->ref]);
        if (n > PS_MAX_ENTRIES)
            r->error = RPC_E_INVALID_DATA;
        else
            data = ps_get_block(r, n * sizeof(BG_FILE_RANGE));
        break;
    }
    case PS_REPLY: {
        UINT64 n = ps_reply_size(args[p->ref]);
        if (n > PS_MAX_REPLY)
            r->error = RPC_E_INVALID_DATA;
        else
            data = ps_get_block(r, (ULONG)n);
        break;
    }
    case PS_ITEMS: {
        ULONG n = ps_u32(args[p->ref]), count = ps_u32(args[p->capacity]);
        if (n > count || count > PS_MAX_ENTRIES || n > r->left / sizeof(ULONG)) {
            r->error = RPC_E_INVALID_DATA;
            break;
        }
        if (!n)
            break;
        IUnknown **items = ps_alloc(r, n * sizeof(*items));
        data = items;
        if (items) {
            memset(items, 0, n * sizeof(*items));
            for (ULONG j = 0; j < n && SUCCEEDED(r->error); ++j) {
                items[j] = ps_get_object(r, p->iid, FALSE);
                if (!items[j] && SUCCEEDED(r->error))
                    r->error = RPC_E_INVALID_DATA;
            }
        }
        break;
    }
    case PS_CREDENTIALS:
        data = ps_get_credentials(r);
        break;
    case PS_HASH: {
        ULONG n = ps_get_u32(r);
        if (n && n != PS_HASH_SIZE)
            r->error = RPC_E_INVALID_DATA;
        else
            data = ps_get_block(r, n);
        break;
    }
    }
    ps_store_pointer(args[i], data);
}

static void ps_drop_args(const PS_PARAM *params, ULONG count, void *const *args, BOOL server)
{
    for (ULONG i = 0; i < count; ++i) {
        const PS_PARAM *p = &params[i];
        if (p->kind == PS_FIXED || (!server && !p->out))
            continue;
        void *data = ps_pointer(args[i]);
        if (!data)
            continue;
        if (p->kind == PS_OBJECT) {
            IUnknown *obj = data;
            obj->lpVtbl->Release(obj);
            continue;
        }
        if (p->kind == PS_CREDENTIALS) {
            ps_drop_credentials(data);
            continue;
        }
        if (p->kind == PS_FILES) {
            ULONG n = ps_u32(args[p->ref]);
            BG_FILE_INFO *files = data;
            for (ULONG j = 0; j < n; ++j) {
                CoTaskMemFree(files[j].RemoteName);
                CoTaskMemFree(files[j].LocalName);
            }
        } else if (p->kind == PS_ITEMS) {
            ULONG n = ps_u32(args[server ? p->capacity : p->ref]);
            IUnknown **items = data;
            for (ULONG j = 0; j < n; ++j)
                if (items[j])
                    items[j]->lpVtbl->Release(items[j]);
        }
        CoTaskMemFree(data);
    }
}

static HRESULT ps_request(PS_READER *r, const PS_PARAM *params, ULONG count, void *const *args)
{
    for (ULONG i = 0; i < count && SUCCEEDED(r->error); ++i)
        if (!params[i].out)
            ps_decode(r, &params[i], args, i);
    if (FAILED(r->error))
        return r->error;
    if (r->left)
        return RPC_E_INVALID_DATA;
    for (ULONG i = 0; i < count; ++i) {
        if (params[i].kind != PS_ITEMS)
            continue;
        ULONG n = ps_u32(args[params[i].capacity]);
        if (n > PS_MAX_ENTRIES)
            return RPC_E_INVALID_DATA;
        ULONG bytes = (n ? n : 1) * sizeof(void *);
        void *p = ps_alloc(r, bytes);
        if (!p)
            return r->error;
        memset(p, 0, bytes);
        ps_store_pointer(args[i], p);
    }
    return S_OK;
}

static HRESULT ps_reply(PS_WRITER *w, const PS_PARAM *params, ULONG count, void *const *args, HRESULT result)
{
    ps_put_u32(w, PS_MAGIC);
    ps_put_u32(w, (ULONG)result);
    if (SUCCEEDED(result)) {
        for (ULONG i = 0; i < count && SUCCEEDED(w->error); ++i) {
            const PS_PARAM *p = &params[i];
            if (p->kind == PS_ITEMS && !ps_enum_valid(p, args, result))
                return RPC_E_INVALID_DATA;
            if (p->out)
                ps_encode(w, p, args, i);
        }
    }
    return w->error;
}

static HRESULT ps_read_reply(PS_READER *r, const PS_PARAM *params, ULONG count, void *const *args)
{
    if (ps_get_u32(r) != PS_MAGIC)
        return RPC_E_INVALID_DATA;
    HRESULT result = (HRESULT)ps_get_u32(r);
    if (FAILED(r->error))
        return r->error;
    if (FAILED(result))
        return r->left ? RPC_E_INVALID_DATA : result;

    /* Stage all outputs until correlated fields and the whole frame are valid. */
    union { UINT64 align; BYTE bytes[24]; } values[PS_MAX_ARGS] = {0};
    void *stage[PS_MAX_ARGS];
    for (ULONG i = 0; i < count; ++i)
        stage[i] = params[i].out ? values[i].bytes : args[i];
    __try {
        for (ULONG i = 0; i < count && SUCCEEDED(r->error); ++i) {
            const PS_PARAM *p = &params[i];
            if (p->kind == PS_ITEMS && !ps_enum_valid(p, stage, result))
                r->error = RPC_E_INVALID_DATA;
            if (p->out)
                ps_decode(r, p, stage, i);
        }
        if (SUCCEEDED(r->error) && r->left)
            r->error = RPC_E_INVALID_DATA;
        if (SUCCEEDED(r->error)) {
            for (ULONG i = 0; i < count; ++i) {
                const PS_PARAM *p = &params[i];
                if (!p->out)
                    continue;
                if (p->kind == PS_FIXED) {
                    memcpy(args[i], stage[i], p->native);
                } else {
                    void *data = ps_pointer(stage[i]);
                    if (p->kind == PS_ITEMS) {
                        ULONG n = ps_u32(stage[p->ref]);
                        if (n)
                            memcpy(args[i], data, n * sizeof(void *));
                        CoTaskMemFree(data);
                    } else {
                        ps_store_pointer(args[i], data);
                    }
                    ps_store_pointer(stage[i], nullptr);
                }
            }
        }
    }
    __finally {
        ps_drop_args(params, count, stage, FALSE);
    }
    return FAILED(r->error) ? r->error : result;
}

static const MIDL_STUB_DESC ps_desc = {
    .pfnAllocate = CoTaskMemAlloc,
    .pfnFree = CoTaskMemFree,
};

static HRESULT ps_call(void *self, ULONG method, const PS_PARAM *params, ULONG count, void *const *args)
{
    if (count > PS_MAX_ARGS)
        return E_INVALIDARG;
    for (ULONG i = 0; i < count; ++i) {
        const PS_PARAM *p = &params[i];
        if (args[i] && p->out && p->kind != PS_ITEMS)
            memset(args[i], 0, p->kind == PS_FIXED ? p->native : sizeof(void *));
    }
    for (ULONG i = 0; i < count; ++i) {
        if (!args[i] || (params[i].kind == PS_ITEMS && ps_u32(args[params[i].capacity]) > PS_MAX_ENTRIES))
            return E_INVALIDARG;
    }

    PS_WRITER request = {0};
    RPC_MESSAGE msg = {0};
    MIDL_STUB_MESSAGE stub = {0};
    IRpcChannelBuffer *channel = nullptr;
    BOOL handed_off = FALSE;
    HRESULT hr;
    __try {
        ps_put_u32(&request, PS_MAGIC);
        for (ULONG i = 0; i < count; ++i)
            if (!params[i].out)
                ps_encode(&request, &params[i], args, i);
        hr = request.error;
        if (SUCCEEDED(hr)) {
            NdrProxyInitialize(self, &msg, &stub, &ps_desc, method);
            channel = stub.pRpcChannelBuffer;
            channel->lpVtbl->AddRef(channel);
            stub.BufferLength = request.used;
            NdrProxyGetBuffer(self, &stub);
            if (!stub.Buffer || msg.BufferLength < request.used)
                RpcRaiseException((ULONG)RPC_E_INVALID_DATA);
            memcpy(stub.Buffer, request.data, request.used);
            stub.Buffer += request.used;
            handed_off = TRUE;
            NdrProxySendReceive(self, &stub);
            if (!msg.Buffer || msg.BufferLength > PS_MAX_BODY) {
                hr = RPC_E_INVALID_DATA;
            } else {
                PS_READER reader = {msg.Buffer, msg.BufferLength, S_OK};
                hr = ps_read_reply(&reader, params, count, args);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = NdrProxyErrorHandler(__exception_code());
    }
    if (channel) {
        NdrProxyFreeBuffer(self, &stub);
        channel->lpVtbl->Release(channel);
    }
    ps_drop_writer(&request, handed_off);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ps_invoke(IRpcStubBuffer *self, RPCOLEMESSAGE *message, IRpcChannelBuffer *channel);

#include "mimebitsps/ps.h"

static HRESULT STDMETHODCALLTYPE ps_invoke(IRpcStubBuffer *self, RPCOLEMESSAGE *message, IRpcChannelBuffer *channel)
{
    CStdStubBuffer *s = (CStdStubBuffer *)self;
    const CInterfaceStubVtbl *vtbl = CONTAINING_RECORD(s->lpVtbl, CInterfaceStubVtbl, Vtbl);
    if (!message || !channel || !message->pvBuffer || message->cbBuffer > PS_MAX_BODY ||
        message->dataRepresentation != NDR_LOCAL_DATA_REPRESENTATION)
        return RPC_E_INVALID_DATA;
    if (!s->pvServerObject)
        return (HRESULT)0x800401FDL; /* CO_E_OBJNOTCONNECTED */
    int index;
    ULONG method = message->iMethod;
    if (method < 3 || method >= vtbl->header.DispatchTableCount || !bits_lookup(vtbl->header.piid, &index))
        return RPC_E_INVALIDMETHOD;

    PS_WRITER reply = {0};
    PS_READER reader = {message->pvBuffer, message->cbBuffer, S_OK};
    if (ps_get_u32(&reader) != PS_MAGIC)
        return RPC_E_INVALID_DATA;
    BOOL handed_off = FALSE;
    HRESULT hr;
    __try {
        hr = bits_methods[index][method](s->pvServerObject, &reader, &reply);
        if (SUCCEEDED(hr)) {
            message->cbBuffer = reply.used;
            hr = channel->lpVtbl->GetBuffer(channel, message, vtbl->header.piid);
            if (SUCCEEDED(hr)) {
                memcpy(message->pvBuffer, reply.data, reply.used);
                handed_off = TRUE;
            }
        }
    }
    __finally {
        ps_drop_writer(&reply, handed_off);
    }
    return hr;
}

static CStdPSFactoryBuffer bits_factory;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualCLSID(clsid, &bits_proxy_clsid))
        return CLASS_E_CLASSNOTAVAILABLE;
    return NdrDllGetClassObject(clsid, iid, object, bits_files, &bits_proxy_clsid, &bits_factory);
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return NdrDllCanUnloadNow(&bits_factory);
}
