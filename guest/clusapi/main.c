/*
 * clusapi.dll, the client of the cluster service. this system has no cluster service and failover clustering is not
 * installed, so the node says so when asked for its state, and every call that wants a cluster fails the way a call does
 * when the service of a cluster cannot be reached. generated from the export table of windows by the list of names in
 * the definitions, one function for each name.
 */
#include <mime/win32/winbase.h>
#include <rtl.h>

#define CLUSAPI_EXPORT DECLSPEC_EXPORT
#define CLUSTER_SERVICE_UNAVAILABLE 1722u
#define CLUSTER_STATE_NOT_INSTALLED 0u
#define CLUSTER_STATE_NOT_RUNNING 3u

#define CLUS_OBJ_MAGIC 0x53554C43u

enum {
  CLUS_KIND_CLUSTER = 1,
  CLUS_KIND_GROUP = 2,
  CLUS_KIND_GROUPSET = 3,
  CLUS_KIND_RESOURCE = 4,
  CLUS_KIND_NODE = 5,
  CLUS_KIND_NETWORK = 6,
  CLUS_KIND_NETINTERFACE = 7,
  CLUS_KIND_NOTIFY = 8,
  CLUS_KIND_KVSTORE = 9,
  CLUS_KIND_ENUM = 10,
};

typedef struct CREATE_CLUSTER_CONFIG_ {
  DWORD dwVersion;
  LPCWSTR lpszClusterName;
  DWORD cNodes;
  LPCWSTR *ppszNodeNames;
  DWORD cIpEntries;
  PVOID pIpEntries;
  BOOL fEmptyCluster;
} CREATE_CLUSTER_CONFIG_;

typedef struct CLUS_OBJ {
  struct CLUS_OBJ *Next;
  DWORD Magic;
  DWORD Kind;
  DWORD State;
  struct CLUS_OBJ *Parent;
  HKEY Key;
  HANDLE Event;
  DWORD Access;
  DWORD Flags;
  DWORD EnumType;
  DWORD_PTR NotifyKey;
  WCHAR Name[64];
} CLUS_OBJ;

static SRWLOCK g_clus_lock = SRWLOCK_INIT;
static CLUS_OBJ *g_clus_objs;
static PVOID g_reason_handler;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  (void)instance;
  (void)reserved;
  if (reason == DLL_PROCESS_DETACH) {
    AcquireSRWLockExclusive(&g_clus_lock);
    while (g_clus_objs) {
      CLUS_OBJ *o = g_clus_objs;
      g_clus_objs = o->Next;
      if (o->Key) {
        RegCloseKey(o->Key);
      }

      if (o->Event) {
        CloseHandle(o->Event);
      }

      HeapFree(GetProcessHeap(), 0, o);
    }
    ReleaseSRWLockExclusive(&g_clus_lock);
  }

  return TRUE;
}

static BOOL clus_service_installed(void)
{
  HKEY key = nullptr;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\ClusSvc",
        0, KEY_READ, &key
      ) == ERROR_SUCCESS) {
    RegCloseKey(key);
    return TRUE;
  }

  return FALSE;
}

static CLUS_OBJ *clus_lookup_locked(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    return nullptr;
  }

  for (CLUS_OBJ *o = g_clus_objs; o; o = o->Next) {
    if ((HANDLE)o == h && o->Magic == CLUS_OBJ_MAGIC) {
      return o;
    }
  }

  return nullptr;
}

static CLUS_OBJ *clus_validate_kind(HANDLE h, DWORD kind)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    return nullptr;
  }

  AcquireSRWLockShared(&g_clus_lock);
  CLUS_OBJ *o = clus_lookup_locked(h);
  if (o && kind != 0 && o->Kind != kind) {
    o = nullptr;
  }

  ReleaseSRWLockShared(&g_clus_lock);
  return o;
}

static CLUS_OBJ *clus_alloc_obj(
  DWORD kind, CLUS_OBJ *parent, LPCWSTR name, DWORD access, DWORD flags
) {
  CLUS_OBJ *o = (CLUS_OBJ *)HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CLUS_OBJ)
  );
  if (!o) {
    SetLastError(ERROR_OUTOFMEMORY);
    return nullptr;
  }

  o->Magic = CLUS_OBJ_MAGIC;
  o->Kind = kind;
  o->Parent = parent;
  o->Access = access;
  o->Flags = flags;
  if (name && *name) {
    SIZE_T i = 0;
    while (i + 1 < ARRAYSIZE(o->Name) && name[i] != L'\0') {
      o->Name[i] = name[i];
      i++;
    }

    o->Name[i] = L'\0';
  }

  AcquireSRWLockExclusive(&g_clus_lock);
  o->Next = g_clus_objs;
  g_clus_objs = o;
  ReleaseSRWLockExclusive(&g_clus_lock);
  return o;
}

