#include "certenroll_private.h"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

static BOOL is(HSTRING class_id, const WCHAR *name)
{
    UINT32 length = 0;
    const WCHAR *text = WindowsGetStringRawBuffer(class_id, &length);
    return text && length == wcslen(name) && !memcmp(text, name, length * sizeof(WCHAR));
}

HRESULT WINAPI DllGetActivationFactory(HSTRING class_id, IActivationFactory **factory)
{
    if (!factory)
        return E_POINTER;
    *factory = nullptr;
    if (is(class_id, L"Windows.Security.Cryptography.Certificates.Certificate"))
        return CeCertificateFactory(factory);
    if (is(class_id, L"Windows.Security.Cryptography.Certificates.CertificateKeyUsages"))
        return CeKeyUsagesFactory(factory);
    if (is(class_id, L"Windows.Security.Cryptography.Certificates.SubjectAlternativeNameInfo"))
        return CeAltNamesFactory(factory);
    if (is(class_id, L"Windows.Security.Cryptography.Certificates.CertificateExtension"))
        return CeExtensionFactory(factory);
    return CLASS_E_CLASSNOTAVAILABLE;
}

static volatile LONG g_ce_active_objects;

HRESULT WINAPI DllCanUnloadNow(void)
{
  return InterlockedCompareExchange(&g_ce_active_objects, 0, 0) == 0
    ? S_OK
    : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (object)
        *object = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
}

void CeRelease(void *p)
{
    if (p)
        ((IUnknown *)p)->lpVtbl->Release((IUnknown *)p);
}

HRESULT CeString(const WCHAR *text, HSTRING *out)
{
    *out = nullptr;
    return text && *text ? WindowsCreateString(text, (UINT32)wcslen(text), out) : S_OK;
}

HRESULT CeArray(const BYTE *data, UINT32 size, UINT32 *length, BYTE **value)
{
    BYTE *copy = CoTaskMemAlloc(size ? size : 1);
    if (!copy)
        return E_OUTOFMEMORY;
    if (size)
        memcpy(copy, data, size);
    *length = size;
    *value = copy;
    return S_OK;
}

/* ------------------------------------------------------------------ the buffer of a blob */

typedef struct BUFFER {
    WRT_AGILE Object;
    BYTE *Data;
    UINT32 Capacity, Length;
} BUFFER;

static BUFFER *buffer_of(void *iface)
{
    return (BUFFER *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE buffer_capacity(void *This, UINT32 *value)
{
    if (!value)
        return E_POINTER;
    *value = buffer_of(This)->Capacity;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE buffer_length(void *This, UINT32 *value)
{
    if (!value)
        return E_POINTER;
    *value = buffer_of(This)->Length;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE buffer_put_length(void *This, UINT32 value)
{
    BUFFER *b = buffer_of(This);
    if (value > b->Capacity)
        return E_INVALIDARG;
    b->Length = value;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE buffer_bytes(void *This, BYTE **value)
{
    if (!value)
        return E_POINTER;
    *value = buffer_of(This)->Data;
    return S_OK;
}

static const void *const g_buffer_vtbl[] = {WRT_SLOTS_INSPECTABLE, buffer_capacity, buffer_length, buffer_put_length};
static const void *const g_bytes_vtbl[] = {WrtSlotQuery, WrtSlotAddRef, WrtSlotRelease, buffer_bytes};

static void buffer_destroy(WRT_OBJECT *object)
{
    BUFFER *b = (BUFFER *)object;
    CoTaskMemFree(b->Data);
    HeapFree(GetProcessHeap(), 0, b);
}

/* measured on windows 11: the class of the buffer is named after its interface, and IBufferByteAccess is cloaked. */
static const WRT_CLASS g_buffer_class = {L"Windows.Storage.Streams.IBuffer",
                                         3,
                                         {&IID_IBuffer, &IID_IWeakReferenceSource, &IID_IBufferByteAccess},
                                         1u << 2,
                                         buffer_destroy};

HRESULT CeBuffer(const BYTE *data, UINT32 size, IUnknown **out)
{
    *out = nullptr;
    BUFFER *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (!b)
        return E_OUTOFMEMORY;
    UINT32 length;
    if (FAILED(CeArray(data, size, &length, &b->Data))) {
        HeapFree(GetProcessHeap(), 0, b);
        return E_OUTOFMEMORY;
    }
    b->Capacity = b->Length = size;
    const void *vtables[] = {g_buffer_vtbl, &WrtWeakSourceVtbl, g_bytes_vtbl};
    WrtAgileInit(&b->Object, &g_buffer_class, vtables);
    *out = (IUnknown *)WrtAgileIface(&b->Object);
    return S_OK;
}

typedef struct CE_TPM_CERT_INFO {
  DWORD cbSize;
  DWORD dwFlags;
  PVOID ptrs[9];
  PCCERT_CONTEXT pCert;
} CE_TPM_CERT_INFO;

HRESULT WINAPI CeEnrollTpmCertificate(
  ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5, PVOID *out_info)
{
  (void)a1;
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;

  if (!out_info) {
    return E_POINTER;
  }

  *out_info = nullptr;
  HCERTSTORE store = CertOpenSystemStoreW(0, L"MY");

  if (!store) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  CertCloseStore(store, 0);
  return (HRESULT)0x8009000DL;
}

HRESULT WINAPI CeFreeTpmCertInfo(void *info_ptr)
{
  if (!info_ptr) {
    return S_OK;
  }

  CE_TPM_CERT_INFO *info = (CE_TPM_CERT_INFO *)info_ptr;
  DWORD expected = sizeof(void *) == 8 ? 0x98u : 0x64u;

  if (info->cbSize != expected) {
    return E_INVALIDARG;
  }

  for (SIZE_T i = 0; i < RTL_NUMBER_OF(info->ptrs); i++) {
    if (info->ptrs[i]) {
      LocalFree(info->ptrs[i]);
      info->ptrs[i] = nullptr;
    }
  }

  if (info->pCert) {
    CertFreeCertificateContext(info->pCert);
    info->pCert = nullptr;
  }

  LocalFree(info);
  return S_OK;
}

HRESULT WINAPI IsLogonCertificateTemplateAvailable(BOOL *available)
{
  if (!available) {
    return E_POINTER;
  }

  *available = FALSE;
  HCERTSTORE store = CertOpenSystemStoreW(0, L"MY");

  if (store) {
    CertCloseStore(store, 0);
  }

  return S_OK;
}

HRESULT WINAPI CeEnrollTpmCertificateEx(
  ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5, PVOID *out_info)
{
  return CeEnrollTpmCertificate(a1, a2, a3, a4, a5, out_info);
}
