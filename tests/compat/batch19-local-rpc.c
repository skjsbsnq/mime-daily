#include <mime/win32/bcrypt.h>
#include <mime/win32/ncrypt.h>
#include <mime/ntapi.h>
#include <mime/win32/ndrtypes.h>
#include <mime/win32/objidl.h>
#include <mime/win32/rpcproxy.h>
#include "../../guest/lib/localrpc/client.h"
#define KEYSVC_CLIENT_ONLY
#define CATDB_CLIENT_ONLY
#include "../../gen/cryptsvc/cryptsvc.h"

WINBASEAPI BOOL WINAPI RevertToSelf(void);
NCRYPTAPI LONG WINAPI NCryptSignHash(NCRYPT_KEY_HANDLE, void *, BYTE *, DWORD, BYTE *, DWORD, DWORD *, DWORD);
NCRYPTAPI LONG WINAPI NCryptExportKey(NCRYPT_KEY_HANDLE, NCRYPT_KEY_HANDLE, LPCWSTR, void *, BYTE *, DWORD, DWORD *, DWORD);
NCRYPTAPI LONG WINAPI NCryptImportKey(NCRYPT_PROV_HANDLE, NCRYPT_KEY_HANDLE, LPCWSTR, void *, NCRYPT_KEY_HANDLE *, BYTE *, DWORD, DWORD);
NCRYPTAPI LONG WINAPI NCryptDecrypt(NCRYPT_KEY_HANDLE, BYTE *, DWORD, void *, BYTE *, DWORD, DWORD *, DWORD);
NCRYPTAPI LONG WINAPI NCryptSecretAgreement(NCRYPT_KEY_HANDLE, NCRYPT_KEY_HANDLE, NCRYPT_SECRET_HANDLE *, DWORD);
#ifndef NTE_BAD_TYPE
#define NTE_BAD_TYPE ((LONG)0x8009000AL)
#endif

static const WCHAR provider_name[] = L"Microsoft Passport Key Storage Provider";

static void message(const char *text)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &written, nullptr);
}

static void trace(const char *step)
{
    char line[160];
    _snprintf(line, sizeof(line), "Batch19 %s\r\n", step);
    message(line);
}

static BOOL check_status(const char *step, LONG actual, LONG expected)
{
    if (actual == expected)
        return TRUE;
    char line[160];
    _snprintf(line, sizeof(line), "FAIL %s returned 0x%08lx, expected 0x%08lx\r\n",
              step, (ULONG)actual, (ULONG)expected);
    message(line);
    return FALSE;
}

#define CHECK(step, expected, call) (trace(step), check_status(step, (call), (expected)))

