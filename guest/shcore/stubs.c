#include "shcore_private.h"
#include <winrt/winrt.h>
#include <mime/win32/winrt_streams.h>

static const WCHAR g_wrap_class[] =
  L"Windows.Storage.Streams.RandomAccessStreamOverStream";

static const WRT_ASYNC_TYPE g_wrap_read_type = {
  L"Windows.Foundation.IAsyncOperationWithProgress`2"
  L"<Windows.Storage.Streams.IBuffer, UInt32>",
  &IID_IAsyncOperationWithProgressBuffer, WRT_RESULT_OBJECT, TRUE,
};
static const WRT_ASYNC_TYPE g_wrap_write_type = {
  L"Windows.Foundation.IAsyncOperationWithProgress`2<UInt32, UInt32>",
  &IID_IAsyncOperationWithProgressUInt32, WRT_RESULT_UINT32, TRUE,
};
static const WRT_ASYNC_TYPE g_wrap_flush_type = {
  L"Windows.Foundation.IAsyncOperation`1<Boolean>",
  &IID_IAsyncOperationBool, WRT_RESULT_BOOL, FALSE,
};

typedef struct RAS_OVER_STREAM {
  WRT_AGILE Object;
  SRWLOCK Lock;
  IStream *Stream;
  DWORD Options;
} RAS_OVER_STREAM;

static RAS_OVER_STREAM *ras_wrap_of(void *iface)
{
  return (RAS_OVER_STREAM *)((WRT_IFACE *)iface)->Owner;
}

static IStream *ras_wrap_grab(RAS_OVER_STREAM *s)
{
  AcquireSRWLockShared(&s->Lock);
  IStream *st = s->Stream;

  if (st) {
    st->lpVtbl->AddRef(st);
  }

  ReleaseSRWLockShared(&s->Lock);
  return st;
}

static HRESULT ras_buf_bytes(IBuffer *buffer, BYTE **bytes)
{
  IBufferByteAccess *access = nullptr;
  HRESULT hr = buffer->lpVtbl->QueryInterface(
    buffer, &IID_IBufferByteAccess, (void **)&access);

  if (FAILED(hr)) {
    return hr;
  }

  hr = access->lpVtbl->Buffer(access, bytes);
  access->lpVtbl->Release(access);
  return hr;
}

WRT_AGILE_THUNKS(IRandomAccessStream)
WRT_AGILE_THUNKS(IInputStream)
WRT_AGILE_THUNKS(IOutputStream)
WRT_AGILE_THUNKS(IClosable)

static HRESULT ras_wrap_create(
  IStream *stream, DWORD options, RAS_OVER_STREAM **out);

