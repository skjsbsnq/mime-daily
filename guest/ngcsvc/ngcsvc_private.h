#ifndef MIME_NGCSVC_PRIVATE_H
#define MIME_NGCSVC_PRIVATE_H

#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/rpc.h>
#include <mime/win32/ncrypt.h>
#include <mime/win32/bcrypt.h>

#define TOKEN_QUERY 0x0008
#define TokenIsAppContainer 29
#define SDDL_REVISION_1 1

#define NTE_NO_KEY ((LONG)0x80090011)
#define NTE_BAD_TYPE ((LONG)0x8009000A)
#define NGC_E_INVALIDARG ((LONG)0x80070057)

#define NGC_MAX_NAME 1075
#define NGC_MAX_PART 260

WINBASEAPI BOOL WINAPI OpenThreadToken(HANDLE thread, DWORD access, BOOL as_self, PHANDLE token);
WINBASEAPI BOOL WINAPI GetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length, PDWORD returned);
WINBASEAPI BOOL WINAPI ConvertSidToStringSidW(PSID sid, LPWSTR *text);
WINBASEAPI BOOL WINAPI ConvertStringSidToSidW(LPCWSTR text, PSID *sid);
WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                            PSECURITY_DESCRIPTOR *sd, PULONG size);
WINBASEAPI BOOL WINAPI EqualSid(PSID a, PSID b);

extern RPC_IF_HANDLE NgcKsp_s_ifspec;

/* a key name: the sid of its user, the container, the domain of the identity provider, the tenant and the user,
 * between slashes. the sid and the container may be left out. */
typedef struct NGC_KEY_NAME {
    PSID Sid;
    GUID Container;
    size_t Domain, Tenant, User;
} NGC_KEY_NAME;

#define NGC_RSA_BITS 2048

typedef struct NGC_KEY_RECORD {
    BYTE Digest[32];
    BYTE Generation[12];
} NGC_KEY_RECORD;

void NgcKspInit(void);
LONG NgcParseKeyName(const WCHAR *text, NGC_KEY_NAME *name);
void NgcFreeKeyName(NGC_KEY_NAME *name);
LONG NgcStatusFromHresult(LONG hr);
LONG NgcCheckNamedCaller(handle_t binding);
LONG NgcIdentifyKeyName(PSID owner, const WCHAR *name, NGC_KEY_RECORD *record);
LONG NgcCryptoStatus(NTSTATUS status);
LONG NgcStoreIdentify(PSID owner, const WCHAR *name, NGC_KEY_RECORD *record);
LONG NgcStoreStatus(void);
LONG NgcStoreExists(PSID owner, const NGC_KEY_RECORD *record);
LONG NgcStoreLoad(PSID owner, NGC_KEY_RECORD *record, BCRYPT_KEY_HANDLE *key);
LONG NgcStoreSave(handle_t binding, PSID owner, NGC_KEY_RECORD *record, BCRYPT_KEY_HANDLE key, BOOL overwrite);
LONG NgcStoreDelete(handle_t binding, PSID owner, const NGC_KEY_RECORD *record);

#endif