void *WINAPI MIDL_user_allocate(size_t n) { return LocalAlloc(LMEM_FIXED, n); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

static unsigned fault_allocations, fault_frees;
static void *fault_allocated[8];
static ULONG fault_freed_mask;
static void *raise_on_free;
static BOOL fault_inputs_valid, unexpected_free, cleanup_raised;
static const char fault_output[] = "manager-owned";

static void *WINAPI fault_allocate(size_t size)
{
    void *memory = MIDL_user_allocate(size);
    if (memory) {
        if (fault_allocations < ARRAYSIZE(fault_allocated))
            fault_allocated[fault_allocations] = memory;
        ++fault_allocations;
    }
    return memory;
}

static void WINAPI fault_free(void *memory)
{
    ++fault_frees;
    for (unsigned i = 0; i < fault_allocations && i < ARRAYSIZE(fault_allocated); i++) {
        if (memory != fault_allocated[i] || (fault_freed_mask & (1u << i)))
            continue;
        fault_freed_mask |= 1u << i;
        BOOL raise = memory == raise_on_free;
        MIDL_user_free(memory);
        if (raise) {
            cleanup_raised = TRUE;
            RpcRaiseException(RPC_S_CALL_FAILED);
        }
        return;
    }
    unexpected_free = TRUE;
}

static void reset_cleanup_observations(void)
{
    fault_allocations = fault_frees = fault_freed_mask = 0;
    raise_on_free = nullptr;
    fault_inputs_valid = unexpected_free = cleanup_raised = FALSE;
}

static BOOL check_cleanup(unsigned count, BOOL raises)
{
    BOOL ok = check_status("stub allocations", fault_allocations, count) &
              check_status("stub free calls", fault_frees, count) &
              check_status("original allocations released", fault_freed_mask, (1u << count) - 1) &
              check_status("unexpected free", unexpected_free, FALSE) &
              check_status("cleanup callback raised", cleanup_raised, raises);
    /* Dispose of any outstanding fixture allocations before running the next case. */
    for (unsigned i = 0; i < fault_allocations && i < ARRAYSIZE(fault_allocated); i++)
        if (!(fault_freed_mask & (1u << i)))
            MIDL_user_free(fault_allocated[i]);
    return ok;
}

static void WINAPI fault_manager(const char *first, const char *second, const char **output)
{
    fault_inputs_valid = !strcmp(first, "one") && !strcmp(second, "two");
    *output = fault_output;
    RpcRaiseException(RPC_S_PROCNUM_OUT_OF_RANGE);
}

static BOOL manager_fault_cleanup(void)
{
    static const unsigned char types[] = {
        FC_RP, FC_SIMPLE_POINTER, FC_C_CSTRING, FC_PAD,
        FC_RP, FC_POINTER_DEREF | FC_ALLOCED_ON_STACK, 2, 0,
        FC_UP, FC_SIMPLE_POINTER, FC_C_CSTRING, FC_PAD,
    };
    static const unsigned char proc[] = {
        FC_AUTO_HANDLE, 0, 0, 0, 3 * sizeof(void *), 0,
        32, 0, 0, 0, OIF_CLIENT_MUST_SIZE | OIF_SERVER_MUST_SIZE, 3,
        PA_IS_IN | PA_MUST_SIZE | PA_MUST_FREE, 0, 0, 0, 0, 0,
        PA_IS_IN | PA_MUST_SIZE | PA_MUST_FREE, 0, sizeof(void *), 0, 0, 0,
        PA_IS_OUT | PA_MUST_SIZE | PA_MUST_FREE, 0, 2 * sizeof(void *), 0, 4, 0,
    };
    static const MIDL_STUB_DESC desc = {
        .pfnAllocate = fault_allocate, .pfnFree = fault_free, .pFormatTypes = types,
    };
    static const unsigned short offsets[] = {0};
    static const SERVER_ROUTINE dispatch[] = {(SERVER_ROUTINE)fault_manager};
    static const MIDL_SERVER_INFO info = {
        .pStubDesc = &desc, .DispatchTable = dispatch, .ProcString = proc, .FmtStringOffset = offsets,
    };
    static const RPC_SERVER_INTERFACE iface = {.Length = sizeof(iface), .InterpreterInfo = &info};
    struct {
        ULONG max, offset, actual;
        char value[4];
    } request[] = {{4, 0, 4, "one"}, {4, 0, 4, "two"}};
    RPC_MESSAGE msg = {
        .DataRepresentation = NDR_LOCAL_DATA_REPRESENTATION,
        .Buffer = request, .BufferLength = sizeof(request), .RpcInterfaceInformation = (void *)&iface,
    };
    reset_cleanup_observations();
    DWORD status = RPC_S_OK;
    __try {
        NdrServerCall2(&msg);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = __exception_code();
    }
    return check_status("manager fault preserved", status, RPC_S_PROCNUM_OUT_OF_RANGE) &
           check_status("manager received both input strings", fault_inputs_valid, TRUE) &
           check_cleanup(2, FALSE);
}

enum cleanup_mode { CLEANUP_SUCCESS, CLEANUP_MANAGER_FAULT, CLEANUP_CALLBACK_FAULT };
static enum cleanup_mode cleanup_case;

static void WINAPI correlated_manager(IUnknown *, const char **items, const char **inout,
                                      const char **output, ULONG *count)
{
    fault_inputs_valid = *count == 2 && !strcmp(items[0], "one") && !strcmp(items[1], "two") &&
                         !strcmp(*inout, "old");
    if (cleanup_case == CLEANUP_SUCCESS) {
        char *value = fault_allocate(4);
        if (!value)
            RpcRaiseException(RPC_S_OUT_OF_MEMORY);
        memcpy(value, "out", 4);
        *output = value;
        return;
    }
    if (cleanup_case == CLEANUP_CALLBACK_FAULT)
        raise_on_free = (void *)items[1];
    *count = 0;
    fault_free((void *)*inout);
    *inout = *output = fault_output;
    RpcRaiseException(RPC_S_PROCNUM_OUT_OF_RANGE);
}

typedef struct {
    ULONG Max, Offset, Actual;
    char Value[4];
} CLEANUP_STRING;

typedef struct {
    ULONG Referent;
    CLEANUP_STRING String;
} CLEANUP_REPLY;

typedef struct {
    IRpcChannelBuffer Base;
    CLEANUP_REPLY Reply[4];
} CLEANUP_CHANNEL;

static HRESULT WINAPI cleanup_get_buffer(IRpcChannelBuffer *channel, RPCOLEMESSAGE *msg, REFIID)
{
    CLEANUP_CHANNEL *fixture = (CLEANUP_CHANNEL *)channel;
    if (msg->cbBuffer > sizeof(fixture->Reply))
        return E_OUTOFMEMORY;
    msg->pvBuffer = fixture->Reply;
    return S_OK;
}

static HRESULT WINAPI cleanup_get_dest_ctx(IRpcChannelBuffer *, DWORD *context, void **data)
{
    *context = MSHCTX_LOCAL;
    *data = nullptr;
    return S_OK;
}

static const IRpcChannelBufferVtbl cleanup_channel_vtable = {
    .GetBuffer = cleanup_get_buffer, .GetDestCtx = cleanup_get_dest_ctx,
};

static BOOL correlated_cleanup(enum cleanup_mode mode)
{
    /* The conformant array's size comes from the count reference unmarshalled after it. */
    static const unsigned char types[] = {
        FC_RP, 0, 2, 0,
        FC_BOGUS_ARRAY, 3, 0, 0,
        FC_TOP_LEVEL_CONFORMANCE | FC_ULONG, FC_DEREFERENCE, 4 * sizeof(void *), 0,
        0xff, 0xff, 0xff, 0xff,
        FC_UP, FC_SIMPLE_POINTER, FC_C_CSTRING, FC_PAD,
        FC_RP, FC_POINTER_DEREF | FC_ALLOCED_ON_STACK, 2, 0,
        FC_UP, FC_SIMPLE_POINTER, FC_C_CSTRING, FC_PAD,
    };
    static const unsigned char proc[] = {
        FC_AUTO_HANDLE, Oi_OBJECT_PROC, 0, 0, 5 * sizeof(void *), 0,
        0, 0, 0, 0, OIF_CLIENT_MUST_SIZE | OIF_SERVER_MUST_SIZE, 4,
        PA_IS_IN | PA_MUST_SIZE | PA_MUST_FREE, 0, sizeof(void *), 0, 0, 0,
        PA_IS_IN | PA_IS_OUT | PA_MUST_SIZE | PA_MUST_FREE, 0x20, 2 * sizeof(void *), 0, 20, 0,
        PA_IS_OUT | PA_MUST_SIZE | PA_MUST_FREE, 0, 3 * sizeof(void *), 0, 20, 0,
        PA_IS_IN | PA_IS_BASETYPE, PA_IS_SIMPLE_REF >> 8, 4 * sizeof(void *), 0, FC_ULONG, 0,
    };
    static const MIDL_STUB_DESC desc = {
        .pfnAllocate = fault_allocate, .pfnFree = fault_free, .pFormatTypes = types,
    };
    static const unsigned short offsets[] = {0};
    static const MIDL_SERVER_INFO info = {
        .pStubDesc = &desc, .ProcString = proc, .FmtStringOffset = offsets,
    };
    static const CInterfaceStubVtbl stub_vtable = {.header = {.pServerInfo = &info}};
    static const SERVER_ROUTINE manager_vtable[] = {(SERVER_ROUTINE)correlated_manager};
    struct { const SERVER_ROUTINE *lpVtbl; } manager = {manager_vtable};
    CStdStubBuffer stub = {.lpVtbl = &stub_vtable.Vtbl, .pvServerObject = (IUnknown *)&manager};
    CLEANUP_CHANNEL channel = {.Base = {&cleanup_channel_vtable}};
    struct {
        ULONG Max, Referents[2];
        CLEANUP_STRING Items[2];
        ULONG InoutReferent;
        CLEANUP_STRING Inout;
        ULONG Count;
    } request = {2, {1, 2}, {{4, 0, 4, "one"}, {4, 0, 4, "two"}}, 3, {4, 0, 4, "old"}, 2};
    RPCOLEMESSAGE msg = {
        .dataRepresentation = NDR_LOCAL_DATA_REPRESENTATION,
        .pvBuffer = &request, .cbBuffer = sizeof(request),
    };
    reset_cleanup_observations();
    cleanup_case = mode;
    DWORD status = RPC_S_OK;
    ULONG phase = 0;
    __try {
        NdrStubCall2((IRpcStubBuffer *)&stub, &channel.Base, (PRPC_MESSAGE)&msg, &phase);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = __exception_code();
    }
    BOOL success = mode == CLEANUP_SUCCESS;
    BOOL ok = check_status("correlated manager status", status, success ? RPC_S_OK : RPC_S_PROCNUM_OUT_OF_RANGE) &
              check_status("correlated stub phase", phase, success ? 2 : 1) &
              check_status("manager received correlated inputs", fault_inputs_valid, TRUE) &
              check_cleanup(success ? 5 : 4, mode == CLEANUP_CALLBACK_FAULT);
    if (success) {
        ok &= check_status("cleanup reply size", msg.cbBuffer, 2 * sizeof(CLEANUP_REPLY));
        ok &= check_status("cleanup reply values",
                           channel.Reply[0].Referent && channel.Reply[1].Referent &&
                           channel.Reply[0].String.Actual == 4 && channel.Reply[1].String.Actual == 4 &&
                           !memcmp(channel.Reply[0].String.Value, "old", 4) &&
                           !memcmp(channel.Reply[1].String.Value, "out", 4), TRUE);
    }
    return ok;
}

static BOOL reject_translation;
static BOOL received_transmitted_value;
static BOOL freed_presented_value;

static void RPC_ENTRY translate_input(PMIDL_STUB_MESSAGE message)
{
    received_transmitted_value = *(const ULONG *)message->pTransmitType == 41;
    if (reject_translation)
        RpcRaiseException(RPC_S_INVALID_BOUND);
    *(ULONG *)message->pPresentedType = 42;
}

static void RPC_ENTRY free_presented(PMIDL_STUB_MESSAGE message)
{
    freed_presented_value = *(const ULONG *)message->pPresentedType == 42;
}

static void WINAPI transmitted_manager(IUnknown *, const ULONG *value)
{
    fault_inputs_valid = *value == 42;
}

static BOOL transmitted_cleanup(BOOL reject)
{
    static const unsigned char types[] = {
        FC_RP, 0, 2, 0,
        FC_TRANSMIT_AS, 3, 0, 0, 4, 0, 4, 0, 2, 0,
        FC_ULONG, FC_PAD,
    };
    static const unsigned char proc[] = {
        FC_AUTO_HANDLE, Oi_OBJECT_PROC, 0, 0, 2 * sizeof(void *), 0,
        0, 0, 0, 0, OIF_CLIENT_MUST_SIZE | OIF_SERVER_MUST_SIZE, 1,
        PA_IS_IN | PA_MUST_SIZE | PA_MUST_FREE, 0, sizeof(void *), 0, 0, 0,
    };
    static const XMIT_ROUTINE_QUINTUPLE routines[] = {{
        .pfnTranslateFromXmit = translate_input, .pfnFreeInst = free_presented,
    }};
    static const MIDL_STUB_DESC desc = {
        .pfnAllocate = fault_allocate, .pfnFree = fault_free, .pFormatTypes = types, .aXmitQuintuple = routines,
    };
    static const unsigned short offsets[] = {0};
    static const MIDL_SERVER_INFO info = {
        .pStubDesc = &desc, .ProcString = proc, .FmtStringOffset = offsets,
    };
    static const CInterfaceStubVtbl stub_vtable = {.header = {.pServerInfo = &info}};
    static const SERVER_ROUTINE manager_vtable[] = {(SERVER_ROUTINE)transmitted_manager};
    struct { const SERVER_ROUTINE *lpVtbl; } manager = {manager_vtable};
    CStdStubBuffer stub = {.lpVtbl = &stub_vtable.Vtbl, .pvServerObject = (IUnknown *)&manager};
    CLEANUP_CHANNEL channel = {.Base = {&cleanup_channel_vtable}};
    ULONG wire_value = 41;
    RPCOLEMESSAGE msg = {
        .dataRepresentation = NDR_LOCAL_DATA_REPRESENTATION,
        .pvBuffer = &wire_value, .cbBuffer = sizeof(wire_value),
    };

    reset_cleanup_observations();
    reject_translation = reject;
    received_transmitted_value = freed_presented_value = FALSE;
    DWORD status = RPC_S_OK;
    ULONG phase = 0;
    __try {
        NdrStubCall2((IRpcStubBuffer *)&stub, &channel.Base, (PRPC_MESSAGE)&msg, &phase);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = __exception_code();
    }
    return check_status("transmit translation status", status, reject ? RPC_S_INVALID_BOUND : RPC_S_OK) &
           check_status("translator received decoded value", received_transmitted_value, TRUE) &
           check_status("manager received translated value", fault_inputs_valid, !reject) &
           check_status("presented value destructor ran", freed_presented_value, !reject) &
           check_cleanup(2, FALSE);
}

static DWORD protect(handle_t binding, DWORD operation)
{
    BYTE input = 0, *output = nullptr;
    DWORD size = 0, status;
    __try {
        status = keysvc_SSCertProtectFunction(binding, operation, 0, (WCHAR *)L"", &input, 0, &output, &size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = __exception_code();
    }
    LocalFree(output);
    return status;
}

static BOOL local_packet_channel(void)
{
    static const WCHAR endpoint[] = L"mime-batch19-packet-channel";
    static const WCHAR pipe[] = L"\\\\.\\pipe\\lrpc-mime-batch19-packet-channel";
    RPC_WSTR text = nullptr;
    if (!CHECK("compose local packet binding", RPC_S_OK,
               RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr, (RPC_WSTR)endpoint, nullptr, &text)))
        return FALSE;
    handle_t binding = nullptr;
    BOOL ok = CHECK("construct local packet binding", RPC_S_OK, RpcBindingFromStringBindingW(text, &binding));
    RpcStringFreeW(&text);
    if (!ok)
        return FALSE;
    RPC_SECURITY_QOS qos = {RPC_C_SECURITY_QOS_VERSION_1, RPC_C_QOS_CAPABILITIES_MUTUAL_AUTH,
                            RPC_C_QOS_IDENTITY_STATIC, RPC_C_IMP_LEVEL_IMPERSONATE};
    ok = CHECK("reject unsupported principal for local mutual authentication", RPC_S_UNSUPPORTED_AUTHN_LEVEL,
               RpcBindingSetAuthInfoExW(binding, (RPC_WSTR)L"UntrustedUser", RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                        RPC_C_AUTHN_WINNT, nullptr, RPC_C_AUTHZ_NONE, &qos));
    ok &= CHECK("configure local mutual authentication with static identity", RPC_S_OK,
                RpcBindingSetAuthInfoExW(binding, (RPC_WSTR)L"S-1-5-18", RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                         RPC_C_AUTHN_WINNT, nullptr, RPC_C_AUTHN_WINNT, &qos));
    ok &= CHECK("configure local packet privacy", RPC_S_OK,
                RpcBindingSetAuthInfoW(binding, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_AUTHN_WINNT,
                                        nullptr, RPC_C_AUTHZ_NONE));
    if (ok) {
        ok = CHECK("discover absent local endpoint with privacy requested", RPC_S_NOT_LISTENING,
                   RpcMgmtIsServerListening(binding));
        HANDLE listener = CreateNamedPipeW(pipe, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                          PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 4096, 4096, 0,
                                          nullptr);
        if (listener == INVALID_HANDLE_VALUE) {
            check_status("create ordinary local endpoint", GetLastError(), ERROR_SUCCESS);
            ok = FALSE;
        } else {
            ok &= CHECK("reject a non-system endpoint for local packet privacy", RPC_S_ACCESS_DENIED,
                        RpcMgmtIsServerListening(binding));
            CloseHandle(listener);
        }
    }
    ok &= CHECK("free local packet binding", RPC_S_OK, RpcBindingFree(&binding));
    return ok;
}

static BOOL root_access(BOOL initialize)
{
    handle_t h;
    if (!CHECK("CryptSvc bind", 0, local_rpc_bind(keysvc_c_ifspec, L"CryptSvc", L"keysvc", &h)))
        return FALSE;
    /* The notification op has no side effects. Reach the manager as the real user, then
     * request initialization under Anonymous Logon using the same binding. */
    BOOL ok = CHECK("CryptSvc notification", ERROR_CALL_NOT_IMPLEMENTED, protect(h, 1002));
    if (!CHECK("CryptSvc impersonate anonymous", 0, NtImpersonateAnonymousToken(NtCurrentThread())))
        ok = FALSE;
    else {
        trace("CryptSvc anonymous initialization");
        DWORD status = protect(h, 1);
        if (!CHECK("CryptSvc revert impersonation", 0, RevertToSelf() ? 0 : GetLastError()))
            ExitProcess(2);
        ok &= check_status("CryptSvc anonymous initialization", status, ERROR_ACCESS_DENIED);
    }
    if (initialize) {
        ok &= CHECK("CryptSvc initialize explicitly as the authenticated user", ERROR_SUCCESS, protect(h, 1));
        ok &= CHECK("CryptSvc accept the existing protected catalog", ERROR_SUCCESS, protect(h, 1));
    }
    ok &= CHECK("CryptSvc packet privacy", RPC_S_UNSUPPORTED_AUTHN_LEVEL,
                RpcBindingSetAuthInfoW(h, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_AUTHN_WINNT, nullptr, 0));
    ok &= CHECK("CryptSvc free binding", 0, RpcBindingFree(&h));
    return ok;
}

enum { OUTPUT_SENTINEL = 0xa5 };

static BOOL check_sentinel(const char *step, const BYTE *buffer, SIZE_T length)
{
    for (SIZE_T i = 0; i < length; ++i)
        if (buffer[i] != OUTPUT_SENTINEL)
            return check_status(step, buffer[i], OUTPUT_SENTINEL);
    return TRUE;
}

static BOOL passport_dword_property(const char *step, NCRYPT_HANDLE object, LPCWSTR property, DWORD expected)
{
    BYTE output[16];
    DWORD needed = 0, used = 0, value;
    memset(output, OUTPUT_SENTINEL, sizeof(output));
    trace(step);
    if (!CHECK("property size query", 0, NCryptGetProperty(object, property, nullptr, 0, &needed, 0)) ||
        !check_status("property size", needed, sizeof(value)) ||
        !CHECK("short property buffer", NTE_BUFFER_TOO_SMALL, NCryptGetProperty(object, property, output, 1, &used, 0)) ||
        !check_status("required property size", used, needed) ||
        !check_sentinel("short property buffer preserved", output, sizeof(output)) ||
        !CHECK("oversized property buffer", 0, NCryptGetProperty(object, property, output, sizeof(output), &used, 0)) ||
        !check_status("returned property size", used, needed) ||
        !check_sentinel("property bytes beyond result preserved", output + used, sizeof(output) - used))
        return FALSE;
    memcpy(&value, output, sizeof(value));
    return check_status("property value", value, expected);
}

static BOOL passport_signature(void)
{
    enum { SIGNATURE_BYTES = 256 };
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE key = 0, imported = 0, private_imported = 0;
    NCRYPT_SECRET_HANDLE secret = (NCRYPT_SECRET_HANDLE)(ULONG_PTR)0x1234;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE pub = nullptr, generated = nullptr;
    BYTE digest[32] = {1}, signature[SIGNATURE_BYTES + 16], blob[512];
    BYTE public_again[512], private_blob[2048], cipher[16] = {2};
    DWORD bytes = 0, length = 0, public_size = 0, again_size = 0, private_size = 0, decrypted = 0;
    BCRYPT_PKCS1_PADDING_INFO padding = {BCRYPT_SHA256_ALGORITHM};
    memset(signature, OUTPUT_SENTINEL, sizeof(signature));
    memset(blob, OUTPUT_SENTINEL, sizeof(blob));
    BOOL ok = CHECK("ephemeral open provider", 0, NCryptOpenStorageProvider(&provider, provider_name, 0)) &&
              passport_dword_property("Passport provider implementation type", provider, NCRYPT_IMPL_TYPE_PROPERTY,
                                      NCRYPT_IMPL_SOFTWARE_FLAG) &&
              CHECK("ephemeral create key", 0, NCryptCreatePersistedKey(provider, &key, BCRYPT_RSA_ALGORITHM,
                                                                      nullptr, 0, 0)) &&
              passport_dword_property("Passport key length", key, NCRYPT_LENGTH_PROPERTY, 2048) &&
              CHECK("ephemeral finalize key", 0, NCryptFinalizeKey(key, 0)) &&
              CHECK("ephemeral signature size query", 0,
                    NCryptSignHash(key, &padding, digest, sizeof(digest), nullptr, 0, &bytes, BCRYPT_PAD_PKCS1)) &&
              check_status("ephemeral signature size", bytes, SIGNATURE_BYTES) &&
              CHECK("ephemeral short signature buffer", NTE_BUFFER_TOO_SMALL,
                    NCryptSignHash(key, &padding, digest, sizeof(digest), signature, 1, &bytes, BCRYPT_PAD_PKCS1)) &&
              check_status("ephemeral required signature size", bytes, SIGNATURE_BYTES) &&
              check_sentinel("short signature buffer preserved", signature, sizeof(signature)) &&
              CHECK("ephemeral sign", 0, NCryptSignHash(key, &padding, digest, sizeof(digest), signature,
                                                       sizeof(signature), &bytes, BCRYPT_PAD_PKCS1)) &&
              check_status("ephemeral signed size", bytes, SIGNATURE_BYTES) &&
              check_sentinel("signature bytes beyond result preserved", signature + bytes, sizeof(signature) - bytes) &&
              CHECK("ephemeral public key size query", 0,
                    NCryptExportKey(key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, nullptr, 0, &public_size, 0)) &&
              check_status("public key leaves room for sentinel", public_size < sizeof(blob), TRUE) &&
              CHECK("ephemeral short public key buffer", NTE_BUFFER_TOO_SMALL,
                    NCryptExportKey(key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, blob, 1, &length, 0)) &&
              check_status("ephemeral required public key size", length, public_size) &&
              check_sentinel("short public key buffer preserved", blob, sizeof(blob)) &&
              CHECK("ephemeral export public key", 0, NCryptExportKey(key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr,
                                                                     blob, sizeof(blob), &length, 0)) &&
              check_status("ephemeral exported public key size", length, public_size) &&
              check_sentinel("public key bytes beyond result preserved", blob + length, sizeof(blob) - length) &&
              CHECK("BCrypt open RSA", 0, BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0)) &&
              CHECK("BCrypt import ephemeral public key", 0, BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB,
                                                                                &pub, blob, length, 0)) &&
              CHECK("BCrypt verify ephemeral signature", 0, BCryptVerifySignature(pub, &padding, digest,
                                                                                   sizeof(digest), signature, bytes,
                                                                                   BCRYPT_PAD_PKCS1)) &&
              CHECK("ephemeral decrypt size query", 0,
                    NCryptDecrypt(key, cipher, sizeof(cipher), nullptr, nullptr, 0, &decrypted, 2)) &&
              check_status("ephemeral decrypt required size", decrypted, sizeof(cipher)) &&
              CHECK("ephemeral decrypt unsupported output", NTE_NOT_SUPPORTED,
                    NCryptDecrypt(key, cipher, sizeof(cipher), nullptr, cipher, sizeof(cipher), &decrypted, 2)) &&
              CHECK("ephemeral decrypt bad flags", NTE_BAD_FLAGS,
                    NCryptDecrypt(key, cipher, sizeof(cipher), nullptr, nullptr, 0, &decrypted, 0)) &&
              CHECK("ephemeral secret agreement unsupported", NTE_NOT_SUPPORTED,
                    NCryptSecretAgreement(key, key, &secret, 0)) &&
              check_status("ephemeral secret agreement leaves no secret", secret == 0, TRUE) &&
              CHECK("ephemeral public import", 0,
                    NCryptImportKey(provider, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, &imported, blob, length, 0)) &&
              CHECK("ephemeral imported public export", 0,
                    NCryptExportKey(imported, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, public_again, sizeof(public_again),
                                    &again_size, 0)) &&
              check_status("ephemeral imported public size", again_size, length) &&
              check_status("ephemeral imported public bytes", memcmp(public_again, blob, length), 0) &&
              CHECK("ephemeral unsupported import type", NTE_BAD_TYPE,
                    NCryptImportKey(provider, 0, L"PUBLICBLOB", nullptr, &private_imported, blob, length, 0)) &&
              CHECK("BCrypt generate private key", 0,
                    BCryptGenerateKeyPair(alg, &generated, 2048, 0)) &&
              CHECK("BCrypt finalize private key", 0, BCryptFinalizeKeyPair(generated, 0)) &&
              CHECK("BCrypt private blob size query", 0,
                    BCryptExportKey(generated, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, 0, &private_size, 0)) &&
              check_status("BCrypt private blob fits", private_size > 0 && private_size <= sizeof(private_blob), TRUE) &&
              CHECK("BCrypt export private blob", 0,
                    BCryptExportKey(generated, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, private_blob, sizeof(private_blob),
                                    &private_size, 0)) &&
              CHECK("ephemeral private import", 0,
                    NCryptImportKey(provider, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, &private_imported, private_blob,
                                    private_size, 0)) &&
              CHECK("ephemeral imported private sign", 0,
                    NCryptSignHash(private_imported, &padding, digest, sizeof(digest), signature, sizeof(signature),
                                   &bytes, BCRYPT_PAD_PKCS1)) &&
              check_status("ephemeral imported private signature size", bytes, SIGNATURE_BYTES);
    if (generated) BCryptDestroyKey(generated);
    if (private_imported) ok &= CHECK("ephemeral free imported private key", 0, NCryptFreeObject(private_imported));
    if (imported) ok &= CHECK("ephemeral free imported key", 0, NCryptFreeObject(imported));
    if (pub) BCryptDestroyKey(pub);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (key) ok &= CHECK("ephemeral free key", 0, NCryptFreeObject(key));
    if (provider) ok &= CHECK("ephemeral free provider", 0, NCryptFreeObject(provider));
    return ok;
}