static HRESULT STDMETHODCALLTYPE wrap_get_size(
  IRandomAccessStream *self, UINT64 *value)
{
  if (!value) {
    return E_POINTER;
  }

  *value = 0;
  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  STATSTG stat = {0};
  HRESULT hr = st->lpVtbl->Stat(st, &stat, STATFLAG_NONAME);
  st->lpVtbl->Release(st);

  if (SUCCEEDED(hr)) {
    *value = stat.cbSize.QuadPart;
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE wrap_put_size(
  IRandomAccessStream *self, UINT64 value)
{
  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  ULARGE_INTEGER ul;
  ul.QuadPart = value;
  HRESULT hr = st->lpVtbl->SetSize(st, ul);
  st->lpVtbl->Release(st);
  return hr;
}

static HRESULT wrap_clone_at(
  RAS_OVER_STREAM *s, UINT64 pos, REFIID riid, void **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  IStream *st = ras_wrap_grab(s);

  if (!st) {
    return RO_E_CLOSED_;
  }

  IStream *cloned = nullptr;
  HRESULT hr = st->lpVtbl->Clone(st, &cloned);
  st->lpVtbl->Release(st);

  if (FAILED(hr)) {
    return hr;
  }

  LARGE_INTEGER li;
  li.QuadPart = (LONGLONG)pos;
  hr = cloned->lpVtbl->Seek(cloned, li, STREAM_SEEK_SET, nullptr);

  if (SUCCEEDED(hr)) {
    RAS_OVER_STREAM *w = nullptr;
    hr = ras_wrap_create(cloned, s->Options, &w);

    if (SUCCEEDED(hr)) {
      hr = WrtAgileQuery(&w->Object.Base.Ifaces[0], riid, out);
      WrtAgileRelease(&w->Object.Base.Ifaces[0]);
    }
  }

  cloned->lpVtbl->Release(cloned);
  return hr;
}

static HRESULT STDMETHODCALLTYPE wrap_get_input_at(
  IRandomAccessStream *self, UINT64 pos, IInputStream **stream)
{
  return wrap_clone_at(
    ras_wrap_of(self), pos, &IID_IInputStream, (void **)stream);
}

static HRESULT STDMETHODCALLTYPE wrap_get_output_at(
  IRandomAccessStream *self, UINT64 pos, IOutputStream **stream)
{
  return wrap_clone_at(
    ras_wrap_of(self), pos, &IID_IOutputStream, (void **)stream);
}

static HRESULT STDMETHODCALLTYPE wrap_get_pos(
  IRandomAccessStream *self, UINT64 *value)
{
  if (!value) {
    return E_POINTER;
  }

  *value = 0;
  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  LARGE_INTEGER zero = {0};
  ULARGE_INTEGER cur = {0};
  HRESULT hr = st->lpVtbl->Seek(st, zero, STREAM_SEEK_CUR, &cur);
  st->lpVtbl->Release(st);

  if (SUCCEEDED(hr)) {
    *value = cur.QuadPart;
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE wrap_seek(
  IRandomAccessStream *self, UINT64 pos)
{
  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  LARGE_INTEGER li;
  li.QuadPart = (LONGLONG)pos;
  HRESULT hr = st->lpVtbl->Seek(st, li, STREAM_SEEK_SET, nullptr);
  st->lpVtbl->Release(st);
  return hr;
}

static HRESULT STDMETHODCALLTYPE wrap_clone(
  IRandomAccessStream *self, IRandomAccessStream **stream)
{
  return wrap_clone_at(
    ras_wrap_of(self), 0, &IID_IRandomAccessStream, (void **)stream);
}

static HRESULT STDMETHODCALLTYPE wrap_can_read(
  IRandomAccessStream *self, BOOLEAN *value)
{
  if (!value) {
    return E_POINTER;
  }

  IStream *st = ras_wrap_grab(ras_wrap_of(self));
  *value = st != nullptr;

  if (st) {
    st->lpVtbl->Release(st);
  }

  return st ? S_OK : RO_E_CLOSED_;
}

static HRESULT STDMETHODCALLTYPE wrap_can_write(
  IRandomAccessStream *self, BOOLEAN *value)
{
  if (!value) {
    return E_POINTER;
  }

  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    *value = FALSE;
    return RO_E_CLOSED_;
  }

  STATSTG stat = {0};
  HRESULT hr = st->lpVtbl->Stat(st, &stat, STATFLAG_NONAME);
  st->lpVtbl->Release(st);
  *value = SUCCEEDED(hr) && ((stat.grfMode & 3u) != 0);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE wrap_read_async(
  IInputStream *self, IBuffer *buffer, UINT32 count,
  InputStreamOptions options, void **operation)
{
  (void)options;

  if (!operation) {
    return E_POINTER;
  }

  *operation = nullptr;

  if (!buffer) {
    return E_INVALIDARG;
  }

  UINT32 cap = 0;
  BYTE *bytes = nullptr;
  HRESULT hr = buffer->lpVtbl->get_Capacity(buffer, &cap);

  if (SUCCEEDED(hr) && count > cap) {
    hr = E_INVALIDARG;
  }

  if (SUCCEEDED(hr)) {
    hr = ras_buf_bytes(buffer, &bytes);
  }

  if (FAILED(hr)) {
    return hr;
  }

  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  ULONG done = 0;
  hr = st->lpVtbl->Read(st, bytes, count, &done);
  st->lpVtbl->Release(st);

  if (SUCCEEDED(hr)) {
    hr = buffer->lpVtbl->put_Length(buffer, done);
  }

  if (SUCCEEDED(hr)) {
    buffer->lpVtbl->AddRef(buffer);
  }

  return WrtAsyncCompleted(
    &g_wrap_read_type, hr, 0, SUCCEEDED(hr) ? (IUnknown *)buffer : nullptr,
    operation);
}

static HRESULT STDMETHODCALLTYPE wrap_write_async(
  IOutputStream *self, IBuffer *buffer, void **operation)
{
  if (!operation) {
    return E_POINTER;
  }

  *operation = nullptr;

  if (!buffer) {
    return E_INVALIDARG;
  }

  UINT32 len = 0;
  BYTE *bytes = nullptr;
  HRESULT hr = buffer->lpVtbl->get_Length(buffer, &len);

  if (SUCCEEDED(hr)) {
    hr = ras_buf_bytes(buffer, &bytes);
  }

  if (FAILED(hr)) {
    return hr;
  }

  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  ULONG done = 0;
  hr = st->lpVtbl->Write(st, bytes, len, &done);
  st->lpVtbl->Release(st);
  return WrtAsyncCompleted(&g_wrap_write_type, hr, done, nullptr, operation);
}

static HRESULT STDMETHODCALLTYPE wrap_flush_async(
  IOutputStream *self, void **operation)
{
  if (!operation) {
    return E_POINTER;
  }

  *operation = nullptr;
  IStream *st = ras_wrap_grab(ras_wrap_of(self));

  if (!st) {
    return RO_E_CLOSED_;
  }

  HRESULT hr = st->lpVtbl->Commit(st, 0);
  st->lpVtbl->Release(st);
  return WrtAsyncCompleted(
    &g_wrap_flush_type, hr, SUCCEEDED(hr), nullptr, operation);
}

static HRESULT STDMETHODCALLTYPE wrap_close(IClosable *self)
{
  RAS_OVER_STREAM *s = ras_wrap_of(self);
  AcquireSRWLockExclusive(&s->Lock);
  IStream *st = s->Stream;
  s->Stream = nullptr;
  ReleaseSRWLockExclusive(&s->Lock);

  if (st) {
    st->lpVtbl->Release(st);
  }

  return S_OK;
}

static const IRandomAccessStreamVtbl g_wrap_ras_vtbl = {
  WRT_INSPECTABLE_ENTRIES(IRandomAccessStream),
  wrap_get_size,
  wrap_put_size,
  wrap_get_input_at,
  wrap_get_output_at,
  wrap_get_pos,
  wrap_seek,
  wrap_clone,
  wrap_can_read,
  wrap_can_write,
};
static const IInputStreamVtbl g_wrap_in_vtbl = {
  WRT_INSPECTABLE_ENTRIES(IInputStream), wrap_read_async,
};
static const IOutputStreamVtbl g_wrap_out_vtbl = {
  WRT_INSPECTABLE_ENTRIES(IOutputStream), wrap_write_async, wrap_flush_async,
};
static const IClosableVtbl g_wrap_close_vtbl = {
  WRT_INSPECTABLE_ENTRIES(IClosable), wrap_close,
};

static void wrap_destroy(WRT_OBJECT *object)
{
  RAS_OVER_STREAM *s = (RAS_OVER_STREAM *)object;

  if (s->Stream) {
    s->Stream->lpVtbl->Release(s->Stream);
  }

  HeapFree(GetProcessHeap(), 0, s);
}

static const WRT_CLASS g_wrap_cls = {
  g_wrap_class,
  5,
  {&IID_IRandomAccessStream, &IID_IInputStream, &IID_IOutputStream,
   &IID_IClosable, &IID_IWeakReferenceSource},
  1u << 4,
  wrap_destroy,
};

static HRESULT ras_wrap_create(
  IStream *stream, DWORD options, RAS_OVER_STREAM **out)
{
  RAS_OVER_STREAM *s = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));

  if (!s) {
    return E_OUTOFMEMORY;
  }

  const void *vtbls[5] = {
    &g_wrap_ras_vtbl, &g_wrap_in_vtbl, &g_wrap_out_vtbl,
    &g_wrap_close_vtbl, &WrtWeakSourceVtbl,
  };
  WrtAgileInit(&s->Object, &g_wrap_cls, vtbls);
  InitializeSRWLock(&s->Lock);
  stream->lpVtbl->AddRef(stream);
  s->Stream = stream;
  s->Options = options;
  *out = s;
  return S_OK;
}

HRESULT WINAPI CreateRandomAccessStreamOverStream(
  IStream *stream, DWORD options, REFIID riid, void **result)
{
  if (!result) {
    return E_POINTER;
  }

  *result = nullptr;

  if (!stream || !riid) {
    return E_INVALIDARG;
  }

  RAS_OVER_STREAM *w = nullptr;
  HRESULT hr = ras_wrap_create(stream, options, &w);

  if (FAILED(hr)) {
    return hr;
  }

  hr = WrtAgileQuery(&w->Object.Base.Ifaces[0], riid, result);
  WrtAgileRelease(&w->Object.Base.Ifaces[0]);
  return hr;
}

typedef struct RAW_MEM_BUFFER {
  IBuffer buf;
  IBufferByteAccess bytes;
  volatile LONG refs;
  BYTE *ptr;
  UINT32 cap;
  UINT32 len;
} RAW_MEM_BUFFER;

static HRESULT STDMETHODCALLTYPE rmb_qi(
  IBuffer *self, REFIID riid, void **out)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)self;

  if (!out) {
    return E_POINTER;
  }

  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IInspectable) ||
      IsEqualIID(riid, &IID_IBuffer)) {
    *out = &b->buf;
    InterlockedIncrement(&b->refs);
    return S_OK;
  }

  if (IsEqualIID(riid, &IID_IBufferByteAccess)) {
    *out = &b->bytes;
    InterlockedIncrement(&b->refs);
    return S_OK;
  }

  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE rmb_addref(IBuffer *self)
{
  return (ULONG)InterlockedIncrement(&((RAW_MEM_BUFFER *)self)->refs);
}