static BOOL clus_close_handle(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  CLUS_OBJ *victim = nullptr;
  AcquireSRWLockExclusive(&g_clus_lock);
  for (CLUS_OBJ **pp = &g_clus_objs; *pp; pp = &(*pp)->Next) {
    if ((HANDLE)(*pp) == h && (*pp)->Magic == CLUS_OBJ_MAGIC) {
      victim = *pp;
      *pp = victim->Next;
      victim->Magic = 0;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_clus_lock);

  if (!victim) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (victim->Key) {
    RegCloseKey(victim->Key);
  }

  if (victim->Event) {
    CloseHandle(victim->Event);
  }

  HeapFree(GetProcessHeap(), 0, victim);
  return TRUE;
}

static DWORD clus_close_enum(HANDLE h)
{
  if (!clus_validate_kind(h, CLUS_KIND_ENUM)) {
    return ERROR_INVALID_HANDLE;
  }

  return clus_close_handle(h) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

static DWORD clus_check_call(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    return clus_service_installed()
      ? ERROR_INVALID_HANDLE
      : CLUSTER_SERVICE_UNAVAILABLE;
  }

  AcquireSRWLockShared(&g_clus_lock);
  CLUS_OBJ *o = clus_lookup_locked(h);
  ReleaseSRWLockShared(&g_clus_lock);
  return o ? CLUSTER_SERVICE_UNAVAILABLE : ERROR_INVALID_HANDLE;
}

static HANDLE clus_open_cluster_impl(
  LPCWSTR name, DWORD access, LPDWORD granted, DWORD flags
) {
  if (granted) {
    *granted = 0;
  }

  if (flags & ~1u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  if (!clus_service_installed()) {
    SetLastError(CLUSTER_SERVICE_UNAVAILABLE);
    return nullptr;
  }

  WCHAR local_name[64];
  LPCWSTR use_name = name;
  if (!use_name || !*use_name) {
    DWORD cap = (DWORD)ARRAYSIZE(local_name);
    if (GetComputerNameW(local_name, &cap)) {
      use_name = local_name;
    }
    else {
      use_name = L"";
    }
  }

  DWORD effective_access = access ? access : MAXIMUM_ALLOWED;
  CLUS_OBJ *o = clus_alloc_obj(
    CLUS_KIND_CLUSTER, nullptr, use_name, effective_access, flags
  );
  if (!o) {
    return nullptr;
  }

  RegOpenKeyExW(
    HKEY_LOCAL_MACHINE, L"Cluster", 0, KEY_READ, &o->Key
  );
  if (granted) {
    *granted = effective_access;
  }

  SetLastError(ERROR_SUCCESS);
  return (HANDLE)o;
}

static HANDLE clus_open_child_impl(
  HANDLE parent_handle,
  DWORD parent_kind,
  DWORD child_kind,
  LPCWSTR name,
  DWORD access,
  LPDWORD granted,
  DWORD flags
) {
  if (granted) {
    *granted = 0;
  }

  CLUS_OBJ *parent = clus_validate_kind(parent_handle, parent_kind);
  if (!parent) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }

  if (!name || !*name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  DWORD effective_access = access ? access : MAXIMUM_ALLOWED;
  CLUS_OBJ *o = clus_alloc_obj(
    child_kind, parent, name, effective_access, flags
  );
  if (!o) {
    return nullptr;
  }

  if (granted) {
    *granted = effective_access;
  }

  SetLastError(ERROR_SUCCESS);
  return (HANDLE)o;
}

static HANDLE clus_open_enum_impl(
  HANDLE parent_handle, DWORD parent_kind, DWORD enum_type, DWORD valid_mask
) {
  CLUS_OBJ *parent = clus_validate_kind(parent_handle, parent_kind);
  if (!parent) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }

  if (enum_type == 0 || (valid_mask != 0 && (enum_type & ~valid_mask) != 0)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  CLUS_OBJ *o = clus_alloc_obj(CLUS_KIND_ENUM, parent, nullptr, 0, 0);
  if (!o) {
    return nullptr;
  }

  o->EnumType = enum_type;
  SetLastError(ERROR_SUCCESS);
  return (HANDLE)o;
}

static DWORD clus_get_state(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_HANDLE);
    return (DWORD)-1;
  }

  AcquireSRWLockShared(&g_clus_lock);
  CLUS_OBJ *o = clus_lookup_locked(h);
  DWORD state = o ? o->State : (DWORD)-1;
  ReleaseSRWLockShared(&g_clus_lock);
  if (!o) {
    SetLastError(ERROR_INVALID_HANDLE);
  }

  return state;
}

static PVOID clus_get_parent(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }

  AcquireSRWLockShared(&g_clus_lock);
  CLUS_OBJ *o = clus_lookup_locked(h);
  PVOID parent = o ? (PVOID)o->Parent : nullptr;
  ReleaseSRWLockShared(&g_clus_lock);
  if (!o) {
    SetLastError(ERROR_INVALID_HANDLE);
  }

  return parent;
}

static void clus_free_block(PVOID p)
{
  if (p) {
    LocalFree(p);
  }
}

CLUSAPI_EXPORT DWORD WINAPI GetNodeClusterState(LPCWSTR node, DWORD *state)
{
  (void)node;
  if (!state) {
    return ERROR_INVALID_PARAMETER;
  }

  *state = clus_service_installed()
    ? CLUSTER_STATE_NOT_RUNNING
    : CLUSTER_STATE_NOT_INSTALLED;
  return ERROR_SUCCESS;
}

#define BOOL_CALL(name) \
  CLUSAPI_EXPORT BOOL WINAPI name(HANDLE h) \
  { \
    return clus_close_handle(h); \
  }

#define CLOSE_ENUM_CALL(name) \
  CLUSAPI_EXPORT DWORD WINAPI name(HANDLE h) \
  { \
    return clus_close_enum(h); \
  }

#define STATE_CALL(name) \
  CLUSAPI_EXPORT DWORD WINAPI name(HANDLE h) \
  { \
    return clus_get_state(h); \
  }

#define ERROR_CALL(name) \
  CLUSAPI_EXPORT DWORD WINAPI name(HANDLE h) \
  { \
    return clus_check_call(h); \
  }

#define VOID_CALL(name) \
  CLUSAPI_EXPORT void WINAPI name(PVOID p) \
  { \
    clus_free_block(p); \
  }

#define NOTHING_CALL(name) \
  CLUSAPI_EXPORT PVOID WINAPI name(HANDLE h) \
  { \
    return clus_get_parent(h); \
  }

