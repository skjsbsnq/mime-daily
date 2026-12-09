/* Factory discovery for the transfer services, independent of the writable local COM class catalog. */
#include "factory.h"
#include <mime/win32/winerror.h>
#include <mime/win32/winsvc.h>

WINADVAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR *,
                                                                          PULONG);

typedef struct GLOBAL_OPTIONS GLOBAL_OPTIONS;
typedef struct GLOBAL_OPTIONS_VTBL {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(GLOBAL_OPTIONS *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(GLOBAL_OPTIONS *);
    ULONG(STDMETHODCALLTYPE *Release)(GLOBAL_OPTIONS *);
    HRESULT(STDMETHODCALLTYPE *Set)(GLOBAL_OPTIONS *, DWORD, ULONG_PTR);
} GLOBAL_OPTIONS_VTBL;
struct GLOBAL_OPTIONS {
    const GLOBAL_OPTIONS_VTBL *lpVtbl;
};

static const GUID options_class = {0x34b, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID options_iid = {0x15b, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

static HRESULT strong_unmarshaling(void)
{
    GLOBAL_OPTIONS *options;
    HRESULT hr = CoCreateInstance(&options_class, nullptr, CLSCTX_INPROC_SERVER, &options_iid, (void **)&options);
    if (SUCCEEDED(hr)) {
        hr = options->lpVtbl->Set(options, 5 /* COMGLB_UNMARSHALING_POLICY */, 1 /* STRONG */);
        options->lpVtbl->Release(options);
    }
    return hr;
}

static BOOL finish_io(XFER_FACTORY *state, OVERLAPPED *io, DWORD timeout)
{
    const HANDLE events[] = {state->stop, state->event};
    DWORD bytes;
    if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, timeout) == WAIT_OBJECT_0 + 1)
        return GetOverlappedResult(state->pipe, io, &bytes, FALSE);
    CancelIoEx(state->pipe, io);
    GetOverlappedResult(state->pipe, io, &bytes, TRUE);
    return FALSE;
}

static DWORD WINAPI serve_factory(void *context)
{
    XFER_FACTORY *state = context;
    while (WaitForSingleObject(state->stop, 0) == WAIT_TIMEOUT) {
        OVERLAPPED io = {.hEvent = state->event};
        ResetEvent(state->event);
        if (!ConnectNamedPipe(state->pipe, &io)) {
            DWORD error = GetLastError();
            if (error == ERROR_IO_PENDING) {
                if (!finish_io(state, &io, INFINITE)) {
                    DisconnectNamedPipe(state->pipe);
                    continue;
                }
            } else if (error != ERROR_PIPE_CONNECTED) {
                DisconnectNamedPipe(state->pipe);
                if (WaitForSingleObject(state->stop, 50) != WAIT_TIMEOUT)
                    break;
                continue;
            }
        }
        /* The client sends a single byte so it has issued ReadFile before we disconnect. */
        BYTE request = 0;
        DWORD bytes = 0;
        io = (OVERLAPPED){.hEvent = state->event};
        ResetEvent(state->event);
        BOOL read = ReadFile(state->pipe, &request, 1, &bytes, &io);
        if (!read && GetLastError() == ERROR_IO_PENDING)
            read = finish_io(state, &io, 250);
        if (read && request == 1) {
            io = (OVERLAPPED){.hEvent = state->event};
            ResetEvent(state->event);
            if (!WriteFile(state->pipe, &state->packet, sizeof(state->packet), &bytes, &io) &&
                GetLastError() == ERROR_IO_PENDING)
                finish_io(state, &io, 250);
            /* DisconnectNamedPipe discards unread data. A client with a pending
             * read sees it immediately; wait for its acknowledgment (or close). */
            io = (OVERLAPPED){.hEvent = state->event};
            ResetEvent(state->event);
            if (!ReadFile(state->pipe, &request, 1, &bytes, &io) && GetLastError() == ERROR_IO_PENDING)
                finish_io(state, &io, 250);
        }
        DisconnectNamedPipe(state->pipe);
    }
    return 0;
}

HRESULT XferFactoryStart(XFER_FACTORY *state, LPCWSTR name, IClassFactory *factory)
{
    HRESULT hr = strong_unmarshaling();
    if (FAILED(hr))
        return hr;
    PSECURITY_DESCRIPTOR sd;
    /* CreateFile adds READ_ATTRIBUTES and SYNCHRONIZE to the data access.
     * The client still cannot create pipe instances or change the security. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;NS)(A;;0x100083;;;AU)", 1, &sd, nullptr))
        return HRESULT_FROM_WIN32(GetLastError());
    SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
    state->pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
                                  1, sizeof(state->packet), 1, 0, &sa);
    DWORD error = GetLastError();
    LocalFree(sd);
    if (state->pipe == INVALID_HANDLE_VALUE) {
        state->pipe = nullptr;
        return HRESULT_FROM_WIN32(error);
    }
    IStream *reference = nullptr;
    LARGE_INTEGER zero = {};
    ULARGE_INTEGER size = {};
    hr = CreateStreamOnHGlobal(nullptr, TRUE, &reference);
    if (SUCCEEDED(hr)) {
        hr = CoMarshalInterface(reference, &IID_IClassFactory, (IUnknown *)factory, MSHCTX_LOCAL, nullptr,
                                MSHLFLAGS_TABLESTRONG);
        if (SUCCEEDED(hr))
            state->reference = reference;
        else
            reference->lpVtbl->Release(reference);
    }
    if (SUCCEEDED(hr))
        hr = reference->lpVtbl->Seek(reference, zero, STREAM_SEEK_CUR, &size);
    if (SUCCEEDED(hr) && (!size.QuadPart || size.QuadPart > sizeof(state->packet.objref)))
        hr = E_UNEXPECTED;
    if (SUCCEEDED(hr))
        hr = reference->lpVtbl->Seek(reference, zero, STREAM_SEEK_SET, nullptr);
    if (SUCCEEDED(hr))
        hr = reference->lpVtbl->Read(reference, state->packet.objref, (DWORD)size.QuadPart, &state->packet.size);
    if (SUCCEEDED(hr) && state->packet.size != size.QuadPart)
        hr = E_UNEXPECTED;
    state->packet.marker = XFER_FACTORY_MARKER;
    if (SUCCEEDED(hr)) {
        state->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        state->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!state->stop || !state->event)
            hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr)) {
        state->thread = CreateThread(nullptr, 0, serve_factory, state, 0, nullptr);
        if (!state->thread)
            hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (FAILED(hr))
        XferFactoryStop(state);
    return hr;
}

void XferFactoryStop(XFER_FACTORY *state)
{
    if (state->thread) {
        SetEvent(state->stop);
        WaitForSingleObject(state->thread, INFINITE);
        CloseHandle(state->thread);
    }
    if (state->pipe)
        CloseHandle(state->pipe);
    if (state->event)
        CloseHandle(state->event);
    if (state->stop)
        CloseHandle(state->stop);
    if (state->reference) {
        LARGE_INTEGER zero = {};
        state->reference->lpVtbl->Seek(state->reference, zero, STREAM_SEEK_SET, nullptr);
        CoReleaseMarshalData(state->reference);
        state->reference->lpVtbl->Release(state->reference);
    }
    memset(state, 0, sizeof(*state));
}