static ULONG STDMETHODCALLTYPE rmb_release(IBuffer *self)
{
  return (ULONG)InterlockedDecrement(&((RAW_MEM_BUFFER *)self)->refs);
}

static HRESULT STDMETHODCALLTYPE rmb_get_iids(
  IBuffer *self, ULONG *cnt, IID **iids)
{
  (void)self;

  if (cnt) {
    *cnt = 0;
  }

  if (iids) {
    *iids = nullptr;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_get_name(IBuffer *self, HSTRING *name)
{
  (void)self;

  if (name) {
    *name = nullptr;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_get_trust(IBuffer *self, TrustLevel *tl)
{
  (void)self;

  if (tl) {
    *tl = BaseTrust;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_get_cap(IBuffer *self, UINT32 *cap)
{
  *cap = ((RAW_MEM_BUFFER *)self)->cap;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_get_len(IBuffer *self, UINT32 *len)
{
  *len = ((RAW_MEM_BUFFER *)self)->len;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_put_len(IBuffer *self, UINT32 len)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)self;

  if (len > b->cap) {
    return E_INVALIDARG;
  }

  b->len = len;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE rmb_ba_qi(
  IBufferByteAccess *self, REFIID riid, void **out)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)((BYTE *)self - sizeof(IBuffer));
  return rmb_qi(&b->buf, riid, out);
}

static ULONG STDMETHODCALLTYPE rmb_ba_addref(IBufferByteAccess *self)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)((BYTE *)self - sizeof(IBuffer));
  return rmb_addref(&b->buf);
}

static ULONG STDMETHODCALLTYPE rmb_ba_release(IBufferByteAccess *self)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)((BYTE *)self - sizeof(IBuffer));
  return rmb_release(&b->buf);
}

static HRESULT STDMETHODCALLTYPE rmb_ba_buffer(
  IBufferByteAccess *self, BYTE **out)
{
  RAW_MEM_BUFFER *b = (RAW_MEM_BUFFER *)((BYTE *)self - sizeof(IBuffer));
  *out = b->ptr;
  return S_OK;
}

static const IBufferVtbl g_rmb_vtbl = {
  rmb_qi, rmb_addref, rmb_release, rmb_get_iids, rmb_get_name, rmb_get_trust,
  rmb_get_cap, rmb_get_len, rmb_put_len,
};
static const IBufferByteAccessVtbl g_rmb_ba_vtbl = {
  rmb_ba_qi, rmb_ba_addref, rmb_ba_release, rmb_ba_buffer,
};

typedef struct STREAM_OVER_RAS {
  IStream iface;
  volatile LONG refs;
  SRWLOCK lock;
  IRandomAccessStream *ras;
} STREAM_OVER_RAS;

HRESULT WINAPI CreateStreamOverRandomAccessStream(
  IUnknown *ras_unk, REFIID riid, void **result);

static HRESULT STDMETHODCALLTYPE sor_qi(
  IStream *self, REFIID riid, void **out)
{
  if (!out) {
    return E_POINTER;
  }

  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_ISequentialStream) ||
      IsEqualIID(riid, &IID_IStream)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }

  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sor_addref(IStream *self)
{
  return (ULONG)InterlockedIncrement(&((STREAM_OVER_RAS *)self)->refs);
}

