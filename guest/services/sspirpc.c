/*
 * services.exe: the lsasspirpc interface over ncalrpc:[lsasspirpc] and the
 * \SECURITY\LSA_AUTHENTICATION_INITIALIZED event. Names are resolved from the actual caller token.
 */
#include "services.h"
#include "services/sspirpc.h"

#define STATUS_SUCCESS_ 0L
#define STATUS_NOT_IMPLEMENTED_ ((long)0xC0000002L)
#define STATUS_NO_MEMORY_ ((long)0xC0000017L)
#define OBJ_CASE_INSENSITIVE_ 0x40u
#define OBJ_OPENIF_ 0x80u
#define DIRECTORY_ALL_ACCESS_ 0x000F000Fu
#define EVENT_ALL_ACCESS_ 0x001F0003u

typedef struct SSPI_CTX {
    struct SSPI_CTX *Next;
    ULONG Magic, Flags, Pid;
    DWORD Session;
    ULONGLONG Logon;
    BYTE Sid[68];
} SSPI_CTX;
static SSPI_CTX *g_sspi_contexts;
static SRWLOCK g_sspi_lock = SRWLOCK_INIT;

#define SSPI_CONTEXT_MAGIC 0x53535043u
static SSPI_CTX *context_of(SSPI_HANDLE handle)
{
    SSPI_CTX *context = g_sspi_contexts;
    while (context && context != handle)
        context = context->Next;
    return context && SecurityRpcSameCaller(context->Sid, context->Pid, context->Logon, context->Session) ? context : nullptr;
}

static void free_context(void *handle)
{
    SSPI_CTX **at = &g_sspi_contexts;
    while (*at && *at != handle)
        at = &(*at)->Next;
    SSPI_CTX *context = *at;
    if (context) {
        *at = context->Next;
        SvcFree(context);
    }
}

void WINAPI SSPI_HANDLE_rundown(void *ctx)
{
    AcquireSRWLockExclusive(&g_sspi_lock);
    free_context(ctx);
    ReleaseSRWLockExclusive(&g_sspi_lock);
}

long WINAPI sspirpc_SspirConnectRpc_s(handle_t Binding, char *ClientName, unsigned long ClientFlags,
                                      unsigned long *ServerFlags, unsigned long *ClientCapabilities,
                                      SSPI_HANDLE *ContextHandle)
{
    (void)Binding;
    (void)ClientName;
    *ContextHandle = nullptr;
    *ServerFlags = *ClientCapabilities = 0;
    DWORD pid = 0;
    if (SecurityRpcCaller(nullptr, &pid))
        return (long)0xC0000022;
    SSPI_CTX *ctx = SvcAllocZero(sizeof(*ctx));
    if (!ctx)
        return STATUS_NO_MEMORY_;
    if (SecurityRpcIdentity(ctx->Sid, &pid, &ctx->Logon, &ctx->Session)) {
        SvcFree(ctx);
        return (long)0xC0000022;
    }
    ctx->Magic = SSPI_CONTEXT_MAGIC;
    ctx->Pid = pid;
    ctx->Flags = ClientFlags;
    ctx->Next = g_sspi_contexts;
    g_sspi_contexts = ctx;
    *ServerFlags = 0;
    *ClientCapabilities = 0;
    *ContextHandle = ctx;
    return STATUS_SUCCESS_;
}

long WINAPI sspirpc_SspirDisconnectRpc_s(SSPI_HANDLE *ContextHandle)
{
    if (!ContextHandle || !context_of(*ContextHandle))
        return (long)0xC0000008;
    free_context(*ContextHandle);
    *ContextHandle = nullptr;
    return STATUS_SUCCESS_;
}

#define SSPI_PLACE(n) \
    long WINAPI sspirpc_Opnum##n##_s(SSPI_HANDLE h) { (void)h; return STATUS_NOT_IMPLEMENTED_; }

SSPI_PLACE(2)
SSPI_PLACE(3)
SSPI_PLACE(4)
SSPI_PLACE(5)
SSPI_PLACE(6)
SSPI_PLACE(7)
SSPI_PLACE(8)
SSPI_PLACE(9)
SSPI_PLACE(10)
SSPI_PLACE(11)
SSPI_PLACE(12)
SSPI_PLACE(13)
SSPI_PLACE(14)

