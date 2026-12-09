/* Only the two fixed transfer service classes use this path. No registry-selected
 * pipe names or OBJREFs from the writable class table are trusted here. */
#include "orpc.h"
#include <mime/win32/bits.h>
#include <mime/win32/winsvc.h>
#include <mime/transfer_factory_wire.h>

static const CLSID delivery_class = {0x5b99fa76, 0x721c, 0x423c, {0xad, 0xac, 0x56, 0xd0, 0x3c, 0x8a, 0x80, 0x07}};

typedef SC_HANDLE(WINAPI *SCM_OPEN)(LPCWSTR, LPCWSTR, DWORD);
typedef SC_HANDLE(WINAPI *SERVICE_OPEN)(SC_HANDLE, LPCWSTR, DWORD);
typedef BOOL(WINAPI *START_SERVICE_FN)(SC_HANDLE, DWORD, LPCWSTR *);
typedef BOOL(WINAPI *SERVICE_QUERY)(SC_HANDLE, SC_STATUS_TYPE, BYTE *, DWORD, DWORD *);
typedef BOOL(WINAPI *SERVICE_CLOSE)(SC_HANDLE);

static BOOL exchange(HANDLE pipe, HANDLE event, XFER_FACTORY_PACKET *packet)
{
    DWORD bytes;
    BYTE request = 1;
    OVERLAPPED io = {.hEvent = event};
    BOOL sent = WriteFile(pipe, &request, sizeof(request), &bytes, &io);
    if (!sent && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0)
            CancelIoEx(pipe, &io);
        sent = GetOverlappedResult(pipe, &io, &bytes, TRUE);
    }
    if (!sent || bytes != sizeof(request))
        return FALSE;
    io = (OVERLAPPED){.hEvent = event};
    ResetEvent(event);
    BOOL read = ReadFile(pipe, packet, sizeof(*packet), &bytes, &io);
    if (!read && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0)
            CancelIoEx(pipe, &io);
        read = GetOverlappedResult(pipe, &io, &bytes, TRUE);
    }
    /* Closing the pipe releases the listener's wait after the read. */
    return read && bytes == sizeof(*packet);
}

static BOOL service_pid(SERVICE_QUERY query, SC_HANDLE service, DWORD *pid, DWORD *observed)
{
    SERVICE_STATUS_PROCESS status;
    DWORD bytes;
    if (!query(service, SC_STATUS_PROCESS_INFO, (BYTE *)&status, sizeof(status), &bytes)) {
        if (observed) *observed = GetLastError() << 8;
        return FALSE;
    }
    if (observed) *observed = status.dwCurrentState;
    if (status.dwCurrentState != SERVICE_RUNNING || !status.dwProcessId)
        return FALSE;
    *pid = status.dwProcessId;
    return TRUE;
}

HRESULT OrpcGetTransferClass(REFCLSID clsid, REFIID iid, void **object)
{
    LPCWSTR name, pipe_name;
    if (IsEqualGUID(clsid, &CLSID_BackgroundCopyManager)) {
        name = L"BITS";
        pipe_name = XFER_BITS_PIPE;
    } else if (IsEqualGUID(clsid, &delivery_class)) {
        name = L"DoSvc";
        pipe_name = XFER_DO_PIPE;
    } else {
        return REGDB_E_CLASSNOTREG;
    }
    HMODULE advapi = LoadLibraryExW(L"advapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!advapi)
        return HRESULT_FROM_WIN32(GetLastError());
    SCM_OPEN open_scm = (void *)GetProcAddress(advapi, "OpenSCManagerW");
    SERVICE_OPEN open_service = (void *)GetProcAddress(advapi, "OpenServiceW");
    START_SERVICE_FN start = (void *)GetProcAddress(advapi, "StartServiceW");
    SERVICE_QUERY query = (void *)GetProcAddress(advapi, "QueryServiceStatusEx");
    SERVICE_CLOSE close = (void *)GetProcAddress(advapi, "CloseServiceHandle");
    HRESULT hr = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    SC_HANDLE scm = nullptr, service = nullptr;
    if (!open_scm || !open_service || !start || !query || !close)
        goto done;
    scm = open_scm(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto done;
    }
    service = open_service(scm, name, SERVICE_QUERY_STATUS | SERVICE_START);
    if (!service) {
        DWORD error = GetLastError();
        hr = error == ERROR_SERVICE_DOES_NOT_EXIST ? REGDB_E_CLASSNOTREG : HRESULT_FROM_WIN32(error);
        goto done;
    }
    DWORD pid;
    if (!service_pid(query, service, &pid, nullptr) && !start(service, 0, nullptr)) {
        DWORD error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) {
            hr = HRESULT_FROM_WIN32(error);
            goto done;
        }
    }
    XFER_FACTORY_PACKET packet;
    ULONGLONG deadline = GetTickCount64() + XFER_FACTORY_TIMEOUT_MS;
    hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    DWORD observed = 0, pipe_error = 0;
    do {
        if (service_pid(query, service, &pid, &observed)) {
            HANDLE pipe = CreateFileW(pipe_name, XFER_FACTORY_ACCESS, 0, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
            if (pipe != INVALID_HANDLE_VALUE) {
                ULONG server;
                DWORD verified;
                if (!GetNamedPipeServerProcessId(pipe, &server) || server != pid ||
                    !service_pid(query, service, &verified, nullptr) || verified != server) {
                    CloseHandle(pipe);
                    hr = E_ACCESSDENIED;
                    break;
                }
                HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                BOOL ok = event && exchange(pipe, event, &packet);
                pipe_error = ok ? 0 : GetLastError();
                if (event)
                    CloseHandle(event);
                CloseHandle(pipe);
                if (ok) {
                    hr = S_OK;
                    break;
                }
            } else {
                pipe_error = GetLastError();
                if (pipe_error == ERROR_ACCESS_DENIED) {
                    hr = E_ACCESSDENIED;
                    break;
                }
            }
        }
        Sleep(25);
    } while (GetTickCount64() < deadline);
    if (FAILED(hr)) {
        char line[96];
        _snprintf(line, sizeof(line), "transfer activation %ls: state=%lu pipe=%lu hr=%08lx\n", name,
                  (unsigned long)observed, (unsigned long)pipe_error, (unsigned long)hr);
        OutputDebugStringA(line);
    }
    if (SUCCEEDED(hr)) {
        OBJREF_HEAD head;
        memcpy(&head, packet.objref, sizeof(head));
        if (packet.marker != XFER_FACTORY_MARKER || packet.size < sizeof(head) ||
            packet.size > sizeof(packet.objref) || head.Signature != OBJREF_SIGNATURE || head.Flags != OBJREF_STANDARD ||
            !IsEqualGUID(&head.Iid, &IID_IClassFactory)) {
            hr = RPC_E_INVALID_OBJREF_HR;
        } else {
            IStream *stream;
            hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
            if (SUCCEEDED(hr)) {
                ULONG bytes;
                LARGE_INTEGER zero = {};
                hr = stream->lpVtbl->Write(stream, packet.objref, packet.size, &bytes);
                if (SUCCEEDED(hr) && bytes != packet.size)
                    hr = E_UNEXPECTED;
                if (SUCCEEDED(hr))
                    hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
                if (SUCCEEDED(hr))
                    hr = CoUnmarshalInterface(stream, iid, object);
                stream->lpVtbl->Release(stream);
            }
        }
    }
done:
    if (service)
        close(service);
    if (scm)
        close(scm);
    FreeLibrary(advapi);
    return hr;
}