static ULONG STDMETHODCALLTYPE sor_release(IStream *self)
{
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  ULONG r = (ULONG)InterlockedDecrement(&s->refs);

  if (!r) {
    if (s->ras) {
      s->ras->lpVtbl->Release(s->ras);
    }

    HeapFree(GetProcessHeap(), 0, s);
  }

  return r;
}

static HRESULT STDMETHODCALLTYPE sor_read(
  IStream *self, void *pv, ULONG cb, ULONG *pcb_read)
{
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;

  if (pcb_read) {
    *pcb_read = 0;
  }

  if (!pv && cb) {
    return STG_E_INVALIDPOINTER;
  }

  if (!cb) {
    return S_OK;
  }

  IInputStream *in = nullptr;
  HRESULT hr = s->ras->lpVtbl->QueryInterface(
    s->ras, &IID_IInputStream, (void **)&in);

  if (FAILED(hr)) {
    return hr;
  }

  RAW_MEM_BUFFER rmb = {
    {&g_rmb_vtbl}, {&g_rmb_ba_vtbl}, 1, (BYTE *)pv, cb, 0,
  };
  void *op = nullptr;
  hr = in->lpVtbl->ReadAsync(in, &rmb.buf, cb, InputStreamOptions_Partial, &op);
  in->lpVtbl->Release(in);

  if (SUCCEEDED(hr) && op) {
    ((IUnknown *)op)->lpVtbl->Release((IUnknown *)op);
  }

  if (SUCCEEDED(hr) && pcb_read) {
    *pcb_read = rmb.len;
  }

  return SUCCEEDED(hr) ? (rmb.len < cb ? S_FALSE : S_OK) : hr;
}

