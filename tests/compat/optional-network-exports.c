#include <mime/win32/iphlpapi.h>
#include <mime/win32/qos2.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

#define GET(dll, name) typeof(name) *p_##name = (dll) ? (void *)GetProcAddress((dll), #name) : nullptr
#define MUTATION(name, row) \
    check(p_##name && p_##name(nullptr) == ERROR_INVALID_PARAMETER && \
              p_##name(&(row)) == ERROR_NOT_SUPPORTED, #name)

void mainCRTStartup(void)
{
    HMODULE ip = LoadLibraryW(L"iphlpapi.dll");
    HMODULE qos = LoadLibraryW(L"qwave.dll");
    GET(ip, SetIpInterfaceEntry);
    GET(ip, CreateIpForwardEntry);
    GET(ip, DeleteIpForwardEntry);
    GET(ip, CreateIpNetEntry);
    GET(ip, DeleteIpNetEntry);
    MIB_IPINTERFACE_ROW iface = {.Family = AF_INET6, .InterfaceIndex = 1, .NlMtu = 1280};
    MIB_IPFORWARDROW route = {.dwForwardIfIndex = 1};
    MIB_IPNETROW neighbor = {.dwIndex = 1};
    MUTATION(SetIpInterfaceEntry, iface);
    MUTATION(CreateIpForwardEntry, route);
    MUTATION(DeleteIpForwardEntry, route);
    MUTATION(CreateIpNetEntry, neighbor);
    MUTATION(DeleteIpNetEntry, neighbor);
    check(iface.InterfaceIndex == 1 && iface.NlMtu == 1280 && route.dwForwardIfIndex == 1 &&
              neighbor.dwIndex == 1, "IP Helper inputs are not modified");
    check(qos != nullptr, "load qwave.dll");
    GET(qos, QOSCreateHandle);
    GET(qos, QOSCloseHandle);
    GET(qos, QOSAddSocketToFlow);
    GET(qos, QOSRemoveSocketFromFlow);
    GET(qos, QOSSetFlow);
    typedef BOOL (WINAPI *QOS_QUERY_FLOW_FN)(HANDLE, QOS_FLOWID, ULONG, PULONG, PVOID, DWORD, LPOVERLAPPED);
    typedef BOOL (WINAPI *QOS_ENUMERATE_FLOWS_FN)(HANDLE, PULONG, PVOID);
    QOS_QUERY_FLOW_FN p_QOSQueryFlow = qos ? (void *)GetProcAddress(qos, "QOSQueryFlow") : nullptr;
    QOS_ENUMERATE_FLOWS_FN p_QOSEnumerateFlows = qos ? (void *)GetProcAddress(qos, "QOSEnumerateFlows") : nullptr;
    QOS_VERSION version = {1, 0};
    HANDLE handle = nullptr;
    check(p_QOSCreateHandle && p_QOSCreateHandle(&version, &handle) && handle != nullptr,
          "valid qWAVE request creates a handle");
    version.MinorVersion = 1;
    check(p_QOSCreateHandle && !p_QOSCreateHandle(&version, &handle) &&
              GetLastError() == ERROR_NOT_SUPPORTED, "reject invalid qWAVE version");
    check(p_QOSCloseHandle && !p_QOSCloseHandle((HANDLE)1) && GetLastError() == ERROR_INVALID_HANDLE,
          "QOSCloseHandle rejects unknown handle");
    QOS_FLOWID flow = 12;
    check(p_QOSAddSocketToFlow && !p_QOSAddSocketToFlow(nullptr, INVALID_SOCKET, nullptr,
              QOSTrafficTypeBestEffort, 0, &flow) && GetLastError() == ERROR_INVALID_HANDLE && flow == 12,
          "QOSAddSocketToFlow rejects unknown handle without changing flow ID");
    check(p_QOSRemoveSocketFromFlow && !p_QOSRemoveSocketFromFlow(nullptr, INVALID_SOCKET, flow, 0) &&
              GetLastError() == ERROR_INVALID_HANDLE, "QOSRemoveSocketFromFlow rejects unknown handle");
    check(p_QOSSetFlow && !p_QOSSetFlow(nullptr, flow, QOSSetTrafficType, 0, nullptr, 0, nullptr) &&
              GetLastError() == ERROR_INVALID_HANDLE, "QOSSetFlow rejects unknown handle");
    if (handle) {
        flow = 0;
        check(p_QOSAddSocketToFlow && p_QOSAddSocketToFlow(handle, (SOCKET)1, nullptr,
                  QOSTrafficTypeBestEffort, 0, &flow) && flow == 1, "QOSAddSocketToFlow assigns flow ID 1");
        check(p_QOSSetFlow && p_QOSSetFlow(handle, flow, QOSSetTrafficType, 0, nullptr, 0, nullptr),
              "QOSSetFlow accepts a flow on a valid handle");
        check(p_QOSQueryFlow && !p_QOSQueryFlow(handle, flow, QOSSetTrafficType, nullptr, nullptr, 0, nullptr) &&
                  GetLastError() == ERROR_NOT_SUPPORTED, "QOSQueryFlow reports unsupported queries");
        ULONG enumerated = 1;
        check(p_QOSEnumerateFlows && p_QOSEnumerateFlows(handle, &enumerated, nullptr) && enumerated == 0,
              "QOSEnumerateFlows reports no tracked flows");
        check(p_QOSEnumerateFlows && !p_QOSEnumerateFlows(handle, nullptr, nullptr) &&
                  GetLastError() == ERROR_INVALID_PARAMETER, "QOSEnumerateFlows requires a size pointer");
        check(p_QOSRemoveSocketFromFlow && p_QOSRemoveSocketFromFlow(handle, (SOCKET)1, flow, 0),
              "QOSRemoveSocketFromFlow accepts a valid handle");
        check(p_QOSCloseHandle && p_QOSCloseHandle(handle), "QOSCloseHandle closes a valid handle");
        HANDLE other = nullptr;
        version.MinorVersion = 0;
        check(p_QOSCreateHandle && p_QOSCreateHandle(&version, &other) && other && other != handle,
              "new qWAVE handle does not alias the closed one");
        flow = 0;
        check(p_QOSAddSocketToFlow && !p_QOSAddSocketToFlow(handle, (SOCKET)1, nullptr,
                  QOSTrafficTypeBestEffort, 0, &flow) && GetLastError() == ERROR_INVALID_HANDLE && !flow,
              "stale handle cannot allocate a new flow");
        check(p_QOSCloseHandle && !p_QOSCloseHandle(handle) && GetLastError() == ERROR_INVALID_HANDLE &&
              p_QOSCloseHandle(other), "double close leaves the new handle intact");
    }
    check(!failures, "OPTIONAL NETWORK EXPORTS REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
