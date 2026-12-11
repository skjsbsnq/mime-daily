/* Controlled loopback TLS fixture; certificate identities must survive neither
 * an explicit replacement nor an explicit no-certificate decision in a pool. */
#include <mime/win32/ncrypt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/winhttp.h>
#include "batch9c-test-root.h"

static const WCHAR *const fixture_roots[] = {L"client-root.der"};
static NCRYPT_PROV_HANDLE provider;
DECLSPEC_IMPORT SECURITY_STATUS WINAPI NCryptImportKey(NCRYPT_PROV_HANDLE,
                                                       NCRYPT_KEY_HANDLE,
                                                       LPCWSTR, void *,
                                                       NCRYPT_KEY_HANDLE *,
                                                       PBYTE, DWORD, DWORD);
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static DWORD load(const WCHAR *name, BYTE *buf, DWORD cap) {
  WCHAR path[1024];
  GetModuleFileNameW(0, path, 1024);
  WCHAR *p = path + lstrlenW(path);
  while (p > path && p[-1] != L'\\')
    --p;
  lstrcpyW(p, name);
  HANDLE f =
      CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  DWORD n = 0;
  if (f != INVALID_HANDLE_VALUE) {
    ReadFile(f, buf, cap, &n, 0);
    CloseHandle(f);
  }
  return n;
}
static NCRYPT_KEY_HANDLE identity(const WCHAR *name, PCCERT_CONTEXT *cert) {
  BYTE b[8192];
  WCHAR file[64];
  lstrcpyW(file, name);
  lstrcatW(file, L".blob");
  DWORD n = load(file, b, sizeof(b));
  NCRYPT_KEY_HANDLE key = 0;
  if (!n ||
      NCryptImportKey(provider, 0, L"RSAFULLPRIVATEBLOB", 0, &key, b, n, 0))
    return 0;
  lstrcpyW(file, name);
  lstrcatW(file, L".der");
  n = load(file, b, sizeof(b));
  *cert = n ? CertCreateCertificateContext(X509_ASN_ENCODING, b, n) : 0;
  if (!*cert || !CertSetCertificateContextProperty(
                    *cert, CERT_NCRYPT_KEY_HANDLE_PROP_ID, 0, &key)) {
    if (*cert)
      CertFreeCertificateContext(*cert);
    *cert = 0;
    NCryptFreeObject(key);
    return 0;
  }
  return key;
}
static void diagnostic(const char *stage, DWORD code, const char *body) {
  char hex[11] = "0x00000000";
  for (int i = 0; i < 8; i++)
    hex[9 - i] = "0123456789abcdef"[(code >> (i * 4)) & 15];
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, stage, lstrlenA(stage), 0, 0);
  WriteFile(o, " ", 1, 0, 0);
  WriteFile(o, hex, 10, 0, 0);
  WriteFile(o, " ", 1, 0, 0);
  WriteFile(o, body, lstrlenA(body), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
}
static BOOL get(HINTERNET session, USHORT port, BOOL set, PCCERT_CONTEXT cert,
                const char *expected) {
  HINTERNET c = WinHttpConnect(session, L"localhost", port, 0),
            r = c ? WinHttpOpenRequest(c, L"GET", L"/identity", 0, 0, 0,
                                       WINHTTP_FLAG_SECURE)
                  : 0;
  BOOL ok = r != 0;
  const char *stage = "create";
  if (ok && set) {
    stage = "set cert";
    ok = WinHttpSetOption(r, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, (void *)cert,
                          cert ? sizeof(*cert) : 0);
  }
  if (ok) {
    stage = "send";
    ok = WinHttpSendRequest(r, 0, 0, 0, 0, 0, 0);
  }
  if (ok) {
    stage = "receive";
    ok = WinHttpReceiveResponse(r, 0);
  }
  char body[128] = {0};
  DWORD n = 0;
  if (ok) {
    stage = "read identity";
    ok = WinHttpReadData(r, body, sizeof(body) - 1, &n) &&
         n == (DWORD)lstrlenA(expected) && !lstrcmpA(body, expected);
  }
  if (ok) {
    stage = "read end";
    DWORD end = 1;
    ok = WinHttpReadData(r, body, sizeof(body), &end) && end == 0;
  }
  if (!ok)
    diagnostic(stage, GetLastError(), body);
  if (r)
    WinHttpCloseHandle(r);
  if (c)
    WinHttpCloseHandle(c);
  return ok;
}
void mainCRTStartup(void) {
  run_root_helper(ARRAYSIZE(fixture_roots));
  BOOL root = fixture_root(0, TRUE);
  PCCERT_CONTEXT a = 0, b = 0;
  check(root, "controlled root installed");
  check(!NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0),
        "key provider");
  NCRYPT_KEY_HANDLE sa = identity(L"client-a", &a),
                    sb = identity(L"client-b", &b);
  check(a && b, "two client keys imported");
  if (root && a && b)
    for (unsigned i = 0; i < 2; i++) {
      HINTERNET s = WinHttpOpen(L"Batch9 client certificate probe",
                                WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
      DWORD protocol = i ? WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
                         : WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
      WinHttpSetOption(s, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocol,
                       sizeof(protocol));
      WinHttpSetTimeouts(s, 4000, 4000, 4000, 4000);
      USHORT port = i ? 18544 : 18543;
      check(get(s, port, TRUE, 0, "none"), "explicit empty certificate");
      check(get(s, port, TRUE, a, "client-a"),
            "pooled none changes to client A");
      check(get(s, port, TRUE, a, "client-a"), "same identity pooled reuse");
      check(get(s, port, TRUE, b, "client-b"),
            "pooled client A changes to client B");
      check(get(s, port, FALSE, 0, "client-b"),
            "unspecified certificate carries session identity");
      check(get(s, port, TRUE, 0, "none"),
            "explicit empty clears cached client identity");
      WinHttpCloseHandle(s);
    }
  if (a)
    CertFreeCertificateContext(a);
  if (b)
    CertFreeCertificateContext(b);
  if (sa)
    NCryptFreeObject(sa);
  if (sb)
    NCryptFreeObject(sb);
  if (provider)
    NCryptFreeObject(provider);
  if (root && !fixture_root(0, FALSE))
    failures++;
  check(!failures, "BATCH9C CLIENT CERT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