static HRESULT STDMETHODCALLTYPE sor_write(
  IStream *self, const void *pv, ULONG cb, ULONG *pcb_written)
{
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;

  if (pcb_written) {
    *pcb_written = 0;
  }

  if (!pv && cb) {
    return STG_E_INVALIDPOINTER;
  }

  if (!cb) {
    return S_OK;
  }

  IOutputStream *out = nullptr;
  HRESULT hr = s->ras->lpVtbl->QueryInterface(
    s->ras, &IID_IOutputStream, (void **)&out);

  if (FAILED(hr)) {
    return hr;
  }

  RAW_MEM_BUFFER rmb = {
    {&g_rmb_vtbl}, {&g_rmb_ba_vtbl}, 1, (BYTE *)pv, cb, cb,
  };
  void *op = nullptr;
  hr = out->lpVtbl->WriteAsync(out, &rmb.buf, &op);
  out->lpVtbl->Release(out);

  if (SUCCEEDED(hr) && op) {
    ((IUnknown *)op)->lpVtbl->Release((IUnknown *)op);
  }

  if (SUCCEEDED(hr) && pcb_written) {
    *pcb_written = cb;
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE sor_seek(
  IStream *self, LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *new_pos)
{
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  UINT64 base = 0;
  HRESULT hr = S_OK;

  if (origin == STREAM_SEEK_CUR) {
    hr = s->ras->lpVtbl->get_Position(s->ras, &base);
  }
  else if (origin == STREAM_SEEK_END) {
    hr = s->ras->lpVtbl->get_Size(s->ras, &base);
  }
  else if (origin != STREAM_SEEK_SET) {
    return STG_E_INVALIDFUNCTION;
  }

  if (FAILED(hr)) {
    return hr;
  }

  LONGLONG target = (LONGLONG)base + move.QuadPart;

  if (target < 0) {
    return STG_E_INVALIDFUNCTION;
  }

  hr = s->ras->lpVtbl->Seek(s->ras, (UINT64)target);

  if (SUCCEEDED(hr) && new_pos) {
    new_pos->QuadPart = (UINT64)target;
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE sor_set_size(
  IStream *self, ULARGE_INTEGER new_size)
{
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  return s->ras->lpVtbl->put_Size(s->ras, new_size.QuadPart);
}

static HRESULT STDMETHODCALLTYPE sor_copy_to(
  IStream *self, IStream *dst, ULARGE_INTEGER cb,
  ULARGE_INTEGER *read_out, ULARGE_INTEGER *written_out)
{
  if (!dst) {
    return STG_E_INVALIDPOINTER;
  }

  BYTE chunk[4096];
  UINT64 rem = cb.QuadPart;
  UINT64 tot_r = 0;
  UINT64 tot_w = 0;
  HRESULT hr = S_OK;

  while (rem > 0) {
    ULONG want = rem > sizeof(chunk) ? (ULONG)sizeof(chunk) : (ULONG)rem;
    ULONG got = 0;
    hr = sor_read(self, chunk, want, &got);

    if (FAILED(hr) || !got) {
      break;
    }

    tot_r += got;
    ULONG put = 0;
    hr = dst->lpVtbl->Write(dst, chunk, got, &put);

    if (FAILED(hr)) {
      break;
    }

    tot_w += put;
    rem -= got;

    if (got < want) {
      break;
    }
  }

  if (read_out) {
    read_out->QuadPart = tot_r;
  }

  if (written_out) {
    written_out->QuadPart = tot_w;
  }

  return SUCCEEDED(hr) ? S_OK : hr;
}

static HRESULT STDMETHODCALLTYPE sor_commit(IStream *self, DWORD flags)
{
  (void)flags;
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  IOutputStream *out = nullptr;
  HRESULT hr = s->ras->lpVtbl->QueryInterface(
    s->ras, &IID_IOutputStream, (void **)&out);

  if (FAILED(hr)) {
    return S_OK;
  }

  void *op = nullptr;
  hr = out->lpVtbl->FlushAsync(out, &op);
  out->lpVtbl->Release(out);

  if (SUCCEEDED(hr) && op) {
    ((IUnknown *)op)->lpVtbl->Release((IUnknown *)op);
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE sor_revert(IStream *self)
{
  (void)self;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sor_lock_region(
  IStream *self, ULARGE_INTEGER off, ULARGE_INTEGER cb, DWORD lock_type)
{
  (void)self;
  (void)off;
  (void)cb;
  (void)lock_type;
  return STG_E_INVALIDFUNCTION;
}

static HRESULT STDMETHODCALLTYPE sor_unlock_region(
  IStream *self, ULARGE_INTEGER off, ULARGE_INTEGER cb, DWORD lock_type)
{
  (void)self;
  (void)off;
  (void)cb;
  (void)lock_type;
  return STG_E_INVALIDFUNCTION;
}

static HRESULT STDMETHODCALLTYPE sor_stat(
  IStream *self, STATSTG *stat, DWORD flags)
{
  (void)flags;

  if (!stat) {
    return STG_E_INVALIDPOINTER;
  }

  memset(stat, 0, sizeof(*stat));
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  UINT64 sz = 0;
  HRESULT hr = s->ras->lpVtbl->get_Size(s->ras, &sz);

  if (FAILED(hr)) {
    return hr;
  }

  BOOLEAN can_write = FALSE;
  s->ras->lpVtbl->get_CanWrite(s->ras, &can_write);
  stat->type = STGTY_STREAM;
  stat->cbSize.QuadPart = sz;
  stat->grfMode = can_write ? 2u : 0u;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sor_clone(IStream *self, IStream **out)
{
  if (!out) {
    return STG_E_INVALIDPOINTER;
  }

  *out = nullptr;
  STREAM_OVER_RAS *s = (STREAM_OVER_RAS *)self;
  IRandomAccessStream *cloned = nullptr;
  HRESULT hr = s->ras->lpVtbl->CloneStream(s->ras, &cloned);

  if (FAILED(hr)) {
    return hr;
  }

  hr = CreateStreamOverRandomAccessStream(
    (IUnknown *)cloned, &IID_IStream, (void **)out);
  cloned->lpVtbl->Release(cloned);
  return hr;
}

static const IStreamVtbl g_sor_vtbl = {
  sor_qi, sor_addref, sor_release, sor_read, sor_write, sor_seek,
  sor_set_size, sor_copy_to, sor_commit, sor_revert, sor_lock_region,
  sor_unlock_region, sor_stat, sor_clone,
};

HRESULT WINAPI CreateStreamOverRandomAccessStream(
  IUnknown *ras_unk, REFIID riid, void **result)
{
  if (!result) {
    return E_POINTER;
  }

  *result = nullptr;

  if (!ras_unk || !riid) {
    return E_INVALIDARG;
  }

  IRandomAccessStream *ras = nullptr;
  HRESULT hr = ras_unk->lpVtbl->QueryInterface(
    ras_unk, &IID_IRandomAccessStream, (void **)&ras);

  if (FAILED(hr)) {
    return hr;
  }

  STREAM_OVER_RAS *s = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));

  if (!s) {
    ras->lpVtbl->Release(ras);
    return E_OUTOFMEMORY;
  }

  s->iface.lpVtbl = &g_sor_vtbl;
  s->refs = 1;
  InitializeSRWLock(&s->lock);
  s->ras = ras;
  hr = sor_qi(&s->iface, riid, result);
  sor_release(&s->iface);
  return hr;
}
