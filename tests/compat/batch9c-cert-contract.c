#include <mime/win32/objbase.h>
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/wininet.h>
#include <mime/win32/winrt_async.h>
#include "batch9c-test-root.h"

static const WCHAR *const fixture_roots[] = {
    L"cert.der", L"cross_root_a.der", L"cross_ca_self.der", L"server.der"
};

static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
#define FN(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *GET)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *STR)(void *, HSTRING);
typedef HRESULT(STDMETHODCALLTYPE *ARR)(void *, UINT32 *, BYTE **);
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static const GUID buffer_iid = {
    0x71af914d,
    0xc10f,
    0x484b,
    {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};
static const GUID bytes_iid = {
    0x905a0fef, 0xbc53, 0x11df, {0x8c, 0x49, 0, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const GUID cert_iid = {
    0x17b4221c, 0x4baf, 0x44a2, {0x96, 8, 4, 0xfb, 0x62, 0xb1, 0x69, 0x42}};
static const GUID cert2_iid = {
    0x17b8374c,
    0x8a25,
    0x4d96,
    {0xa4, 0x92, 0x8f, 0xc2, 0x9a, 0xc4, 0xfd, 0xa6}};
static const GUID san2_iid = {
    0x437a78c6, 0x1c51, 0x41ea, {0xb3, 0x4a, 0x3d, 0x65, 0x43, 0x98, 0xa3, 0x70}};
static const GUID cert_iter_iid = {
    0x0c7d1423, 0xe8fd, 0x5a91, {0xb5, 0x5c, 0x8b, 0xfb, 0xe7, 0xac, 0x2d, 0x40}};
static void *factory(const WCHAR *s, const GUID *i) {
  HSTRING h = hs(s);
  void *f = 0;
  check(RoGetActivationFactory(h, i, &f) == S_OK && f, "factory");
  WindowsDeleteString(h);
  return f;
}
static void *activate(const WCHAR *s) {
  HSTRING h = hs(s);
  void *p = 0;
  check(RoActivateInstance(h, (IInspectable **)&p) == S_OK && p,
        "activate extension");
  WindowsDeleteString(h);
  return p;
}
static DWORD fixture(const WCHAR *name, BYTE *data, DWORD cap) {
  WCHAR file[1024];
  GetModuleFileNameW(0, file, 1024);
  WCHAR *p = file + lstrlenW(file);
  while (p > file && p[-1] != L'\\')
    p--;
  lstrcpyW(p, name);
  HANDLE h =
      CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  DWORD n = 0;
  check(h != INVALID_HANDLE_VALUE && ReadFile(h, data, cap, &n, 0) && n,
        "read DER fixture");
  if (h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  return n;
}
static void query_cert(const BYTE *der, DWORD n) {
  CRYPT_DATA_BLOB b = {n, (BYTE *)der};
  DWORD enc = 0, content = 0, fmt = 0;
  const void *c = 0;
  check(
      CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b, CERT_QUERY_CONTENT_FLAG_CERT,
                       CERT_QUERY_FORMAT_FLAG_ALL, 0, &enc, &content, &fmt, 0,
                       0, &c) &&
          c && enc == X509_ASN_ENCODING && content == CERT_QUERY_CONTENT_CERT &&
          fmt == CERT_QUERY_FORMAT_BINARY,
      "single DER certificate exact query fields");
  if (c) {
    WCHAR alg[32] = {0};
    DWORD len = sizeof(alg);
    check(CertGetCertificateContextProperty(c, CERT_SIGN_HASH_CNG_ALG_PROP_ID,
                                            alg, &len) &&
              !lstrcmpW(alg, L"RSA/SHA256") && len == 22,
          "exact CNG RSA/SHA256 and byte length");
    CertFreeCertificateContext(c);
  }
  BYTE junk[] = {0x30, 3, 1, 2, 3};
  b = (CRYPT_DATA_BLOB){sizeof(junk), junk};
  SetLastError(0);
  check(!CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, 0, 0, 0, 0, 0, 0) &&
            GetLastError() == (DWORD)CRYPT_E_NO_MATCH,
        "unknown bytes are CRYPT_E_NO_MATCH");
}
static void encoded_query(const BYTE *der, DWORD dern) {
  const WCHAR *names[] = {L"cert.pem", L"cert.b64"};
  for (int i = 0; i < 2; i++) {
    BYTE data[8192];
    DWORD n = fixture(names[i], data, sizeof(data));
    CRYPT_DATA_BLOB b = {n, data};
    HCERTSTORE store = 0;
    const void *ctx = 0;
    DWORD enc = 0, content = 0, fmt = 0;
    check(CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b,
                           CERT_QUERY_CONTENT_FLAG_CERT,
                           CERT_QUERY_FORMAT_FLAG_BASE64_ENCODED, 0, &enc,
                           &content, &fmt, &store, 0, &ctx) &&
              store && ctx && enc == X509_ASN_ENCODING &&
              content == CERT_QUERY_CONTENT_CERT &&
              fmt == CERT_QUERY_FORMAT_BASE64_ENCODED,
          "PEM/base64 certificate and store outputs");
    if (ctx) {
      PCCERT_CONTEXT c = ctx;
      BOOL equal = c->cbCertEncoded == dern;
      for (DWORD j = 0; equal && j < dern; j++)
        equal = c->pbCertEncoded[j] == der[j];
      check(equal, "PEM/base64 yields exact original DER");
      CertFreeCertificateContext(ctx);
    }
    if (store) {
      PCCERT_CONTEXT c = CertEnumCertificatesInStore(store, 0);
      check(c && c->cbCertEncoded == dern, "output store contains certificate");
      check(!CertEnumCertificatesInStore(store, c),
            "output store contains exactly one certificate");
      CertCloseStore(store, 0);
    }
    SetLastError(0);
    check(!CryptQueryObject(
              CERT_QUERY_OBJECT_BLOB, &b, CERT_QUERY_CONTENT_FLAG_CERT,
              CERT_QUERY_FORMAT_FLAG_BINARY, 0, 0, 0, 0, 0, 0, 0) &&
              GetLastError() == (DWORD)CRYPT_E_NO_MATCH,
          "base64 rejected with binary-only format");
  }
}
static void certificate(const BYTE *der, DWORD n) {
  void *f = factory(L"Windows.Storage.Streams.Buffer", &buffer_iid), *b = 0,
       *a = 0, *c = 0, *c2 = 0;
  BYTE *raw = 0;
  if (!f)
    return;
  check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(
            f, n, &b) == S_OK,
        "buffer for DER");
  rel(f);
  if (!b)
    return;
  check(((IUnknown *)b)->lpVtbl->QueryInterface(b, &bytes_iid, &a) == S_OK && a,
        "buffer bytes interface");
  if (a) {
    FN(a, 3, GET)(a, (void **)&raw);
    if (raw)
      for (DWORD i = 0; i < n; i++)
        raw[i] = der[i];
    rel(a);
  }
  FN(b, 8, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32))(b, n);
  f = factory(L"Windows.Security.Cryptography.Certificates.Certificate",
              &cert_iid);
  if (f) {
    check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
              f, b, &c) == S_OK &&
              c,
          "Certificate from DER");
    rel(f);
  }
  rel(b);
  if (!c)
    return;
  UINT32 len = 0;
  BYTE *serial = 0;
  check(FN(c, 8, ARR)(c, &len, &serial) == S_OK && len == 2 &&
            serial[0] == 0x34 && serial[1] == 0x12,
        "serial number matches DER integer");
  CoTaskMemFree(serial);
  HSTRING subj = 0;
  check(FN(c, 12, GET)(c, (void **)&subj) == S_OK &&
            !lstrcmpW(WindowsGetStringRawBuffer(subj, 0), L"gr-contract.test"),
        "subject matches fixture");
  WindowsDeleteString(subj);
  check(((IUnknown *)c)->lpVtbl->QueryInterface(c, &cert2_iid, &c2) == S_OK &&
            c2,
        "ICertificate2");
  if (c2) {
    void *k = 0;
    check(FN(c2, 7, GET)(c2, &k) == S_OK && k, "KeyUsages projection");
    if (k) {
      for (int i = 0; i < 8; i++) {
        BOOLEAN v = 2;
        BOOL expected = i == 1 || i == 2 || i == 5 || i == 7;
        check(FN(k, 6 + 2 * i, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))(
                  k, &v) == S_OK &&
                  v == expected,
              "key usage bit matches independent DER");
      }
      rel(k);
    }
    HSTRING hash = 0;
    check(FN(c2, 10, GET)(c2, (void **)&hash) == S_OK &&
              !lstrcmpW(WindowsGetStringRawBuffer(hash, 0), L"SHA256"),
          "signature hash projection");
    WindowsDeleteString(hash);
    void *san = 0;
    check(FN(c2, 11, GET)(c2, &san) == S_OK && san, "SAN projection");
    if (san) {
      const WCHAR *expected[] = {L"127.0.0.2", L"https://gr-contract.test/",
                                 L"gr-contract.test"};
      for (int k = 0; k < 3; k++) {
        void *view = 0;
        check(FN(san, 7 + k, GET)(san, &view) == S_OK && view,
              "SAN vector projection");
        if (view) {
          UINT32 count = 0;
          HSTRING value = 0;
          check(FN(view, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(
                    view, &count) == S_OK &&
                    count == 1,
                "SAN vector count");
          check(FN(view, 6,
                   HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(
                    view, 0, &value) == S_OK &&
                    !lstrcmpW(WindowsGetStringRawBuffer(value, 0), expected[k]),
                "SAN vector exact DER field");
          WindowsDeleteString(value);
          rel(view);
        }
      }
      rel(san);
    }
    rel(c2);
  }
  void *op = 0;
  check(FN(c, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
            c, 0, &op) == S_OK &&
            op,
        "Certificate BuildChainAsync");
  if (op) {
    IAsyncInfo *info = 0;
    ((IUnknown *)op)
        ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
    AsyncStatus status = AsyncStatus_Started;
    for (int i = 0; info && i < 500 && status == AsyncStatus_Started; i++) {
      info->lpVtbl->get_Status(info, &status);
      Sleep(10);
    }
    void *chain = 0;
    check(FN(op, 8, GET)(op, &chain) == S_OK && chain,
          "chain operation result");
    rel(chain);
    rel(info);
    rel(op);
  }
  rel(c);
}
static void extensions(void) {
  void *e = activate(
      L"Windows.Security.Cryptography.Certificates.CertificateExtension");
  if (!e)
    return;
  HSTRING oid = hs(L"2.5.29.19"),
          text = hs(L"{critical}{text}ca=true&pathlength=1");
  check(FN(e, 7, STR)(e, oid) == S_OK && FN(e, 10, STR)(e, text) == S_OK,
        "extension encodes basic constraints text");
  BYTE *data = 0;
  UINT32 n = 0;
  const BYTE expected[] = {0x30, 6, 1, 1, 0xff, 2, 1, 1};
  BOOL equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(expected);
  for (UINT32 i = 0; equal && i < n; i++)
    equal = data[i] == expected[i];
  check(equal, "DER exact independent basic-constraints vector");
  BOOLEAN critical = 0;
  check(FN(e, 8, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))(
            e, &critical) == S_OK &&
            critical,
        "critical prefix");
  CoTaskMemFree(data);
  WindowsDeleteString(text);
  text = hs(L"{text}ca=nonsense");
  check(FN(e, 10, STR)(e, text) == E_INVALIDARG,
        "invalid extension input rejected");
  WindowsDeleteString(text);
  // pathlength overflow must fail (not silently wrap around)
  text = hs(L"{text}ca=true&pathlength=4294967296");
  check(FAILED(FN(e, 10, STR)(e, text)), "pathlength overflow rejected");
  WindowsDeleteString(text);
  WindowsDeleteString(oid);

  // {text} EKU exact DER oracle
  oid = hs(L"2.5.29.37");
  text = hs(L"{text}1.3.6.1.5.5.7.3.1, 1.3.6.1.5.5.7.3.2");
  check(FN(e, 7, STR)(e, oid) == S_OK && FN(e, 10, STR)(e, text) == S_OK,
        "extension encodes EKU text");
  const BYTE exp_eku[] = {0x30, 0x14, 0x06, 0x08, 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03,
                          0x01, 0x06, 0x08, 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x02};
  data = 0;
  n = 0;
  equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(exp_eku);
  for (UINT32 i = 0; equal && i < n; i++)
    equal = data[i] == exp_eku[i];
  check(equal, "DER exact independent EKU vector");
  CoTaskMemFree(data);
  WindowsDeleteString(text);
  WindowsDeleteString(oid);

  // {text} SAN exact DER oracle (dns + email + url + ipv4)
  oid = hs(L"2.5.29.17");
  text = hs(L"{text}dns=a.test&email=u@a.test&url=https://a.test&ipaddress=10.1.2.3");
  check(FN(e, 7, STR)(e, oid) == S_OK && FN(e, 10, STR)(e, text) == S_OK,
        "extension encodes SAN text");
  const BYTE exp_san[] = {0x30, 0x28, 0x82, 0x06, 'a',  '.',  't',  'e',  's',  't',  0x81, 0x08, 'u',  '@',
                          'a',  '.',  't',  'e',  's',  't',  0x86, 0x0e, 'h',  't',  't',  'p',  's',  ':',
                          '/',  '/',  'a',  '.',  't',  'e',  's',  't',  0x87, 0x04, 10,   1,    2,    3};
  data = 0;
  n = 0;
  equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(exp_san);
  for (UINT32 i = 0; equal && i < n; i++)
    equal = data[i] == exp_san[i];
  check(equal, "DER exact independent SAN text vector");
  CoTaskMemFree(data);
  WindowsDeleteString(text);

  // {hex}, {octet}{hex}, {octet}base64, {asn}base64, bare base64
  const BYTE exp_cafe[] = {0x04, 0x02, 0xca, 0xfe};
  const WCHAR *cafe_inputs[] = {L"{hex}04 02 ca fe", L"{octet}{hex}ca fe", L"{octet}yv4="};
  for (int k = 0; k < 3; k++) {
    text = hs(cafe_inputs[k]);
    check(FN(e, 10, STR)(e, text) == S_OK, "encode hex/octet form");
    data = 0;
    n = 0;
    equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(exp_cafe);
    for (UINT32 i = 0; equal && i < n; i++)
      equal = data[i] == exp_cafe[i];
    check(equal, "DER exact hex/octet bytes");
    CoTaskMemFree(data);
    WindowsDeleteString(text);
  }
  const BYTE exp_b64[] = {0x04, 0x02, 0x03, 0x04};
  const WCHAR *b64_inputs[] = {L"{asn}BAIDBA==", L"BAIDBA=="};
  for (int k = 0; k < 2; k++) {
    text = hs(b64_inputs[k]);
    check(FN(e, 10, STR)(e, text) == S_OK, "encode asn/bare base64 form");
    data = 0;
    n = 0;
    equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(exp_b64);
    for (UINT32 i = 0; equal && i < n; i++)
      equal = data[i] == exp_b64[i];
    check(equal, "DER exact asn/base64 bytes");
    CoTaskMemFree(data);
    WindowsDeleteString(text);
  }
  WindowsDeleteString(oid);
  rel(e);
}