long WINAPI sspirpc_SspirGetUserName_s(SSPI_HANDLE ContextHandle, SSPI_CLIENT_ID *ClientId, unsigned long NameFormat,
                                       SSPI_UNICODE_STRING *UserName, unsigned long *ExtendedError)
{
    *ExtendedError = 0;
    UserName->Length = UserName->MaximumLength = 0;
    UserName->Buffer = nullptr;
    SSPI_CTX *context = context_of(ContextHandle);
    if (!context)
        return (long)0xC0000008;
    if (ClientId && ClientId->UniqueProcess && (ULONGLONG)ClientId->UniqueProcess != context->Pid)
        return (long)0xC0000022;
    HANDLE token = nullptr;
    if (SecurityRpcCaller(&token, nullptr))
        return (long)0xC0000022;
    BYTE user[256];
    DWORD needed = 0;
    WCHAR account[257], domain[257];
    DWORD ac = RTL_NUMBER_OF(account), dc = RTL_NUMBER_OF(domain), use = 0;
    BOOL ok = GetTokenInformation(token, TokenUser, user, sizeof(user), &needed) &&
              LookupAccountSidW(nullptr, *(PSID *)user, account, &ac, domain, &dc, &use);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(token);
    if (!ok) {
        *ExtendedError = error;
        return (long)0xC0000073;
    }
    ULONG format = NameFormat & 0xFFFF;
    if ((NameFormat & ~0x1FFFFu) || (format != 2 && format != 3 && format != 8)) {
        *ExtendedError = ERROR_INVALID_PARAMETER;
        return (long)0xC000000D;
    }
    /* A local account has no directory UPN. */
    if (format == 8 && !(NameFormat & 0x10000)) {
        *ExtendedError = 1332;
        return (long)0xC0000073;
    }
    WCHAR out[520];
    if ((NameFormat & 0x10000) || format == 3)
        wcscpy(out, account);
    else
        _snwprintf(out, RTL_NUMBER_OF(out), L"%ls\\%ls", domain, account);
    size_t chars = wcslen(out), bytes = (chars + 1) * sizeof(WCHAR);
    UserName->Buffer = MIDL_user_allocate(bytes);
    if (!UserName->Buffer)
        return STATUS_NO_MEMORY_;
    memcpy(UserName->Buffer, out, bytes);
    UserName->Length = (unsigned short)(chars * sizeof(WCHAR));
    UserName->MaximumLength = (unsigned short)bytes;
    return STATUS_SUCCESS_;
}

static RPC_STATUS RPC_ENTRY sspi_allow_local(RPC_IF_HANDLE iface, void *context)
{
    (void)iface;
    (void)context;
    return SecurityRpcAuthorize(iface, context);
}

static HANDLE g_sec_dir;
static HANDLE g_lsa_init_event;

static void create_lsa_init_event(void)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    /* Everyone + AppContainers can traverse \SECURITY and query/wait on LSA_AUTHENTICATION_INITIALIZED. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00120003;;;WD)(A;;0x00120003;;;AC)", SDDL_REVISION_1, &sd, nullptr))
        return;

    static WCHAR dir_buf[] = L"\\SECURITY";
    UNICODE_STRING dir_name = {(USHORT)(sizeof(dir_buf) - 2), (USHORT)sizeof(dir_buf), dir_buf};
    OBJECT_ATTRIBUTES dir_oa = {sizeof(dir_oa), nullptr, &dir_name, OBJ_CASE_INSENSITIVE_ | OBJ_OPENIF_, sd, nullptr};
    NTSTATUS status = NtCreateDirectoryObject(&g_sec_dir, DIRECTORY_ALL_ACCESS_, &dir_oa);

    static WCHAR ev_buf[] = L"\\SECURITY\\LSA_AUTHENTICATION_INITIALIZED";
    UNICODE_STRING ev_name = {(USHORT)(sizeof(ev_buf) - 2), (USHORT)sizeof(ev_buf), ev_buf};
    OBJECT_ATTRIBUTES ev_oa = {sizeof(ev_oa), nullptr, &ev_name, OBJ_CASE_INSENSITIVE_ | OBJ_OPENIF_, sd, nullptr};
    if (NT_SUCCESS(status))
        status = NtCreateEvent(&g_lsa_init_event, EVENT_ALL_ACCESS_, &ev_oa, 0 /* NotificationEvent */, TRUE);
    if (!NT_SUCCESS(status))
        SvcLog("sspirpc: initialization event failed: 0x%08lx", status);

    if (sd)
        LocalFree(sd);
}

static BOOL sspi_dispatch(PRPC_MESSAGE message)
{
    AcquireSRWLockExclusive(&g_sspi_lock);
    __try {
        NdrServerCall2(message);
    } __finally {
        RpcRevertToSelf();
        ReleaseSRWLockExclusive(&g_sspi_lock);
    }
    return TRUE;
}

void SspiRpcStart(void)
{
    PSECURITY_DESCRIPTOR endpoint_sd = SecurityRpcEndpointSd();
    if (!endpoint_sd)
        return;
    sspirpc_hook = sspi_dispatch;
    RPC_STATUS status = RpcServerUseProtseqEpW((RPC_WSTR)L"ncalrpc", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                               (RPC_WSTR)L"lsasspirpc", endpoint_sd);
    if (!status)
        status = I_RpcMimeRegisterLocalInterface(sspirpc_s_ifspec, L"lsasspirpc", SCM_MAX_MESSAGE, sspi_allow_local);
    if (status)
        SvcLog("sspirpc: the rpc server did not start: %u", status);
    else
        create_lsa_init_event();
}
