#ifndef MIME_LOCALRPC_CALLER_H
#define MIME_LOCALRPC_CALLER_H
#include <mime/ntapi.h>
#include <mime/win32/rpc.h>

WINBASEAPI BOOL WINAPI CheckTokenMembership(HANDLE token, PSID sid, BOOL *member);

typedef struct {
    ULONG pid;
    LUID logon;
    BYTE sid[68];
} LOCAL_RPC_CALLER;

/* NPFS verifies the local message writer and supplies the caller token. */
static RPC_STATUS local_rpc_caller(handle_t binding, LOCAL_RPC_CALLER *caller)
{
    unsigned int transport;
    ULONG returned;
    ULONG_PTR writer;
    HANDLE token = nullptr;
    union { ULONG_PTR align; BYTE bytes[128]; } user, stats;
    memset(caller, 0, sizeof(*caller));
    if (I_RpcBindingInqTransportType(binding, &transport) || transport != TRANSPORT_TYPE_LPC ||
        RpcBindingInqOption(binding, MIME_RPC_OPT_LOCAL_WRITER, &writer) || !writer ||
        RpcImpersonateClient(binding))
        return RPC_S_ACCESS_DENIED;
    caller->pid = (ULONG)writer;
    RPC_STATUS status = RPC_S_ACCESS_DENIED;
    static const BYTE authenticated_users[] = {1,1,0,0,0,0,0,5,11,0,0,0};
    BOOL member = FALSE;
    if (NtOpenThreadToken(NtCurrentThread(), 8, TRUE, &token) >= 0 &&
        CheckTokenMembership(token, (PSID)authenticated_users, &member) && member &&
        NtQueryInformationToken(token, 1, &user, sizeof(user), &returned) >= 0 &&
        NtQueryInformationToken(token, 10, &stats, sizeof(stats), &returned) >= 0) {
        const BYTE *sid = *(BYTE **)user.bytes;
        static const BYTE anonymous[] = {1,1,0,0,0,0,0,5,7,0,0,0};
        if (sid && sid[0] == 1 && sid[1] && sid[1] <= 15 &&
            (sid[1] != 1 || memcmp(sid, anonymous, sizeof(anonymous)))) {
            memcpy(caller->sid, sid, 8 + 4 * sid[1]);
            memcpy(&caller->logon, stats.bytes + sizeof(LUID), sizeof(LUID));
            status = RPC_S_OK;
        }
    }
    if (token)
        NtClose(token);
    if (RpcRevertToSelfEx(binding))
        return RPC_S_ACCESS_DENIED;
    return status;
}

static inline RPC_STATUS RPC_ENTRY local_rpc_authorize(RPC_IF_HANDLE iface, void *binding)
{
    LOCAL_RPC_CALLER caller;
    return local_rpc_caller(binding, &caller);
}
#endif