static BOOL passport_rejects_anonymous(NCRYPT_PROV_HANDLE provider, const WCHAR *name)
{
    if (!CHECK("named impersonate anonymous", 0, NtImpersonateAnonymousToken(NtCurrentThread())))
        return FALSE;
    NCRYPT_KEY_HANDLE key = 0;
    trace("named anonymous open");
    LONG status = NCryptOpenKey(provider, &key, name, 0, 0);
    if (!CHECK("named revert impersonation", 0, RevertToSelf() ? 0 : GetLastError()))
        ExitProcess(2);
    if (key)
        NCryptFreeObject(key);
    return (status == NTE_PERM || check_status("named anonymous open", status, HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED))) &&
           check_status("named anonymous open handle present", !!key, FALSE);
}

static BOOL named_passport(void)
{
    static const WCHAR foreign_name[] = L"S-1-5-7//batch19/fixture/key";
    static const WCHAR hardware_name[] = L"/01234567-89ab-cdef-0123-456789abcdef/batch19/fixture/key";
    NCRYPT_PROV_HANDLE provider = 0, second_provider = 0;
    NCRYPT_KEY_HANDLE created = 0, pending = 0, reopened = 0, replacement = 0, probe = 0;
    BCRYPT_KEY_HANDLE public_key = nullptr;
    RPC_WSTR name = nullptr;
    UUID id;
    BCRYPT_PKCS1_PADDING_INFO padding = {BCRYPT_SHA256_ALGORITHM};
    BYTE hash[32] = {2}, signature[256], blob[512];
    DWORD size = 0, impl = 0, export_policy = ~0u;
    BOOL ok = FALSE, persisted = FALSE;

    if (!CHECK("named create UUID", 0, UuidCreate(&id)) ||
        !CHECK("named format UUID", 0, UuidToStringW(&id, &name)) ||
        !CHECK("named open provider", 0, NCryptOpenStorageProvider(&provider, provider_name, 0)) ||
        !CHECK("named provider implementation property", 0,
               NCryptGetProperty(provider, NCRYPT_IMPL_TYPE_PROPERTY, (BYTE *)&impl, sizeof(impl), &size, 0)) ||
        !check_status("named implementation property size", size, sizeof(impl)) ||
        !check_status("named implementation type", impl, NCRYPT_IMPL_SOFTWARE_FLAG) ||
        !CHECK("named foreign SID create", NTE_PERM, NCryptCreatePersistedKey(provider, &probe, L"RSA", foreign_name, 0, 0)) ||
        !CHECK("named foreign SID open", NTE_PERM, NCryptOpenKey(provider, &probe, foreign_name, 0, 0)) ||
        !CHECK("named hardware key create", NTE_NOT_SUPPORTED,
               NCryptCreatePersistedKey(provider, &probe, L"RSA", hardware_name, 0, 0)) ||
        !CHECK("named create key", 0, NCryptCreatePersistedKey(provider, &created, L"RSA", name, 0, 0)) ||
        !CHECK("named create second pending key", 0, NCryptCreatePersistedKey(provider, &pending, L"RSA", name, 0, 0)) ||
        !CHECK("named open before finalize", NTE_BAD_KEYSET, NCryptOpenKey(provider, &probe, name, 0, 0)) ||
        !CHECK("named sign before finalize", NTE_BAD_KEY_STATE,
               NCryptSignHash(created, &padding, hash, sizeof(hash), nullptr, 0, &size, BCRYPT_PAD_PKCS1)) ||
        !CHECK("named finalize key", 0, NCryptFinalizeKey(created, 0)))
        goto done;
    persisted = TRUE;
    if (!CHECK("named finalize duplicate", NTE_EXISTS, NCryptFinalizeKey(pending, 0)) ||
        !CHECK("named delete pending key", 0, NCryptDeleteKey(pending, 0)))
        goto done;
    pending = 0;
    if (!CHECK("named create duplicate", NTE_EXISTS, NCryptCreatePersistedKey(provider, &probe, L"RSA", name, 0, 0)) ||
        !passport_rejects_anonymous(provider, name) ||
        !CHECK("named export policy property", 0, NCryptGetProperty(created, NCRYPT_EXPORT_POLICY_PROPERTY,
                                                                    (BYTE *)&export_policy, sizeof(export_policy), &size, 0)) ||
        !check_status("named export policy property size", size, sizeof(export_policy)) ||
        !check_status("named export policy", export_policy, 0) ||
        !CHECK("named private export", NTE_NOT_SUPPORTED,
               NCryptExportKey(created, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, blob, sizeof(blob), &size, 0)) ||
        !CHECK("named public export", 0, NCryptExportKey(created, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, blob, sizeof(blob),
                                                        &size, 0)) ||
        !CHECK("BCrypt import named public key", 0,
               BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, nullptr, BCRYPT_RSAPUBLIC_BLOB, &public_key, blob, size, 0)))
        goto done;
    if (!CHECK("named free created key", 0, NCryptFreeObject(created)))
        goto done;
    created = 0;
    if (!CHECK("named free first provider", 0, NCryptFreeObject(provider)))
        goto done;
    provider = 0;
    if (!CHECK("named open second provider", 0, NCryptOpenStorageProvider(&second_provider, provider_name, 0)) ||
        !CHECK("named reopen key", 0, NCryptOpenKey(second_provider, &reopened, name, 0, 0)) ||
        !CHECK("named signature size query", 0,
               NCryptSignHash(reopened, &padding, hash, sizeof(hash), nullptr, 0, &size, BCRYPT_PAD_PKCS1)) ||
        !check_status("named signature size", size, sizeof(signature)) ||
        !CHECK("named short signature buffer", NTE_BUFFER_TOO_SMALL,
               NCryptSignHash(reopened, &padding, hash, sizeof(hash), signature, 1, &size, BCRYPT_PAD_PKCS1)) ||
        !check_status("named required signature size", size, sizeof(signature)) ||
        !CHECK("named sign reopened key", 0,
               NCryptSignHash(reopened, &padding, hash, sizeof(hash), signature, sizeof(signature), &size, BCRYPT_PAD_PKCS1)) ||
        !CHECK("BCrypt verify named signature", 0,
               BCryptVerifySignature(public_key, &padding, hash, sizeof(hash), signature, size, BCRYPT_PAD_PKCS1)) ||
        !CHECK("named create replacement", 0, NCryptCreatePersistedKey(second_provider, &replacement, L"RSA", name,
                                                                       0, NCRYPT_OVERWRITE_KEY_FLAG)) ||
        !CHECK("named finalize replacement", 0, NCryptFinalizeKey(replacement, 0)) ||
        !CHECK("named delete stale key", NTE_NOT_FOUND, NCryptDeleteKey(reopened, 0)) ||
        !CHECK("named sign with stale key", NTE_BAD_KEY_STATE,
               NCryptSignHash(reopened, &padding, hash, sizeof(hash), nullptr, 0, &size, BCRYPT_PAD_PKCS1)) ||
        !CHECK("named delete with machine flag", NTE_BAD_FLAGS, NCryptDeleteKey(replacement, NCRYPT_MACHINE_KEY_FLAG)) ||
        !check_status("named replacement handle present", !!NCryptIsKeyHandle(replacement), TRUE) ||
        !CHECK("named delete replacement", 0, NCryptDeleteKey(replacement, 0)))
        goto done;
    persisted = FALSE;
    ok = check_status("named deleted handle present", !!NCryptIsKeyHandle(replacement), FALSE) &&
         CHECK("named open deleted key", NTE_BAD_KEYSET, NCryptOpenKey(second_provider, &probe, name, 0, 0));
    replacement = 0;

