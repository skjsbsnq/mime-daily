#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    DWORD n;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, ok ? "PASS " : "FAIL ", 5, &n, nullptr);
    WriteFile(h, s, lstrlenA(s), &n, nullptr);
    WriteFile(h, "\r\n", 2, &n, nullptr);
    failures += !ok;
}

static void pipes(void)
{
    const WCHAR path[] = L"\\\\.\\pipe\\MimeU4Quota";
    HANDLE s = CreateNamedPipeW(path, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT,
                                1, 32, 64, 100, nullptr);
    HANDLE c = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    check(s != INVALID_HANDLE_VALUE && c != INVALID_HANDLE_VALUE, "create asymmetric pipe");
    if (s == INVALID_HANDLE_VALUE || c == INVALID_HANDLE_VALUE)
        goto done;
    char data[128] = {42}, recvbuf[128];
    DWORD n = 0;
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED next = {.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    check(!WriteFile(s, data, sizeof(data), &n, &ov) && GetLastError() == ERROR_IO_PENDING &&
          !WriteFile(s, data, 8, &n, &next) && GetLastError() == ERROR_IO_PENDING,
          "queue two over-quota writes");
    check(ReadFile(c, recvbuf, 95, &n, nullptr) && n == 95 && WaitForSingleObject(ov.hEvent, 0) == WAIT_TIMEOUT,
          "one byte over quota still blocks");
    check(ReadFile(c, recvbuf, 1, &n, nullptr) && n == 1 && GetOverlappedResult(s, &ov, &n, FALSE) && n == 128 &&
          WaitForSingleObject(next.hEvent, 0) == WAIT_TIMEOUT,
          "only the buffered prefix completes, reporting original write length");
    check(ReadFile(c, recvbuf, 8, &n, nullptr) && n == 8 && GetOverlappedResult(s, &next, &n, FALSE) && n == 8 &&
          ReadFile(c, recvbuf, 32, &n, nullptr) && n == 32 && recvbuf[24] == 42,
          "next writer wakes in FIFO order without discarding unread data");
    check(!WriteFile(s, data, sizeof(data), &n, &ov) && GetLastError() == ERROR_IO_PENDING &&
          !WriteFile(s, data, 8, &n, &next) && GetLastError() == ERROR_IO_PENDING && CancelIoEx(s, &ov) &&
          GetOverlappedResult(s, &next, &n, FALSE) && n == 8 && ReadFile(c, recvbuf, 8, &n, nullptr) && n == 8,
          "cancelling the first writer releases quota to its successor");
    CloseHandle(next.hEvent);
    for (int i = 0; i < 3; i++) {
        ResetEvent(ov.hEvent);
        BOOL immediate = WriteFile(s, data, sizeof(data), &n, &ov);
        check(!immediate && GetLastError() == ERROR_IO_PENDING && WaitForSingleObject(ov.hEvent, 0) == WAIT_TIMEOUT,
              "over-quota write pending");
        if (i == 0) {
            check(ReadFile(c, recvbuf, sizeof(recvbuf), &n, nullptr) && n == sizeof(data) && recvbuf[0] == 42,
                  "drain exact data");
            check(WaitForSingleObject(ov.hEvent, 2000) == WAIT_OBJECT_0 && GetOverlappedResult(s, &ov, &n, FALSE) &&
                  n == sizeof(data), "draining releases writer");
        } else if (i == 1) {
            check(CancelIoEx(s, &ov) && WaitForSingleObject(ov.hEvent, 2000) == WAIT_OBJECT_0 &&
                  (NTSTATUS)ov.Internal == STATUS_CANCELLED, "cancel pending writer");
            check(PeekNamedPipe(c, nullptr, 0, nullptr, &n, nullptr) && n == 0, "cancel removes unread data");
        } else {
            CloseHandle(c);
            c = INVALID_HANDLE_VALUE;
            check(WaitForSingleObject(ov.hEvent, 2000) == WAIT_OBJECT_0 && (NTSTATUS)ov.Internal == (NTSTATUS)0xc000014b,
                  "peer close wakes writer with broken pipe");
        }
    }
    CloseHandle(ov.hEvent);
done:
    if (s != INVALID_HANDLE_VALUE)
        CloseHandle(s);
    if (c != INVALID_HANDLE_VALUE)
        CloseHandle(c);
}

typedef BOOL (WSAAPI *DISCONNECT)(SOCKET, LPOVERLAPPED, DWORD, DWORD);
static void sockets(void)
{
    WSADATA w;
    check(!WSAStartup(MAKEWORD(2, 2), &w), "Winsock startup");
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    DWORD value = 0, n = 0;
    GUID id = {0x7fda2e11, 0x8630, 0x436f, {0xa0, 0x31, 0xf5, 0x36, 0xa6, 0xee, 0xc1, 0x57}};
    check(WSAIoctl(s, SIO_IDEAL_SEND_BACKLOG_QUERY, nullptr, 0, &value, 4, &n, nullptr, nullptr) == SOCKET_ERROR &&
          WSAGetLastError() == WSAENOTCONN, "unconnected backlog");
    check(WSAIoctl(udp, SIO_TCP_INITIAL_RTO, &value, 4, nullptr, 0, &n, nullptr, nullptr) == SOCKET_ERROR &&
          WSAGetLastError() == WSAEOPNOTSUPP, "RTO is stream only");
    check(WSAIoctl(s, SIO_TCP_INITIAL_RTO, &value, 3, nullptr, 0, &n, nullptr, nullptr) == SOCKET_ERROR &&
          WSAGetLastError() == WSAEFAULT, "short RTO input");
    ULONG64 policy = ~(ULONG64)0;
    check(!WSAIoctl(s, SIO_QUERY_TRANSPORT_SETTING, &id, sizeof(id), &policy, 8, &n, nullptr, nullptr) &&
          n == 4 && policy == 0xffffffff00000000ull, "transport reply and guard");
    check(!WSAIoctl(s, SIO_SET_PRIORITY_HINT, nullptr, 0, &policy, 8, &n, nullptr, nullptr) && n == 8 && !policy,
          "default priority hint");
    DISCONNECT disc = nullptr;
    check(!WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id), &disc, sizeof(disc), &n, nullptr, nullptr)
          && disc, "resolve DisconnectEx");
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKADDR_IN addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(addr);
    if (disc && !bind(listener, (SOCKADDR *)&addr, len) && !listen(listener, 1) &&
        !getsockname(listener, (SOCKADDR *)&addr, &len) && !connect(s, (SOCKADDR *)&addr, len)) {
        SOCKET peer = accept(listener, nullptr, nullptr);
        check(!disc(s, nullptr, 4, 0) && WSAGetLastError() == WSAEINVAL && !disc(s, nullptr, 0, 1) &&
              WSAGetLastError() == WSAEINVAL, "bad DisconnectEx flags rejected before shutdown");
        check(!WSAIoctl(s, SIO_IDEAL_SEND_BACKLOG_QUERY, nullptr, 0, &value, 4, &n, nullptr, nullptr) && value == 65536 &&
              n == 4 && send(s, "z", 1, 0) == 1, "stream backlog and connection unchanged");
        HANDLE port = CreateIoCompletionPort((HANDLE)s, nullptr, 123, 1);
        OVERLAPPED ov = {}, *result = nullptr;
        ULONG_PTR key = 0;
        check(!disc(s, &ov, 0, 0) && WSAGetLastError() == WSA_IO_PENDING, "async disconnect returns pending");
        check(GetQueuedCompletionStatus(port, &n, &key, &result, 2000) && n == 0 && key == 123 && result == &ov,
              "socket completion identity");
        check(!GetQueuedCompletionStatus(port, &n, &key, &result, 0) && !result, "no duplicate completion");
        CloseHandle(port);
        closesocket(peer);
    } else {
        check(FALSE, "loopback setup");
    }
    closesocket(listener);
    closesocket(s);
    closesocket(udp);
    WSACleanup();
}

void mainCRTStartup(void)
{
    pipes();
    sockets();
    check(!failures, "U4 PIPE SOCKET REGRESSION PASS");
    ExitProcess(!!failures);
}