ERROR_CALL(CCHlpAddNodeUpdateCluster)
ERROR_CALL(CCHlpConfigureNode)
ERROR_CALL(CCHlpCreateClusterNameCOIfNotExists)
ERROR_CALL(CCHlpCreateClusterNameInAD)
ERROR_CALL(CCHlpGetClusterServiceSecret)
ERROR_CALL(CCHlpGetDNSHostLabel)
ERROR_CALL(CCHlpRestoreClusterVirtualObjectToInitialState)
ERROR_CALL(GetClusterUserMgrResource)
ERROR_CALL(AddClusterFabricControllerManager)
ERROR_CALL(AddClusterGroupDependency)
ERROR_CALL(AddClusterGroupDependencyEx)
ERROR_CALL(AddClusterGroupSetDependency)
ERROR_CALL(AddClusterGroupSetDependencyEx)
ERROR_CALL(AddClusterGroupToGroupSetDependency)
ERROR_CALL(AddClusterGroupToGroupSetDependencyEx)
ERROR_CALL(AddClusterNode)
ERROR_CALL(AddClusterNodeEx)
ERROR_CALL(AddClusterResourceDependency)
ERROR_CALL(AddClusterResourceDependencyEx)
ERROR_CALL(AddClusterResourceNode)
ERROR_CALL(AddClusterResourceNodeEx)
ERROR_CALL(AddClusterStorageNode)
ERROR_CALL(AddCrossClusterGroupSetDependency)
ERROR_CALL(AddResourceToClusterSharedVolumes)
ERROR_CALL(AddResourceToClusterSharedVolumesEx)
ERROR_CALL(AddResourceToClusterSharedVolumesEx2)
ERROR_CALL(BackupClusterDatabase)
CLUSAPI_EXPORT BOOL WINAPI CanResourceBeDependent(
  HANDLE res, HANDLE dep
) {
  if (!res || !dep) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  AcquireSRWLockShared(&g_clus_lock);
  BOOL ok = clus_lookup_locked(res) && clus_lookup_locked(dep);
  ReleaseSRWLockShared(&g_clus_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return res != dep;
}
ERROR_CALL(CancelClusterGroupOperation)
ERROR_CALL(ChangeClusterResourceGroup)
ERROR_CALL(ChangeClusterResourceGroupEx)
ERROR_CALL(ChangeClusterResourceGroupEx2)
BOOL_CALL(CloseCluster)
BOOL_CALL(CloseClusterGroup)
BOOL_CALL(CloseClusterGroupSet)
BOOL_CALL(CloseClusterNetInterface)
BOOL_CALL(CloseClusterNetwork)
BOOL_CALL(CloseClusterNode)
BOOL_CALL(CloseClusterNotifyPort)
BOOL_CALL(CloseClusterResource)
BOOL_CALL(CloseKeyValueStore)
VOID_CALL(CluFreeFaultDomainInfo)
VOID_CALL(CluFreeGuidArrayPtr)
VOID_CALL(CluFreeStr)
ERROR_CALL(CluGetDriveInfo)
ERROR_CALL(CluGetFaultDomainObject)
ERROR_CALL(CluGetFaultDomainObjects)
ERROR_CALL(CluRemoveFaultDomainObject)
CLUSAPI_EXPORT PVOID WINAPI ClusapiSetReasonHandler(PVOID handler)
{
  return InterlockedExchangePointer(&g_reason_handler, handler);
}
ERROR_CALL(ClusterAddGroupToAffinityRule)
ERROR_CALL(ClusterAddGroupToGroupSet)
ERROR_CALL(ClusterAddGroupToGroupSetWithDomains)
ERROR_CALL(ClusterAddGroupToGroupSetWithDomainsEx)
ERROR_CALL(ClusterAffinityRuleControl)
ERROR_CALL(ClusterBackupKeyValueStore)
ERROR_CALL(ClusterCaptureLiveDump)
ERROR_CALL(ClusterCaptureLiveDumpEx)
ERROR_CALL(ClusterChangeVMSettings)
CLOSE_ENUM_CALL(ClusterCloseEnum)
CLOSE_ENUM_CALL(ClusterCloseEnumEx)
ERROR_CALL(ClusterControl)
ERROR_CALL(ClusterControlEx)
ERROR_CALL(ClusterCreateAffinityRule)
ERROR_CALL(ClusterCreateClusterStorageEnclosure)
ERROR_CALL(ClusterCreateFaultDomain)
ERROR_CALL(ClusterCreateFaultDomainFromXML)
ERROR_CALL(ClusterCreateKeyValueStore)
ERROR_CALL(ClusterCreateKeyValueStoreManager)
ERROR_CALL(ClusterCreateVMReservation)
ERROR_CALL(ClusterCreateVMReservationEx)
ERROR_CALL(ClusterCreateVMReservationWithDomains)
ERROR_CALL(ClusterCreateVMReservationWithDomainsEx)
ERROR_CALL(ClusterDeleteKeyValueStore)
ERROR_CALL(ClusterDeleteKeyValueStoreManager)
ERROR_CALL(ClusterEnum)
ERROR_CALL(ClusterEnumEx)
VOID_CALL(ClusterFreeMemory)
VOID_CALL(ClusterFreeMrrResponse)
VOID_CALL(ClusterFreeVMReservation)
ERROR_CALL(ClusterGetClusterStorageEnclosureObject)
ERROR_CALL(ClusterGetClusterStorageEnclosureObjects)
ERROR_CALL(ClusterGetDriveInfo)
ERROR_CALL(ClusterGetEnumCount)
ERROR_CALL(ClusterGetEnumCountEx)
ERROR_CALL(ClusterGetFaultDomainObject)
ERROR_CALL(ClusterGetFaultDomainObjects)
ERROR_CALL(ClusterGetFaultDomainState)
ERROR_CALL(ClusterGetFaultDomainXML)
ERROR_CALL(ClusterGetKeyValueStoreManagers)
ERROR_CALL(ClusterGetKeyValueStores)
ERROR_CALL(ClusterGetMaximumAccessForToken)
ERROR_CALL(ClusterGetPlacementScore)
ERROR_CALL(ClusterGetPlacementScoreEx)
CLOSE_ENUM_CALL(ClusterGroupCloseEnum)
CLOSE_ENUM_CALL(ClusterGroupCloseEnumEx)
ERROR_CALL(ClusterGroupControl)
ERROR_CALL(ClusterGroupControlEx)
ERROR_CALL(ClusterGroupEnum)
ERROR_CALL(ClusterGroupEnumEx)
ERROR_CALL(ClusterGroupGetEnumCount)
ERROR_CALL(ClusterGroupGetEnumCountEx)
CLUSAPI_EXPORT HANDLE WINAPI ClusterGroupOpenEnum(HANDLE hGroup, DWORD dwType)
{
  return clus_open_enum_impl(hGroup, CLUS_KIND_GROUP, dwType, 0x00000003u);
}

CLUSAPI_EXPORT HANDLE WINAPI ClusterGroupOpenEnumEx(
  HANDLE hCluster,
  LPCWSTR lpszProperties,
  DWORD cbProperties,
  LPCWSTR lpszRoProperties,
  DWORD cbRoProperties,
  DWORD dwFlags
) {
  (void)lpszProperties;
  (void)cbProperties;
  (void)lpszRoProperties;
  (void)cbRoProperties;
  if (dwFlags != 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_enum_impl(hCluster, CLUS_KIND_CLUSTER, 1u, 0u);
}

CLOSE_ENUM_CALL(ClusterGroupSetCloseEnum)
ERROR_CALL(ClusterGroupSetControl)
ERROR_CALL(ClusterGroupSetControlEx)
ERROR_CALL(ClusterGroupSetEnum)
ERROR_CALL(ClusterGroupSetGetEnumCount)
CLUSAPI_EXPORT HANDLE WINAPI ClusterGroupSetOpenEnum(
  HANDLE hCluster, LPCWSTR lpszGroupSetName
) {
  (void)lpszGroupSetName;
  if (!hCluster) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_enum_impl(hCluster, CLUS_KIND_CLUSTER, 1u, 0u);
}
ERROR_CALL(ClusterKeyValueBatchAddCommand)
ERROR_CALL(ClusterKeyValueCloseBatch)
ERROR_CALL(ClusterKeyValueCloseBatchEx)
ERROR_CALL(ClusterKeyValueCreateBatch)
ERROR_CALL(ClusterKeyValueStoreCreateKey)
ERROR_CALL(ClusterKeyValueStoreDeleteKey)
ERROR_CALL(ClusterKeyValueStoreQuery)
ERROR_CALL(ClusterKeyValueStoreQuery2)
ERROR_CALL(ClusterKeyValueStoreUpdateKey)
CLOSE_ENUM_CALL(ClusterNetInterfaceCloseEnum)
ERROR_CALL(ClusterNetInterfaceControl)
ERROR_CALL(ClusterNetInterfaceControlEx)
ERROR_CALL(ClusterNetInterfaceEnum)
CLUSAPI_EXPORT HANDLE WINAPI ClusterNetInterfaceOpenEnum(
  HANDLE hNetInterface, DWORD dwType
) {
  return clus_open_enum_impl(
    hNetInterface, CLUS_KIND_NETINTERFACE, dwType, 0x00000001u
  );
}

CLOSE_ENUM_CALL(ClusterNetworkCloseEnum)
ERROR_CALL(ClusterNetworkControl)
ERROR_CALL(ClusterNetworkControlEx)
ERROR_CALL(ClusterNetworkEnum)
ERROR_CALL(ClusterNetworkGetEnumCount)
VOID_CALL(ClusterNetworkHealthFreeInterfaceConnections)
VOID_CALL(ClusterNetworkHealthFreeNodeConnections)
ERROR_CALL(ClusterNetworkHealthGetInterfaceConnections)
ERROR_CALL(ClusterNetworkHealthGetNodeConnections)
CLUSAPI_EXPORT HANDLE WINAPI ClusterNetworkOpenEnum(
  HANDLE hNetwork, DWORD dwType
) {
  return clus_open_enum_impl(hNetwork, CLUS_KIND_NETWORK, dwType, 0x00000001u);
}

CLOSE_ENUM_CALL(ClusterNodeCloseEnum)
CLOSE_ENUM_CALL(ClusterNodeCloseEnumEx)
ERROR_CALL(ClusterNodeControl)
ERROR_CALL(ClusterNodeControlEx)
ERROR_CALL(ClusterNodeEnum)
ERROR_CALL(ClusterNodeEnumEx)
ERROR_CALL(ClusterNodeGetEnumCount)
ERROR_CALL(ClusterNodeGetEnumCountEx)
CLUSAPI_EXPORT HANDLE WINAPI ClusterNodeOpenEnum(HANDLE hNode, DWORD dwType)
{
  return clus_open_enum_impl(hNode, CLUS_KIND_NODE, dwType, 0x00000003u);
}

CLUSAPI_EXPORT HANDLE WINAPI ClusterNodeOpenEnumEx(
  HANDLE hNode, DWORD dwType, PVOID pOptions
) {
  (void)pOptions;
  return clus_open_enum_impl(hNode, CLUS_KIND_NODE, dwType, 0x00000003u);
}

ERROR_CALL(ClusterNodeReplacement)
CLUSAPI_EXPORT HANDLE WINAPI ClusterOpenEnum(HANDLE hCluster, DWORD dwType)
{
  return clus_open_enum_impl(
    hCluster, CLUS_KIND_CLUSTER, dwType, 0xF000003Fu
  );
}

CLUSAPI_EXPORT HANDLE WINAPI ClusterOpenEnumEx(
  HANDLE hCluster, DWORD dwType, PVOID pOptions
) {
  (void)pOptions;
  return clus_open_enum_impl(
    hCluster, CLUS_KIND_CLUSTER, dwType, 0xF000003Fu
  );
}
ERROR_CALL(ClusterRegBatchAddCommand)
ERROR_CALL(ClusterRegBatchCloseNotification)
ERROR_CALL(ClusterRegBatchReadCommand)
ERROR_CALL(ClusterRegCloseBatch)
ERROR_CALL(ClusterRegCloseBatchEx)
ERROR_CALL(ClusterRegCloseBatchNotifyPort)
ERROR_CALL(ClusterRegCloseKey)
ERROR_CALL(ClusterRegCloseReadBatch)
ERROR_CALL(ClusterRegCloseReadBatchEx)
ERROR_CALL(ClusterRegCloseReadBatchReply)
ERROR_CALL(ClusterRegCreateBatch)
ERROR_CALL(ClusterRegCreateBatchNotifyPort)
ERROR_CALL(ClusterRegCreateKey)
ERROR_CALL(ClusterRegCreateKeyEx)
ERROR_CALL(ClusterRegCreateKeyForceSync)
ERROR_CALL(ClusterRegCreateReadBatch)
ERROR_CALL(ClusterRegDeleteKey)
ERROR_CALL(ClusterRegDeleteKeyEx)
ERROR_CALL(ClusterRegDeleteKeyForceSync)
ERROR_CALL(ClusterRegDeleteValue)
ERROR_CALL(ClusterRegDeleteValueEx)
ERROR_CALL(ClusterRegDeleteValueForceSync)
ERROR_CALL(ClusterRegEnumKey)
ERROR_CALL(ClusterRegEnumValue)
ERROR_CALL(ClusterRegGetBatchNotification)
ERROR_CALL(ClusterRegGetKeySecurity)
ERROR_CALL(ClusterRegOpenKey)
ERROR_CALL(ClusterRegQueryAllValues)
ERROR_CALL(ClusterRegQueryInfoKey)
ERROR_CALL(ClusterRegQueryValue)
ERROR_CALL(ClusterRegReadBatchAddCommand)
ERROR_CALL(ClusterRegReadBatchReplyNextCommand)
ERROR_CALL(ClusterRegSetKeySecurity)
ERROR_CALL(ClusterRegSetKeySecurityEx)
ERROR_CALL(ClusterRegSetValue)
ERROR_CALL(ClusterRegSetValueEx)
ERROR_CALL(ClusterRegSetValueForceSync)
ERROR_CALL(ClusterRegSyncDatabase)
ERROR_CALL(ClusterRemoveAffinityRule)
ERROR_CALL(ClusterRemoveClusterStorageEnclosure)
ERROR_CALL(ClusterRemoveFaultDomain)
ERROR_CALL(ClusterRemoveGroupFromAffinityRule)
ERROR_CALL(ClusterRemoveGroupFromGroupSet)
ERROR_CALL(ClusterRemoveGroupFromGroupSetEx)
CLOSE_ENUM_CALL(ClusterResourceCloseEnum)
CLOSE_ENUM_CALL(ClusterResourceCloseEnumEx)
ERROR_CALL(ClusterResourceControl)
ERROR_CALL(ClusterResourceControlAsUser)
ERROR_CALL(ClusterResourceControlAsUserEx)
ERROR_CALL(ClusterResourceControlEx)
ERROR_CALL(ClusterResourceEnum)
ERROR_CALL(ClusterResourceEnumEx)
ERROR_CALL(ClusterResourceGetEnumCount)
ERROR_CALL(ClusterResourceGetEnumCountEx)
CLUSAPI_EXPORT HANDLE WINAPI ClusterResourceOpenEnum(
  HANDLE hResource, DWORD dwType
) {
  return clus_open_enum_impl(
    hResource, CLUS_KIND_RESOURCE, dwType, 0x00000007u
  );
}

CLUSAPI_EXPORT HANDLE WINAPI ClusterResourceOpenEnumEx(
  HANDLE hCluster,
  LPCWSTR lpszProperties,
  DWORD cbProperties,
  LPCWSTR lpszRoProperties,
  DWORD cbRoProperties,
  DWORD dwFlags
) {
  (void)lpszProperties;
  (void)cbProperties;
  (void)lpszRoProperties;
  (void)cbRoProperties;
  if (dwFlags != 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_enum_impl(hCluster, CLUS_KIND_CLUSTER, 1u, 0u);
}

CLOSE_ENUM_CALL(ClusterResourceTypeCloseEnum)
ERROR_CALL(ClusterResourceTypeControl)
ERROR_CALL(ClusterResourceTypeControlAsUser)
ERROR_CALL(ClusterResourceTypeControlAsUserEx)
ERROR_CALL(ClusterResourceTypeControlEx)
ERROR_CALL(ClusterResourceTypeEnum)
ERROR_CALL(ClusterResourceTypeGetEnumCount)
CLUSAPI_EXPORT HANDLE WINAPI ClusterResourceTypeOpenEnum(
  HANDLE hCluster, LPCWSTR lpszResourceTypeName, DWORD dwType
) {
  if (!lpszResourceTypeName || !*lpszResourceTypeName) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_enum_impl(
    hCluster, CLUS_KIND_CLUSTER, dwType, 0x00000003u
  );
}
ERROR_CALL(ClusterRestoreKeyValueStore)
ERROR_CALL(ClusterSendReceiveMrr)
ERROR_CALL(ClusterSendReceiveMrrAsUser)
ERROR_CALL(ClusterSetAccountAccess)
ERROR_CALL(ClusterSetClusterStorageEnclosure)
ERROR_CALL(ClusterSetFaultDomain)
ERROR_CALL(ClusterSetNodeFaultDomain)
ERROR_CALL(ClusterSharedVolumeClearBackupState)
ERROR_CALL(ClusterSharedVolumeSetSnapshotState)
ERROR_CALL(ClusterStmFindDisk)
ERROR_CALL(ClusterUpgradeFunctionalLevel)
ERROR_CALL(ClusterUpgradeFunctionalLevelEx)
ERROR_CALL(ClusterWprAddMarker)
ERROR_CALL(ClusterWprCancel)
ERROR_CALL(ClusterWprCaptureState)
ERROR_CALL(ClusterWprFlush)
ERROR_CALL(ClusterWprFlush2)
ERROR_CALL(ClusterWprStart)
ERROR_CALL(ClusterWprStop)
ERROR_CALL(ClusterWprStop2)
CLUSAPI_EXPORT HANDLE WINAPI CreateCluster(
  const CREATE_CLUSTER_CONFIG_ *pConfig,
  PVOID pfnProgressCallback,
  PVOID pvCallbackArg
) {
  (void)pfnProgressCallback;
  (void)pvCallbackArg;
  if (!pConfig || !pConfig->dwVersion || !pConfig->lpszClusterName ||
      !*pConfig->lpszClusterName) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  if (!pConfig->fEmptyCluster &&
      (pConfig->cNodes == 0 || !pConfig->ppszNodeNames)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_cluster_impl(
    pConfig->lpszClusterName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterAvailabilitySet(
  HANDLE hCluster, LPCWSTR lpszAvailabilitySetName, PVOID pConfig
) {
  (void)pConfig;
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUPSET,
    lpszAvailabilitySetName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterGroup(
  HANDLE hCluster, LPCWSTR lpszGroupName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUP,
    lpszGroupName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterGroupEx(
  HANDLE hCluster, LPCWSTR lpszGroupName, PVOID pGroupInfo
) {
  (void)pGroupInfo;
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUP,
    lpszGroupName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterGroupSet(
  HANDLE hCluster, LPCWSTR lpszGroupSetName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUPSET,
    lpszGroupSetName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

ERROR_CALL(CreateClusterManagementPoint)
ERROR_CALL(CreateClusterNameAccount)
CLUSAPI_EXPORT HANDLE WINAPI CreateClusterNotifyPort(
  HANDLE hChange, HANDLE hCluster, DWORD dwFilter, DWORD_PTR dwNotifyKey
) {
  CLUS_OBJ *cluster = nullptr;
  if (hCluster != INVALID_HANDLE_VALUE) {
    cluster = clus_validate_kind(hCluster, CLUS_KIND_CLUSTER);
    if (!cluster) {
      SetLastError(ERROR_INVALID_HANDLE);
      return nullptr;
    }
  }

  if (hChange != INVALID_HANDLE_VALUE) {
    CLUS_OBJ *port = clus_validate_kind(hChange, CLUS_KIND_NOTIFY);
    if (!port) {
      SetLastError(ERROR_INVALID_HANDLE);
      return nullptr;
    }

    AcquireSRWLockExclusive(&g_clus_lock);
    port->Flags |= dwFilter;
    port->NotifyKey = dwNotifyKey;
    if (cluster) {
      port->Parent = cluster;
    }

    ReleaseSRWLockExclusive(&g_clus_lock);
    SetLastError(ERROR_SUCCESS);
    return hChange;
  }

  CLUS_OBJ *port = clus_alloc_obj(
    CLUS_KIND_NOTIFY, cluster, nullptr, 0, dwFilter
  );
  if (!port) {
    return nullptr;
  }

  port->NotifyKey = dwNotifyKey;
  port->Event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetLastError(ERROR_SUCCESS);
  return (HANDLE)port;
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterNotifyPortV2(
  HANDLE hChange,
  HANDLE hCluster,
  PVOID Filters,
  DWORD dwFilterCount,
  DWORD_PTR dwNotifyKey
) {
  if (dwFilterCount > 0 && !Filters) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return CreateClusterNotifyPort(
    hChange, hCluster, dwFilterCount, dwNotifyKey
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterResource(
  HANDLE hGroup,
  LPCWSTR lpszResourceName,
  LPCWSTR lpszResourceType,
  DWORD dwFlags
) {
  if (!lpszResourceType || !*lpszResourceType) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_child_impl(
    hGroup, CLUS_KIND_GROUP, CLUS_KIND_RESOURCE,
    lpszResourceName, MAXIMUM_ALLOWED, nullptr, dwFlags
  );
}

CLUSAPI_EXPORT HANDLE WINAPI CreateClusterResourceEx(
  HANDLE hGroup,
  LPCWSTR lpszResourceName,
  LPCWSTR lpszResourceType,
  DWORD dwFlags,
  LPCWSTR lpszClusterResourceId
) {
  (void)lpszClusterResourceId;
  return CreateClusterResource(
    hGroup, lpszResourceName, lpszResourceType, dwFlags
  );
}

ERROR_CALL(CreateClusterResourceType)
ERROR_CALL(CreateClusterResourceTypeEx)
CLUSAPI_EXPORT HANDLE WINAPI CreateClusterResourceWithId(
  HANDLE hGroup,
  LPCWSTR lpszResourceName,
  LPCWSTR lpszResourceType,
  DWORD dwFlags,
  LPCWSTR lpszResourceId
) {
  (void)lpszResourceId;
  return CreateClusterResource(
    hGroup, lpszResourceName, lpszResourceType, dwFlags
  );
}
ERROR_CALL(DeleteClusterGroup)
ERROR_CALL(DeleteClusterGroupEx)
ERROR_CALL(DeleteClusterGroupSet)
ERROR_CALL(DeleteClusterGroupSetEx)
ERROR_CALL(DeleteClusterResource)
ERROR_CALL(DeleteClusterResourceEx)
ERROR_CALL(DeleteClusterResourceType)
ERROR_CALL(DeleteClusterResourceTypeEx)
ERROR_CALL(DestroyCluster)
ERROR_CALL(DestroyClusterGroup)
ERROR_CALL(DestroyClusterGroupEx)
ERROR_CALL(DetermineCNOResTypeFromCluster)
ERROR_CALL(DetermineCNOResTypeFromNodelist)
ERROR_CALL(DetermineClusterCloudTypeFromCluster)
ERROR_CALL(DetermineClusterCloudTypeFromNodelist)
ERROR_CALL(EvictClusterNode)
ERROR_CALL(EvictClusterNodeEx)
ERROR_CALL(EvictClusterNodeEx2)
ERROR_CALL(FailClusterResource)
ERROR_CALL(FailClusterResourceEx)
VOID_CALL(FreeClusFaultDomainInfo)
VOID_CALL(FreeClusFaultDomainInfoArray)
VOID_CALL(FreeClusFaultDomainXML)
VOID_CALL(FreeClusKeyValueEntry)
VOID_CALL(FreeClusKeyValueEntryArray)
VOID_CALL(FreeClusKeyValueStoreInfo)
VOID_CALL(FreeClusKeyValueStoreInfoArray)
VOID_CALL(FreeClusKeyValueStoreManagerInfo)
VOID_CALL(FreeClusKeyValueStoreManagerInfoArray)
VOID_CALL(FreeClusStorageEnclosureInfo)
VOID_CALL(FreeClusStorageEnclosureInfoArray)
NOTHING_CALL(GetClusterFromGroup)
NOTHING_CALL(GetClusterFromNetInterface)
NOTHING_CALL(GetClusterFromNetwork)
NOTHING_CALL(GetClusterFromNode)
NOTHING_CALL(GetClusterFromResource)
NOTHING_CALL(GetClusterGroupKey)
STATE_CALL(GetClusterGroupState)
ERROR_CALL(GetClusterInformation)
NOTHING_CALL(GetClusterKey)
ERROR_CALL(GetClusterNetInterface)
NOTHING_CALL(GetClusterNetInterfaceKey)
STATE_CALL(GetClusterNetInterfaceState)
ERROR_CALL(GetClusterNetworkId)
NOTHING_CALL(GetClusterNetworkKey)
STATE_CALL(GetClusterNetworkState)
ERROR_CALL(GetClusterNodeId)
NOTHING_CALL(GetClusterNodeKey)
STATE_CALL(GetClusterNodeState)
ERROR_CALL(GetClusterNotify)
ERROR_CALL(GetClusterNotifyV2)
ERROR_CALL(GetClusterQuorumResource)
ERROR_CALL(GetClusterResourceDependencyExpression)
NOTHING_CALL(GetClusterResourceKey)
ERROR_CALL(GetClusterResourceNetworkName)
STATE_CALL(GetClusterResourceState)
NOTHING_CALL(GetClusterResourceTypeKey)
ERROR_CALL(GetClusterSharedVolumeNameForFile)
ERROR_CALL(GetClusterUserMgrCredential)
ERROR_CALL(GetNodeCloudTypeDW)
ERROR_CALL(GetNotifyEventHandle)
ERROR_CALL(InitializeClusFaultDomainInfo)
ERROR_CALL(InitializeClusFaultDomainInfoArray)
ERROR_CALL(InitializeClusKeyValueEntry)
ERROR_CALL(InitializeClusKeyValueEntryArray)
ERROR_CALL(InitializeClusKeyValueStoreInfo)
ERROR_CALL(InitializeClusKeyValueStoreInfoArray)
ERROR_CALL(InitializeClusKeyValueStoreManagerInfo)
ERROR_CALL(InitializeClusKeyValueStoreManagerInfoArray)
ERROR_CALL(InitializeClusStorageEnclosureInfo)
ERROR_CALL(InitializeClusStorageEnclosureInfoArray)
ERROR_CALL(InvokeClusterNativeUpdateControl)
CLUSAPI_EXPORT BOOL WINAPI IsFileOnClusterSharedVolume(LPCWSTR path)
{
  if (!path || !*path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SetLastError(ERROR_SUCCESS);
  return FALSE;
}
ERROR_CALL(MoveClusterGroup)
ERROR_CALL(MoveClusterGroupEx)
ERROR_CALL(MoveClusterGroupEx2)
ERROR_CALL(OfflineClusterGroup)
ERROR_CALL(OfflineClusterGroupEx)
ERROR_CALL(OfflineClusterGroupEx2)
ERROR_CALL(OfflineClusterResource)
ERROR_CALL(OfflineClusterResourceEx)
ERROR_CALL(OfflineClusterResourceEx2)
ERROR_CALL(OnlineClusterGroup)
ERROR_CALL(OnlineClusterGroupEx)
ERROR_CALL(OnlineClusterGroupEx2)
ERROR_CALL(OnlineClusterResource)
ERROR_CALL(OnlineClusterResourceEx)
ERROR_CALL(OnlineClusterResourceEx2)
CLUSAPI_EXPORT HANDLE WINAPI OpenCluster(LPCWSTR lpszClusterName)
{
  return clus_open_cluster_impl(lpszClusterName, MAXIMUM_ALLOWED, nullptr, 0);
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterEx(
  LPCWSTR lpszClusterName, DWORD dwDesiredAccess, LPDWORD lpdwGrantedAccess
) {
  return clus_open_cluster_impl(
    lpszClusterName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterEx2(
  LPCWSTR lpszClusterName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess,
  DWORD dwFlags
) {
  return clus_open_cluster_impl(
    lpszClusterName, dwDesiredAccess, lpdwGrantedAccess, dwFlags
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterGroup(
  HANDLE hCluster, LPCWSTR lpszGroupName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUP,
    lpszGroupName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterGroupEx(
  HANDLE hCluster,
  LPCWSTR lpszGroupName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUP,
    lpszGroupName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterGroupSet(
  HANDLE hCluster, LPCWSTR lpszGroupSetName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_GROUPSET,
    lpszGroupSetName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNetInterface(
  HANDLE hCluster, LPCWSTR lpszInterfaceName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NETINTERFACE,
    lpszInterfaceName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNetInterfaceEx(
  HANDLE hCluster,
  LPCWSTR lpszInterfaceName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NETINTERFACE,
    lpszInterfaceName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNetwork(
  HANDLE hCluster, LPCWSTR lpszNetworkName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NETWORK,
    lpszNetworkName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNetworkEx(
  HANDLE hCluster,
  LPCWSTR lpszNetworkName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NETWORK,
    lpszNetworkName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNode(
  HANDLE hCluster, LPCWSTR lpszNodeName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NODE,
    lpszNodeName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNodeById(
  HANDLE hCluster, DWORD nodeId
) {
  if (nodeId == 0 || nodeId >= 0x96u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  WCHAR name[16];
  _snwprintf(name, ARRAYSIZE(name), L"%u", nodeId);
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NODE,
    name, MAXIMUM_ALLOWED, nullptr, nodeId
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterNodeEx(
  HANDLE hCluster,
  LPCWSTR lpszNodeName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_NODE,
    lpszNodeName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterResource(
  HANDLE hCluster, LPCWSTR lpszResourceName
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_RESOURCE,
    lpszResourceName, MAXIMUM_ALLOWED, nullptr, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenClusterResourceEx(
  HANDLE hCluster,
  LPCWSTR lpszResourceName,
  DWORD dwDesiredAccess,
  LPDWORD lpdwGrantedAccess
) {
  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_RESOURCE,
    lpszResourceName, dwDesiredAccess, lpdwGrantedAccess, 0
  );
}

CLUSAPI_EXPORT HANDLE WINAPI OpenKeyValueStore(
  HANDLE hCluster,
  LPCWSTR lpszManagerName,
  LPCWSTR lpszStoreName,
  DWORD dwFlags
) {
  if (!lpszManagerName || !*lpszManagerName || !lpszStoreName ||
      !*lpszStoreName) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  return clus_open_child_impl(
    hCluster, CLUS_KIND_CLUSTER, CLUS_KIND_KVSTORE,
    lpszStoreName, MAXIMUM_ALLOWED, nullptr, dwFlags
  );
}
ERROR_CALL(PauseClusterNode)
ERROR_CALL(PauseClusterNodeEx)
ERROR_CALL(PauseClusterNodeEx2)
ERROR_CALL(RegisterClusterNotify)
ERROR_CALL(RegisterClusterNotifyV2)
ERROR_CALL(RegisterClusterResourceTypeNotifyV2)
ERROR_CALL(RemoveClusterFabricControllerManager)
ERROR_CALL(RemoveClusterGroupDependency)
ERROR_CALL(RemoveClusterGroupDependencyEx)
ERROR_CALL(RemoveClusterGroupSetDependency)
ERROR_CALL(RemoveClusterGroupSetDependencyEx)
ERROR_CALL(RemoveClusterGroupToGroupSetDependency)
ERROR_CALL(RemoveClusterGroupToGroupSetDependencyEx)
ERROR_CALL(RemoveClusterNameAccount)
ERROR_CALL(RemoveClusterResourceDependency)
ERROR_CALL(RemoveClusterResourceDependencyEx)
ERROR_CALL(RemoveClusterResourceNode)
ERROR_CALL(RemoveClusterResourceNodeEx)
ERROR_CALL(RemoveClusterStorageNode)
ERROR_CALL(RemoveCrossClusterGroupSetDependency)
ERROR_CALL(RemoveResourceFromClusterSharedVolumes)
ERROR_CALL(RepairClusterNameAccount)
ERROR_CALL(RestartClusterResource)
ERROR_CALL(RestartClusterResourceEx)
ERROR_CALL(RestoreClusterDatabase)
ERROR_CALL(ResumeClusterNode)
ERROR_CALL(ResumeClusterNodeEx)
ERROR_CALL(ResumeClusterNodeEx2)
ERROR_CALL(SetClusterGroupName)
ERROR_CALL(SetClusterGroupNameEx)
ERROR_CALL(SetClusterGroupNodeList)
ERROR_CALL(SetClusterGroupNodeListEx)
ERROR_CALL(SetClusterGroupSetDependencyExpression)
ERROR_CALL(SetClusterGroupSetDependencyExpressionEx)
ERROR_CALL(SetClusterName)
ERROR_CALL(SetClusterNameEx)
ERROR_CALL(SetClusterNetworkName)
ERROR_CALL(SetClusterNetworkNameEx)
ERROR_CALL(SetClusterNetworkPriorityOrder)
ERROR_CALL(SetClusterQuorumResource)
ERROR_CALL(SetClusterQuorumResourceEx)
ERROR_CALL(SetClusterResourceDependencyExpression)
ERROR_CALL(SetClusterResourceName)
ERROR_CALL(SetClusterResourceNameEx)
ERROR_CALL(SetClusterServiceAccountPassword)
ERROR_CALL(SetGroupDependencyExpression)
ERROR_CALL(SetGroupDependencyExpressionEx)