done:
    trace("named cleanup");
    if (persisted) {
        NCRYPT_KEY_HANDLE cleanup = 0;
        NCRYPT_PROV_HANDLE cleanup_provider = second_provider ? second_provider : provider;
        if (!cleanup_provider && !NCryptOpenStorageProvider(&provider, provider_name, 0))
            cleanup_provider = provider;
        if (cleanup_provider && !NCryptOpenKey(cleanup_provider, &cleanup, name, 0, 0) && NCryptDeleteKey(cleanup, 0))
            NCryptFreeObject(cleanup);
    }
    if (probe) NCryptFreeObject(probe);
    if (replacement) NCryptFreeObject(replacement);
    if (reopened) NCryptFreeObject(reopened);
    if (pending) NCryptFreeObject(pending);
    if (created) NCryptFreeObject(created);
    if (second_provider) NCryptFreeObject(second_provider);
    if (provider) NCryptFreeObject(provider);
    if (public_key) BCryptDestroyKey(public_key);
    if (name) RpcStringFreeW(&name);
    return ok;
}

void mainCRTStartup(void)
{
    message("Batch19 start\r\n");
    BOOL cleanup = manager_fault_cleanup();
    cleanup &= correlated_cleanup(CLEANUP_SUCCESS);
    cleanup &= correlated_cleanup(CLEANUP_MANAGER_FAULT);
    cleanup &= correlated_cleanup(CLEANUP_CALLBACK_FAULT);
    cleanup &= transmitted_cleanup(FALSE);
    cleanup &= transmitted_cleanup(TRUE);
    BOOL access = root_access(wcsstr(GetCommandLineW(), L" --verify-protected-roots") != nullptr);
    BOOL packet = local_packet_channel();
    BOOL key = passport_signature();
    BOOL named = named_passport();
    const char *result = !cleanup ? "FAIL RPC manager fault cleanup\r\n" :
                         !access ? "FAIL protected roots RPC identity\r\n" :
                         !packet ? "FAIL local packet privacy transport\r\n" :
                         !key ? "FAIL Passport RPC signature\r\n" :
                         !named ? "FAIL Passport named RSA lifecycle\r\n" : "REGRESSION PASS batch19-local-rpc\r\n";
    message(result);
    ExitProcess(!cleanup || !access || !packet || !key || !named);
}
