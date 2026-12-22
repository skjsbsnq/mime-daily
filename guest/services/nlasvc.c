#include "services.h"
#include <mime/win32/iphlpapi.h>
#include <mime/win32/rpc.h>
#include <mime/win32/rpcndr.h>

#define NLA_NETWORK_UNMANAGED 2
#define NLA_INTERNET_UNKNOWN 0
#define NLA_INTERNET_YES 2

typedef struct NLA_RPC_ADAPTER {
  unsigned short *AdapterName;
  unsigned long Type;
  unsigned long Speed;
} NLA_RPC_ADAPTER;

typedef struct NLA_RPC_NETWORK {
  unsigned short *Name;
  unsigned long ConnectivityType;
  unsigned long Internet;
  unsigned long AdapterCount;
  NLA_RPC_ADAPTER *Adapters;
} NLA_RPC_NETWORK;

_Static_assert(sizeof(NLA_RPC_ADAPTER) == 16, "NLA_RPC_ADAPTER size");
_Static_assert(
  __builtin_offsetof(NLA_RPC_ADAPTER, Type) == 8,
  "NLA_RPC_ADAPTER.Type"
);
_Static_assert(
  __builtin_offsetof(NLA_RPC_ADAPTER, Speed) == 12,
  "NLA_RPC_ADAPTER.Speed"
);
_Static_assert(sizeof(NLA_RPC_NETWORK) == 32, "NLA_RPC_NETWORK size");
_Static_assert(
  __builtin_offsetof(NLA_RPC_NETWORK, ConnectivityType) == 8,
  "NLA_RPC_NETWORK.ConnectivityType"
);
_Static_assert(
  __builtin_offsetof(NLA_RPC_NETWORK, Internet) == 12,
  "NLA_RPC_NETWORK.Internet"
);
_Static_assert(
  __builtin_offsetof(NLA_RPC_NETWORK, AdapterCount) == 16,
  "NLA_RPC_NETWORK.AdapterCount"
);
_Static_assert(
  __builtin_offsetof(NLA_RPC_NETWORK, Adapters) == 24,
  "NLA_RPC_NETWORK.Adapters"
);

extern void *WINAPI MIDL_user_allocate(size_t size);
extern void WINAPI MIDL_user_free(void *p);

static const BYTE g_nla_sd[] = {
  0x01, 0x00, 0x04, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x02, 0x00, 0x34, 0x00,
  0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x18, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x0f, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
};

/* NDR 2.0 format strings from Windows 11 nlansp_c.dll. */
static const unsigned char g_nla_type_format[] = {
  0x00, 0x00, 0x11, 0x0c, 0x08, 0x5c, 0x11, 0x14,
  0x02, 0x00, 0x12, 0x20, 0x40, 0x00, 0x1a, 0x03,
  0x10, 0x00, 0x00, 0x00, 0x06, 0x00, 0x36, 0x08,
  0x08, 0x5b, 0x12, 0x08, 0x25, 0x5c, 0x21, 0x03,
  0x00, 0x00, 0x19, 0x00, 0x10, 0x00, 0x01, 0x00,
  0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x4c, 0x00,
  0xde, 0xff, 0x5c, 0x5b, 0x1a, 0x03, 0x20, 0x00,
  0x00, 0x00, 0x0a, 0x00, 0x36, 0x08, 0x08, 0x08,
  0x40, 0x36, 0x5c, 0x5b, 0x12, 0x08, 0x25, 0x5c,
  0x12, 0x20, 0xd4, 0xff, 0x21, 0x03, 0x00, 0x00,
  0x29, 0x54, 0x08, 0x00, 0x01, 0x00, 0xff, 0xff,
  0xff, 0xff, 0x00, 0x00, 0x4c, 0x00, 0xd6, 0xff,
  0x5c, 0x5b,
};

static const unsigned char g_nla_proc_format[] = {
  0x00, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x20, 0x00, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x24, 0x00, 0x45, 0x03, 0x0a, 0x03, 0x01, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x21,
  0x08, 0x00, 0x08, 0x00, 0x13, 0x20, 0x10, 0x00,
  0x06, 0x00, 0x70, 0x00, 0x18, 0x00, 0x08, 0x00,
};

static const unsigned short g_nla_fmt_offsets[] = { 0 };

