#ifndef MIME_PASSPORT_RPC_H
#define MIME_PASSPORT_RPC_H
#include <mime/win32/ncrypt.h>
#define PASSPORT_PROVIDER_NAME L"Microsoft Passport Key Storage Provider"
/* NCrypt's other handles are aligned heap objects. */
static inline BOOL PassportHandle(NCRYPT_HANDLE h) { return (h & 3) == 1; }
LONG PassportOpen(NCRYPT_PROV_HANDLE *out, DWORD flags);
LONG PassportCreate(NCRYPT_HANDLE provider, NCRYPT_KEY_HANDLE *out, LPCWSTR alg, LPCWSTR name, DWORD spec, DWORD flags);
LONG PassportOpenKey(NCRYPT_HANDLE provider, NCRYPT_KEY_HANDLE *out, LPCWSTR name, DWORD spec, DWORD flags);
LONG PassportClose(NCRYPT_HANDLE h);
LONG PassportDelete(NCRYPT_HANDLE h, DWORD flags);
LONG PassportFinalize(NCRYPT_HANDLE h, DWORD flags);
LONG PassportGet(NCRYPT_HANDLE h, LPCWSTR property, BYTE *out, DWORD size, DWORD *used, DWORD flags);
LONG PassportSet(NCRYPT_HANDLE h, LPCWSTR property, BYTE *input, DWORD size, DWORD flags);
LONG PassportSign(NCRYPT_HANDLE h, void *padding, BYTE *hash, DWORD bytes, BYTE *out, DWORD size, DWORD *used, DWORD flags);
LONG PassportExport(NCRYPT_HANDLE h, LPCWSTR type, BYTE *out, DWORD size, DWORD *used, DWORD flags);
BOOL PassportIsKey(NCRYPT_HANDLE h);
LONG PassportImport(NCRYPT_HANDLE h, NCRYPT_KEY_HANDLE unwrap, LPCWSTR type, void *params, NCRYPT_KEY_HANDLE *out,
                    PBYTE data, DWORD size, DWORD flags);
LONG PassportDecrypt(NCRYPT_HANDLE h, PBYTE input, DWORD size, void *padding, PBYTE output, DWORD capacity,
                     DWORD *result, DWORD flags);
LONG PassportSecretAgreement(NCRYPT_HANDLE priv, NCRYPT_HANDLE pub, NCRYPT_SECRET_HANDLE *out, DWORD flags);
#endif