static void *cert_from_der(const BYTE *der, DWORD n) {
  void *f = factory(L"Windows.Storage.Streams.Buffer", &buffer_iid), *b = 0, *a = 0, *c = 0;
  if (!f)
    return 0;
  FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(f, n, &b);
  rel(f);
  if (!b)
    return 0;
  if (SUCCEEDED(((IUnknown *)b)->lpVtbl->QueryInterface(b, &bytes_iid, &a)) && a) {
    BYTE *raw = 0;
    FN(a, 3, GET)(a, (void **)&raw);
    if (raw)
      for (DWORD i = 0; i < n; i++)
        raw[i] = der[i];
    rel(a);
  }
  FN(b, 8, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32))(b, n);
  f = factory(L"Windows.Security.Cryptography.Certificates.Certificate", &cert_iid);
  if (f) {
    FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(f, b, &c);
    rel(f);
  }
  rel(b);
  return c;
}

static void san_full_matrix(void) {
  BYTE der[8192];
  DWORD n = fixture(L"san_all.der", der, sizeof(der));
  if (!n)
    return;
  void *c = cert_from_der(der, n);
  check(c != 0, "Certificate from san_all.der");
  if (!c)
    return;
  // Check EKU vector (slot 18 = get_EnhancedKeyUsages)
  void *eku = 0;
  check(FN(c, 18, GET)(c, &eku) == S_OK && eku, "Certificate EnhancedKeyUsages");
  if (eku) {
    UINT32 cnt = 0;
    check(FN(eku, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(eku, &cnt) == S_OK && cnt == 2,
          "EKU count is 2");
    HSTRING e0 = 0, e1 = 0;
    FN(eku, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(eku, 0, &e0);
    FN(eku, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(eku, 1, &e1);
    check(e0 && e1 && !lstrcmpW(WindowsGetStringRawBuffer(e0, 0), L"1.3.6.1.5.5.7.3.1") &&
              !lstrcmpW(WindowsGetStringRawBuffer(e1, 0), L"1.3.6.1.5.5.7.3.2"),
          "EKU OIDs match independent DER");
    WindowsDeleteString(e0);
    WindowsDeleteString(e1);
    rel(eku);
  }
  void *c2 = 0;
  check(((IUnknown *)c)->lpVtbl->QueryInterface(c, &cert2_iid, &c2) == S_OK && c2, "ICertificate2 on san_all");
  if (c2) {
    void *san = 0;
    check(FN(c2, 11, GET)(c2, &san) == S_OK && san, "SAN projection on san_all");
    if (san) {
      // Slot 6: Email, 7: IP, 8: URL, 9: DNS, 10: DirectoryName, 11: UserPrincipalName
      const WCHAR *want_single[] = {L"alice@san.test", L"https://san-all.test/path", L"san-all.test",
                                    L"O=MimeOrg, CN=DirTest", L"alice@corp.test"};
      int slots[] = {6, 8, 9, 10, 11};
      for (int i = 0; i < 5; i++) {
        void *v = 0;
        check(FN(san, slots[i], GET)(san, &v) == S_OK && v, "SAN 6-kind view");
        if (v) {
          UINT32 cnt = 0;
          HSTRING s = 0;
          check(FN(v, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(v, &cnt) == S_OK && cnt == 1,
                "SAN kind count 1");
          check(FN(v, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(v, 0, &s) == S_OK &&
                    !lstrcmpW(WindowsGetStringRawBuffer(s, 0), want_single[i]),
                "SAN email/url/dns/directoryName/UPN exact DER match");
          WindowsDeleteString(s);
          rel(v);
        }
      }
      // IP vector has 2 items: IPv4 127.0.0.2 and IPv6 2001:db8:0:0:0:0:0:1
      void *ipv = 0;
      check(FN(san, 7, GET)(san, &ipv) == S_OK && ipv, "SAN IP view");
      if (ipv) {
        UINT32 cnt = 0;
        HSTRING ip0 = 0, ip1 = 0;
        check(FN(ipv, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(ipv, &cnt) == S_OK && cnt == 2,
              "SAN IP count 2 (IPv4 + IPv6)");
        FN(ipv, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(ipv, 0, &ip0);
        FN(ipv, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(ipv, 1, &ip1);
        check(ip0 && !lstrcmpW(WindowsGetStringRawBuffer(ip0, 0), L"127.0.0.2") && ip1 &&
                  !lstrcmpW(WindowsGetStringRawBuffer(ip1, 0), L"2001:db8:0:0:0:0:0:1"),
              "SAN IPv4 + IPv6 exact projection");
        WindowsDeleteString(ip0);
        WindowsDeleteString(ip1);
        rel(ipv);
      }
      // SubjectAlternativeNameInfo2::get_Extension roundtrip + invalid IPv6 rejected
      void *san2 = 0;
      check(((IUnknown *)san)->lpVtbl->QueryInterface(san, &san2_iid, &san2) == S_OK && san2, "ISubjectAlternativeNameInfo2");
      if (san2) {
        void *ext = 0;
        check(FN(san2, 12, GET)(san2, &ext) == S_OK && ext, "SAN2 get_Extension encodes all 6 kinds");
        if (ext) {
          BYTE *raw = 0;
          UINT32 raw_n = 0;
          check(FN(ext, 11, ARR)(ext, &raw_n, &raw) == S_OK && raw_n > 32, "SAN2 Extension Value non-empty DER");
          CoTaskMemFree(raw);
          rel(ext);
        }
        // Append bad IPv6 ("2001::1:") to mutable IPs vector -> get_Extension must reject with E_INVALIDARG
        void *ips_mut = 0;
        if (SUCCEEDED(FN(san2, 7, GET)(san2, &ips_mut)) && ips_mut) {
          HSTRING bad_ip = hs(L"2001::1:");
          FN(ips_mut, 13, STR)(ips_mut, bad_ip);
          WindowsDeleteString(bad_ip);
          void *bad_ext = 0;
          check(FN(san2, 12, GET)(san2, &bad_ext) == E_INVALIDARG && !bad_ext,
                "malformed IPv6 rejected in SAN2 Extension encoding");
          rel(ips_mut);
        }
        rel(san2);
      }
      rel(san);
    }
    rel(c2);
  }
  rel(c);
}

static void cross_signed_and_chain_order(void) {
  BYTE root_a[4096], ca_self[4096], ca_by_a[4096], ca_exp[4096], leaf_der[4096];
  DWORD n_ra = fixture(L"cross_root_a.der", root_a, sizeof(root_a));
  DWORD n_cs = fixture(L"cross_ca_self.der", ca_self, sizeof(ca_self));
  DWORD n_ca = fixture(L"cross_ca_by_a.der", ca_by_a, sizeof(ca_by_a));
  DWORD n_ce = fixture(L"cross_ca_expired.der", ca_exp, sizeof(ca_exp));
  DWORD n_lf = fixture(L"cross_leaf.der", leaf_der, sizeof(leaf_der));
  if (!n_ra || !n_cs || !n_ca || !n_ce || !n_lf)
    return;

  PCCERT_CONTEXT c_ca = CertCreateCertificateContext(X509_ASN_ENCODING, ca_by_a, n_ca);
  PCCERT_CONTEXT c_ce = CertCreateCertificateContext(X509_ASN_ENCODING, ca_exp, n_ce);
  PCCERT_CONTEXT c_lf = CertCreateCertificateContext(X509_ASN_ENCODING, leaf_der, n_lf);

  BOOL add_ra = fixture_root(1, TRUE);
  BOOL add_cs = add_ra && fixture_root(2, TRUE);
  check(add_ra && add_cs, "install CrossRootA and CrossCA_Self into ROOT");

  // 1. Valid additional store containing CrossCA_ByA (same subject+key as CrossCA_Self in ROOT)
  //    MUST win over CrossCA_Self -> 3-element chain Leaf -> CrossCA_ByA (0x1001) -> CrossRootA (0x1000)
  HCERTSTORE extra_valid = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, 0);
  CertAddCertificateContextToStore(extra_valid, c_ca, CERT_STORE_ADD_ALWAYS, 0);
  CERT_CHAIN_PARA para = {sizeof(para)};
  PCCERT_CHAIN_CONTEXT chain = 0;
  check(CertGetCertificateChain(0, c_lf, 0, extra_valid, &para, 0, 0, &chain) && chain &&
            chain->rgpChain[0]->cElement == 3,
        "473e1614: valid additional cross-signed issuer preferred over ROOT (3 elements)");
  if (chain && chain->rgpChain[0]->cElement == 3) {
    const CRYPT_INTEGER_BLOB *ser = &chain->rgpChain[0]->rgpElement[1]->pCertContext->pCertInfo->SerialNumber;
    check(ser->cbData == 2 && ser->pbData[0] == 0x01 && ser->pbData[1] == 0x10,
          "473e1614: element[1] is cross-signed issuer serial 0x1001");
    CertFreeCertificateChain(chain);
  }
  CertCloseStore(extra_valid, 0);

  // 2. Expired cross-signed CA in additional store MUST NOT beat valid CrossCA_Self in ROOT -> 2 elements
  HCERTSTORE extra_exp = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, 0);
  CertAddCertificateContextToStore(extra_exp, c_ce, CERT_STORE_ADD_ALWAYS, 0);
  chain = 0;
  check(CertGetCertificateChain(0, c_lf, 0, extra_exp, &para, 0, 0, &chain) && chain &&
            chain->rgpChain[0]->cElement == 2,
        "473e1614: expired additional issuer falls back to valid ROOT (2 elements)");
  if (chain && chain->rgpChain[0]->cElement >= 2) {
    const CRYPT_INTEGER_BLOB *ser = &chain->rgpChain[0]->rgpElement[1]->pCertContext->pCertInfo->SerialNumber;
    check(ser->cbData == 2 && ser->pbData[0] == 0x02 && ser->pbData[1] == 0x20,
          "473e1614: fallback element[1] is CrossCA_Self serial 0x2002");
    CertFreeCertificateChain(chain);
  }
  CertCloseStore(extra_exp, 0);

  // 3. WinRT BuildChainAsync GetCertificates(includeRoot=TRUE vs FALSE) + Validate() (2029d33a)
  void *wrt_leaf = cert_from_der(leaf_der, n_lf);
  if (wrt_leaf) {
    void *op = 0;
    check(FN(wrt_leaf, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(wrt_leaf, 0, &op) == S_OK && op,
          "2029d33a: BuildChainAsync on cross_leaf");
    if (op) {
      IAsyncInfo *info = 0;
      ((IUnknown *)op)->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
      AsyncStatus st = AsyncStatus_Started;
      for (int i = 0; info && i < 500 && st == AsyncStatus_Started; i++) {
        info->lpVtbl->get_Status(info, &st);
        Sleep(10);
      }
      void *wchain = 0;
      check(FN(op, 8, GET)(op, &wchain) == S_OK && wchain, "2029d33a: BuildChainAsync result");
      if (wchain) {
        INT32 val_st = -1;
        check(FN(wchain, 6, HRESULT(STDMETHODCALLTYPE *)(void *, INT32 *))(wchain, &val_st) == S_OK &&
                  (val_st == 0 || val_st == 12),
              "2029d33a: CertificateChain.Validate() returns Success(0) or RevocationInformationMissing(12)");
        void *with_root = 0, *no_root = 0;
        check(FN(wchain, 8, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN, void **))(wchain, TRUE, &with_root) == S_OK &&
                  with_root,
              "2029d33a: GetCertificates(includeRoot=TRUE)");
        check(FN(wchain, 8, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN, void **))(wchain, FALSE, &no_root) == S_OK &&
                  no_root,
              "2029d33a: GetCertificates(includeRoot=FALSE)");
        UINT32 n_with = 0, n_no = 0;
        if (with_root)
          FN(with_root, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(with_root, &n_with);
        if (no_root)
          FN(no_root, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(no_root, &n_no);
        check(n_with == 2 && n_no == 1, "2029d33a: chain order count with_root=2, without_root=1");
        rel(with_root);
        rel(no_root);
        rel(wchain);
      }
      rel(info);
      rel(op);
    }
    rel(wrt_leaf);
  }

  if (add_ra && !fixture_root(1, FALSE))
    failures++;
  if (add_cs && !fixture_root(2, FALSE))
    failures++;
  CertFreeCertificateContext(c_ca);
  CertFreeCertificateContext(c_ce);
  CertFreeCertificateContext(c_lf);
}
static const GUID filter4_iid = {
    0x9fe36ccf,
    0x2983,
    0x4893,
    {0x94, 0x1f, 0xeb, 0x51, 0x8c, 0xa8, 0xce, 0xf9}};
static const GUID client_factory = {
    0xc30c4eca, 0xe3fa, 0x4f99, {0xaf, 0xb4, 0x63, 0xcc, 0x65, 0, 0x94, 0x62}};
static const GUID uri_factory = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 3, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
typedef struct {
  const void *vt;
  LONG refs, calls;
  BOOL reject;
} VALIDATOR;
static ULONG STDMETHODCALLTYPE va(VALIDATOR *v) {
  return InterlockedIncrement(&v->refs);
}
static ULONG STDMETHODCALLTYPE vr(VALIDATOR *v) {
  return InterlockedDecrement(&v->refs);
}
static HRESULT STDMETHODCALLTYPE vq(VALIDATOR *v, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = v;
  va(v);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE invoke_validation(VALIDATOR *v, void *sender,
                                                   void *args) {
  InterlockedIncrement(&v->calls);
  void *cert = 0;
  check(FN(args, 7, GET)(args, &cert) == S_OK && cert,
        "custom-validation gets server Certificate");
  rel(cert);
  if (v->reject)
    check(FN(args, 11, HRESULT(STDMETHODCALLTYPE *)(void *))(args) == S_OK,
          "explicit Reject branch");
  return S_OK;
}
static const void *vv[] = {vq, va, vr, invoke_validation};
static void custom_validation(void) {
  for (int reject = 0; reject < 2; reject++) {
    void *filter = activate(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter"),
         *f4 = 0, *client = 0, *uri = 0, *op = 0;
    if (!filter)
      continue;
    check(((IUnknown *)filter)
                      ->lpVtbl->QueryInterface(filter, &filter4_iid, &f4) ==
                  S_OK &&
              f4,
          "filter4 validation interface");
    void *f = factory(L"Windows.Web.Http.HttpClient", &client_factory);
    if (f) {
      check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
                f, filter, &client) == S_OK &&
                client,
            "client with chosen filter");
      rel(f);
    }
    VALIDATOR v = {vv, 1, 0, reject};
    INT64 token = 0;
    if (f4)
      check(FN(f4, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(
                f4, &v, &token) == S_OK,
            "register validation handler");
    f = factory(L"Windows.Foundation.Uri", &uri_factory);
    HSTRING url = hs(L"https://localhost:18443/");
    if (f) {
      FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))(f, url,
                                                                       &uri);
      rel(f);
    }
    WindowsDeleteString(url);
    if (client && uri) {
      check(
          FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
              client, uri, &op) == S_OK &&
              op,
          "validation request");
      if (op) {
        IAsyncInfo *info = 0;
        ((IUnknown *)op)
            ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
        AsyncStatus status = AsyncStatus_Started;
        for (int i = 0; info && i < 1000 && status == AsyncStatus_Started;
             i++) {
          info->lpVtbl->get_Status(info, &status);
          Sleep(10);
        }
        HSTRING text = 0;
        HRESULT hr = FN(op, 10, GET)(op, (void **)&text);
        check(v.calls == 1, "validation called exactly once");
        check(reject ? hr == (HRESULT)0x800c000e && status == AsyncStatus_Error
                     : hr == S_OK && status == AsyncStatus_Completed &&
                           !lstrcmpW(WindowsGetStringRawBuffer(text, 0),
                                     L"batch9-tls-ok"),
              "validation acceptance or rejection governs result");
        WindowsDeleteString(text);
        rel(info);
        rel(op);
      }
    }
    if (f4) {
      check(FN(f4, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(f4, token) ==
                S_OK,
            "unregister validation");
      rel(f4);
    }
    rel(uri);
    rel(client);
    rel(filter);
    check(v.refs == 1, "validation handler reference released");
  }
}
static void offline_chain(const BYTE *der, DWORD n) {
  PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, der, n);
  BOOL added = fixture_root(0, TRUE);
  check(added, "install isolated exact-match root");
  PCCERT_CHAIN_CONTEXT chain = 0;
  CERT_CHAIN_PARA para = {sizeof(para)};
  check(CertGetCertificateChain(0, cert, 0, 0, &para, 0, 0, &chain) && chain,
        "offline root chain");
  if (chain) {
    check(chain->rgpChain[0]->rgpElement[0]->TrustStatus.dwInfoStatus &
              CERT_TRUST_HAS_EXACT_MATCH_ISSUER,
          "root AKI issuer and serial yield exact issuer match");
    CertFreeCertificateChain(chain);
  }
  BYTE leafder[4096];
  DWORD leafn = fixture(L"leaf2.der", leafder, sizeof(leafder));
  PCCERT_CONTEXT leaf =
      CertCreateCertificateContext(X509_ASN_ENCODING, leafder, leafn);
  chain = 0;
  check(CertGetCertificateChain(0, leaf, 0, 0, &para,
                                CERT_CHAIN_REVOCATION_CHECK_END_CERT, 0,
                                &chain) &&
            chain,
        "chain without any revocation URL");
  if (chain) {
    check(chain->TrustStatus.dwErrorStatus & CERT_TRUST_IS_OFFLINE_REVOCATION,
          "missing revocation endpoint is offline");
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = {sizeof(ssl), AUTHTYPE_SERVER,
                                            SECURITY_FLAG_IGNORE_REVOCATION,
                                            L"leaf.gr-contract.test"};
    CERT_CHAIN_POLICY_PARA policy = {sizeof(policy), 0, &ssl};
    CERT_CHAIN_POLICY_STATUS st = {sizeof(st)};
    check(CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain,
                                           &policy, &st) &&
              st.dwError == (DWORD)CRYPT_E_REVOCATION_OFFLINE,
          "SSL IGNORE_REVOCATION preserves offline failure");
    CertFreeCertificateChain(chain);
  }
  if (added && !fixture_root(0, FALSE))
    failures++;
  CertFreeCertificateContext(leaf);
  CertFreeCertificateContext(cert);
}
static void wininet_chain(void) {
  BYTE der[4096];
  DWORD n = fixture(L"server.der", der, sizeof(der));
  if (!n)
    return;
  BOOL added = fixture_root(3, TRUE);
  check(added, "install TLS fixture root");
  HINTERNET session = InternetOpenW(L"GR certificate",
                                    INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0),
            conn = InternetConnectW(session, L"localhost", 18443, 0, 0,
                                    INTERNET_SERVICE_HTTP, 0, 0),
            req = HttpOpenRequestW(conn, L"GET", L"/", 0, 0, 0,
                                   INTERNET_FLAG_SECURE, 0);
  check(req && HttpSendRequestW(req, 0, 0, 0, 0), "WinINet trusted request");
  PCCERT_CHAIN_CONTEXT chain = 0;
  DWORD size = sizeof(chain);
  check(InternetQueryOptionW(req, INTERNET_OPTION_SERVER_CERT_CHAIN_CONTEXT,
                             &chain, &size) &&
            chain && size == sizeof(chain),
        "WinINet certificate chain pointer width");
  if (chain) {
    check(chain->cChain == 1 && chain->rgpChain[0]->cElement == 1,
          "server chain count");
    PCCERT_CONTEXT cert = chain->rgpChain[0]->rgpElement[0]->pCertContext;
    BOOL equal = cert->cbCertEncoded == n;
    for (DWORD i = 0; equal && i < n; i++)
      equal = cert->pbCertEncoded[i] == der[i];
    check(equal, "WinINet chain DER exact fixture match");
    CertFreeCertificateChain(chain);
  }
  InternetCloseHandle(req);
  InternetCloseHandle(conn);
  InternetCloseHandle(session);
  custom_validation();
  if (added && !fixture_root(3, FALSE))
    failures++;
}
void mainCRTStartup(void) {
  run_root_helper(ARRAYSIZE(fixture_roots));
  RoInitialize(RO_INIT_MULTITHREADED);
  BYTE der[8192];
  DWORD n = fixture(L"cert.der", der, sizeof(der));
  if (n) {
    query_cert(der, n);
    encoded_query(der, n);
    certificate(der, n);
    offline_chain(der, n);
  }
  extensions();
  san_full_matrix();
  cross_signed_and_chain_order();
  wininet_chain();
  RoUninitialize();
  check(!failures, "BATCH9C CERT CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
