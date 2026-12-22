#ifndef MIME_LOCALRPC_LISTENER_H
#define MIME_LOCALRPC_LISTENER_H
#include "caller.h"

WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(
    LPCWSTR text, DWORD revision, PSECURITY_DESCRIPTOR *sd, PULONG size);

/* rpcrt4 owns the listener for the lifetime of the host. ServiceMain may run again. */
static const WCHAR *local_rpc_endpoints[8];
static unsigned local_rpc_endpoint_count;
static inline RPC_STATUS local_rpc_listen(const WCHAR *endpoint, const WCHAR *descriptor)
{
    for (unsigned i = 0; i < local_rpc_endpoint_count; i++)
        if (!_wcsicmp(local_rpc_endpoints[i], endpoint))
            return RPC_S_OK;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor, 1, &sd, nullptr))
        return GetLastError();
    RPC_POLICY policy = {.Length = sizeof(policy), .EndpointFlags = MIME_RPC_ENDPOINT_DEDICATED};
    RPC_STATUS error = RpcServerUseProtseqEpExW((RPC_WSTR)L"ncalrpc", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                                 (RPC_WSTR)endpoint, sd, &policy);
    LocalFree(sd);
    if (!error && local_rpc_endpoint_count < RTL_NUMBER_OF(local_rpc_endpoints))
        local_rpc_endpoints[local_rpc_endpoint_count++] = endpoint;
    return error;
}

/* A shared svchost can have bindings for other services and protocol sequences. */
static inline RPC_STATUS local_rpc_publish(RPC_IF_HANDLE iface, const WCHAR *endpoint, BOOL add)
{
    RPC_BINDING_VECTOR bindings = {.Count = 1};
    RPC_WSTR text = nullptr;
    RPC_STATUS status = RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr,
                                                  (RPC_WSTR)endpoint, nullptr, &text);
    if (!status)
        status = RpcBindingFromStringBindingW(text, bindings.BindingH);
    if (!status) {
        status = add ? RpcEpRegisterW(iface, &bindings, nullptr, nullptr)
                     : RpcEpUnregister(iface, &bindings, nullptr);
        RpcBindingFree(bindings.BindingH);
    }
    if (text)
        RpcStringFreeW(&text);
    return status;
}
#endif