static unsigned short *dup_wide(const WCHAR *text)
{
  SIZE_T chars = text ? wcslen(text) : 0;
  unsigned short *out = MIDL_user_allocate((chars + 1) * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  if (chars) {
    memcpy(out, text, chars * sizeof(WCHAR));
  }
  out[chars] = 0;
  return out;
}

static unsigned short *dup_ansi_as_wide(const char *text)
{
  if (!text || !*text) {
    return dup_wide(L"");
  }
  int chars = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
  if (chars <= 0) {
    return dup_wide(L"");
  }
  unsigned short *out = MIDL_user_allocate((SIZE_T)chars * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  MultiByteToWideChar(CP_ACP, 0, text, -1, (LPWSTR)out, chars);
  return out;
}

typedef ULONG(WINAPI *GET_ADAPTERS_ADDRESSES)(
  ULONG family,
  ULONG flags,
  PVOID reserved,
  PIP_ADAPTER_ADDRESSES addresses,
  PULONG size
);

static GET_ADAPTERS_ADDRESSES resolve_get_adapters(void)
{
  static GET_ADAPTERS_ADDRESSES fn;
  static LONG tried;

  if (!InterlockedCompareExchange(&tried, 1, 0)) {
    HMODULE mod = LoadLibraryW(L"iphlpapi.dll");
    if (mod) {
      fn = (GET_ADAPTERS_ADDRESSES)GetProcAddress(
        mod, "GetAdaptersAddresses"
      );
    }
  }
  return fn;
}

static unsigned long WINAPI nla_query_networks(
  handle_t binding,
  unsigned long *count_out,
  NLA_RPC_NETWORK **networks_out
)
{
  (void)binding;
  *count_out = 0;
  *networks_out = nullptr;

  GET_ADAPTERS_ADDRESSES get_adapters = resolve_get_adapters();
  if (!get_adapters) {
    return 0;
  }

  ULONG size = 16384;
  PIP_ADAPTER_ADDRESSES list = nullptr;
  ULONG error = ERROR_BUFFER_OVERFLOW;
  for (int tries = 0; tries < 4 && error == ERROR_BUFFER_OVERFLOW; tries++) {
    SvcFree(list);
    list = SvcAllocZero(size);
    if (!list) {
      return (unsigned long)E_OUTOFMEMORY;
    }
    error = get_adapters(
      AF_UNSPEC,
      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
      nullptr,
      list,
      &size
    );
  }
  if (error) {
    SvcFree(list);
    return 0;
  }

  unsigned long total = 0;
  for (PIP_ADAPTER_ADDRESSES a = list; a; a = a->Next) {
    if (
      a->OperStatus == IfOperStatusUp &&
      a->IfType != IF_TYPE_SOFTWARE_LOOPBACK &&
      a->FirstUnicastAddress
    ) {
      total++;
    }
  }
  if (!total) {
    SvcFree(list);
    return 0;
  }

  NLA_RPC_NETWORK *entries = MIDL_user_allocate(total * sizeof(*entries));
  if (!entries) {
    SvcFree(list);
    return (unsigned long)E_OUTOFMEMORY;
  }
  memset(entries, 0, total * sizeof(*entries));

  unsigned long idx = 0;
  for (PIP_ADAPTER_ADDRESSES a = list; a && idx < total; a = a->Next) {
    if (
      a->OperStatus != IfOperStatusUp ||
      a->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
      !a->FirstUnicastAddress
    ) {
      continue;
    }
    NLA_RPC_NETWORK *net = &entries[idx];
    net->Name = dup_wide(a->FriendlyName ? a->FriendlyName : L"Network");
    net->ConnectivityType = NLA_NETWORK_UNMANAGED;
    net->Internet = a->FirstGatewayAddress
      ? NLA_INTERNET_YES
      : NLA_INTERNET_UNKNOWN;

    NLA_RPC_ADAPTER *adap = MIDL_user_allocate(sizeof(*adap));
    if (adap) {
      memset(adap, 0, sizeof(*adap));
      adap->AdapterName = dup_ansi_as_wide(a->AdapterName);
      adap->Type = a->IfType;
      adap->Speed = a->TransmitLinkSpeed > 0xFFFFFFFFull
        ? 0xFFFFFFFFu
        : (unsigned long)a->TransmitLinkSpeed;
      net->AdapterCount = 1;
      net->Adapters = adap;
    }
    idx++;
  }
  SvcFree(list);

  *count_out = idx;
  *networks_out = entries;
  return 0;
}

static const SERVER_ROUTINE g_nla_routines[] = {
  (SERVER_ROUTINE)(void *)nla_query_networks,
};

static void __RPC_STUB nla_dispatch_0(PRPC_MESSAGE msg)
{
  NdrServerCall2(msg);
}

static RPC_DISPATCH_FUNCTION g_nla_dispatch_fns[] = { nla_dispatch_0 };
static RPC_DISPATCH_TABLE g_nla_dispatch = { 1, g_nla_dispatch_fns, 0 };

static RPC_SERVER_INTERFACE g_nla_ifspec;

static MIDL_STUB_DESC g_nla_stub_desc = {
  .RpcInterfaceInformation = &g_nla_ifspec,
  .pfnAllocate = MIDL_user_allocate,
  .pfnFree = MIDL_user_free,
  .pFormatTypes = g_nla_type_format,
  .fCheckBounds = 1,
  .Version = 0xa000c,
  .MIDLVersion = 0x8010274,
  .mFlags = 0x2000001,
};

static MIDL_SERVER_INFO g_nla_server_info = {
  .pStubDesc = &g_nla_stub_desc,
  .DispatchTable = g_nla_routines,
  .ProcString = g_nla_proc_format,
  .FmtStringOffset = g_nla_fmt_offsets,
};

static RPC_SERVER_INTERFACE g_nla_ifspec = {
  sizeof(RPC_SERVER_INTERFACE),
  {
    { 0x3f787932, 0x3452, 0x4363, { 0x86, 0x51, 0x6e, 0xa9, 0x7b, 0xb3, 0x73, 0xbb } },
    { 1, 0 },
  },
  {
    { 0x8A885D04, 0x1CEB, 0x11C9, { 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60 } },
    { 2, 0 },
  },
  &g_nla_dispatch,
  0,
  0,
  0,
  &g_nla_server_info,
  0,
};

static RPC_STATUS RPC_ENTRY nla_allow_local(
  RPC_IF_HANDLE iface,
  void *context
)
{
  (void)iface;
  (void)context;
  return RPC_S_OK;
}

static HANDLE g_nla_registered;

static DWORD WINAPI nla_register_endpoint(void *context)
{
  RPC_BINDING_VECTOR *bindings = context;
  RPC_STATUS status = RPC_S_OK;
  for (int attempt = 0; attempt < 3000; attempt++) {
    status = RpcEpRegisterW(
      (RPC_IF_HANDLE)&g_nla_ifspec,
      bindings,
      nullptr,
      (RPC_WSTR)L"NlaSvc"
    );
    if (!status) {
      break;
    }
    Sleep(20);
  }
  RpcBindingVectorFree(&bindings);
  SetEvent(g_nla_registered);
  if (status) {
    SvcLog("nlasvc: endpoint mapper did not take the endpoint: %u", status);
  }
  return 0;
}

void NlaWaitRegistered(DWORD milliseconds)
{
  if (g_nla_registered) {
    WaitForSingleObject(g_nla_registered, milliseconds);
  }
}

void NlaStart(void)
{
  RPC_BINDING_VECTOR *bindings = nullptr;
  g_nla_registered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  RPC_STATUS status = RpcServerUseProtseqW(
    (RPC_WSTR)L"ncalrpc",
    RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
    (void *)g_nla_sd
  );
  if (!status) {
    status = RpcServerRegisterIf3(
      (RPC_IF_HANDLE)&g_nla_ifspec,
      nullptr,
      nullptr,
      RPC_IF_AUTOLISTEN | RPC_IF_ALLOW_LOCAL_ONLY,
      RPC_C_LISTEN_MAX_CALLS_DEFAULT,
      (unsigned int)-1,
      nla_allow_local,
      (void *)g_nla_sd
    );
  }
  if (!status) {
    status = RpcServerInqBindings(&bindings);
  }
  if (!status) {
    HANDLE thread = CreateThread(
      nullptr, 0, nla_register_endpoint, bindings, 0, nullptr
    );
    if (thread) {
      CloseHandle(thread);
    }
    else {
      RpcBindingVectorFree(&bindings);
    }
  }
  if (status) {
    SetEvent(g_nla_registered);
    SvcLog("nlasvc: rpc server did not start: %u", status);
  }
}
