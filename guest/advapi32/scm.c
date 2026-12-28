/*
 * the service control manager api: open, create, query, start and control services. on windows these are svcctl rpc
 * calls to services.exe; here they are the include/mime/scm.h messages over the \pipe\svcctl pipe that services.exe
 * serves.
 *
 * an SC_HANDLE is a block in this process naming the handle services.exe keeps for it. the blocks are listed, so a
 * bogus handle is detected without being touched.
 */
#define MIME_BUILD_ADVAPI32 1
#include "advapi32_private.h"
#include <mime/win32/winsvc.h>
#include <mime/scm.h>

ADVAPI BOOL WINAPI IsValidSecurityDescriptor(PSECURITY_DESCRIPTOR sd);
ADVAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                        PSECURITY_DESCRIPTOR *result, PULONG size);
ADVAPI DWORD WINAPI GetSecurityDescriptorLength(PSECURITY_DESCRIPTOR sd);
ADVAPI BOOL WINAPI GetSecurityDescriptorControl(PSECURITY_DESCRIPTOR sd, PSECURITY_DESCRIPTOR_CONTROL control,
                                                LPDWORD revision);

#define SVC_ACTIONS_MAX_ 16
#define SVC_NAME_MAX_ 256
#define THREAD_SET_CONTEXT_ 0x0010

#define SC_MAGIC 0x53434F42
#define SCK_MANAGER 1
#define SCK_SERVICE 2
#define SCK_LOCK 3
#define SCK_STATUS 4 /* the handle RegisterServiceCtrlHandler gives a service. */

#ifndef ERROR_INVALID_ADDRESS
#define ERROR_INVALID_ADDRESS 487L
#endif
#ifndef RPC_S_SERVER_UNAVAILABLE
#define RPC_S_SERVER_UNAVAILABLE 1722L
#endif

typedef struct SC_OBJECT {
    struct SC_OBJECT *Next;
    DWORD Magic;
    DWORD Kind;
    UINT64 Id;
    struct SC_OBJECT *Manager; /* the manager a lock belongs to. */
    WCHAR *Name;
} SC_OBJECT;

static SRWLOCK g_objects_lock = SRWLOCK_INIT;
static SC_OBJECT *g_objects;

static void object_publish(SC_OBJECT *o, DWORD kind, UINT64 id)
{
    o->Magic = SC_MAGIC;
    o->Kind = kind;
    o->Id = id;
    AcquireSRWLockExclusive(&g_objects_lock);
    o->Next = g_objects;
    g_objects = o;
    ReleaseSRWLockExclusive(&g_objects_lock);
}

static SC_OBJECT *object_new(DWORD kind, UINT64 id)
{
    SC_OBJECT *o = AdvAllocZero(sizeof(*o));
    if (o)
        object_publish(o, kind, id);
    return o;
}

/* the object of that kind behind the handle if this process made it, else NULL. */
static SC_OBJECT *object_find(SC_HANDLE h, DWORD kind)
{
    SC_OBJECT *found = nullptr;
    AcquireSRWLockShared(&g_objects_lock);
    for (SC_OBJECT *o = g_objects; o; o = o->Next) {
        if (o == (SC_OBJECT *)h) {
            found = o->Kind == kind ? o : nullptr;
            break;
        }
    }
    ReleaseSRWLockShared(&g_objects_lock);
    return found;
}

static SC_OBJECT *object_any(SC_HANDLE h)
{
    SC_OBJECT *found = nullptr;
    AcquireSRWLockShared(&g_objects_lock);
    for (SC_OBJECT *o = g_objects; o; o = o->Next) {
        if (o == (SC_OBJECT *)h) {
            found = o;
            break;
        }
    }
    ReleaseSRWLockShared(&g_objects_lock);
    return found;
}

static void object_free(SC_OBJECT *object)
{
    AcquireSRWLockExclusive(&g_objects_lock);
    for (SC_OBJECT **link = &g_objects; *link; link = &(*link)->Next) {
        if (*link == object) {
            *link = object->Next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_objects_lock);
    object->Magic = 0;
    if (object->Name)
        AdvFree(object->Name);
    AdvFree(object);
}

static WCHAR *object_copy_name(LPCWSTR name)
{
    SIZE_T bytes = (wcslen(name) + 1) * sizeof(WCHAR);
    WCHAR *copy = AdvAlloc(bytes);
    if (copy)
        memcpy(copy, name, bytes);
    return copy;
}

DWORD AdvScServiceHandleName(SC_HANDLE handle, WCHAR *name, DWORD name_chars)
{
    DWORD error = ERROR_INVALID_HANDLE;
    AcquireSRWLockShared(&g_objects_lock);
    for (SC_OBJECT *o = g_objects; o; o = o->Next) {
        if (o != (SC_OBJECT *)handle)
            continue;
        if (o->Kind == SCK_SERVICE && o->Name && o->Name[0]) {
            if (name && name_chars) {
                DWORD n = 0;
                while (n + 1 < name_chars && o->Name[n]) {
                    name[n] = o->Name[n];
                    n++;
                }
                name[n] = 0;
            }
            error = ERROR_SUCCESS;
        }
        break;
    }
    ReleaseSRWLockShared(&g_objects_lock);
    return error;
}

/* ------------------------------------------------------------------ connection */

#define POOL_SIZE 4
static SRWLOCK g_pool_lock = SRWLOCK_INIT;
static HANDLE g_pool[POOL_SIZE];
static volatile LONG g_ready;

static HANDLE connect_pipe(DWORD *error)
{
    for (int attempt = 0; attempt < 40; attempt++) {
        HANDLE h = CreateFileW(SCM_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE)
            return h;
        DWORD e = GetLastError();
        if (e == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(SCM_PIPE_NAME, 1000);
            continue;
        }
        *error = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? RPC_S_SERVER_UNAVAILABLE : e;
        return nullptr;
    }
    *error = RPC_S_SERVER_UNAVAILABLE;
    return nullptr;
}

/* an idle connection to the manager. */
static HANDLE take_connection(DWORD *error)
{
    HANDLE h = nullptr;
    AcquireSRWLockExclusive(&g_pool_lock);
    for (int i = 0; i < POOL_SIZE; i++) {
        if (g_pool[i]) {
            h = g_pool[i];
            g_pool[i] = nullptr;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_pool_lock);
    return h ? h : connect_pipe(error);
}

static void give_connection(HANDLE h)
{
    AcquireSRWLockExclusive(&g_pool_lock);
    for (int i = 0; i < POOL_SIZE; i++) {
        if (!g_pool[i]) {
            g_pool[i] = h;
            h = nullptr;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_pool_lock);
    if (h)
        CloseHandle(h);
}

static DWORD pipe_write(HANDLE h, const void *data, DWORD size)
{
    const BYTE *p = data;
    while (size) {
        DWORD done = 0;
        if (!WriteFile(h, p, size, &done, nullptr))
            return GetLastError();
        p += done;
        size -= done;
    }
    return ERROR_SUCCESS;
}

static DWORD pipe_read(HANDLE h, void *data, DWORD size)
{
    BYTE *p = data;
    while (size) {
        DWORD done = 0;
        if (!ReadFile(h, p, size, &done, nullptr))
            return GetLastError();
        if (!done)
            return ERROR_BROKEN_PIPE;
        p += done;
        size -= done;
    }
    return ERROR_SUCCESS;
}

typedef struct SC_REPLY {
    BYTE *Data;
    SCM_READER R;
    DWORD Error; /* the manager's answer. */
    BOOL Body;   /* the answer carries more than its header. */
    BYTE Inline[512];
} SC_REPLY;

static void reply_free(SC_REPLY *r)
{
    if (r->Data && r->Data != r->Inline)
        AdvFree(r->Data);
    r->Data = nullptr;
}

/* one request and its answer. a connection that broke while idle is replaced once. */
static DWORD transact(SCM_WRITER *w, SC_REPLY *reply)
{
    UINT32 size;
    UCHAR *message = ScmWriterFinish(w, &size);
    reply->Data = nullptr;
    reply->R = (SCM_READER){0};
    reply->Error = 0;
    reply->Body = FALSE;
    if (!message) {
        ScmWriterFree(w);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    DWORD error = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 2; attempt++) {
        HANDLE pipe = take_connection(&error);
        if (!pipe)
            break;
        error = pipe_write(pipe, message, size);
        BOOL create_sent = !error && ((const SCM_HEADER *)message)->Code == SCM_OP_CREATE_SERVICE;
        DWORD got = 0;
        while (!error && got < sizeof(SCM_HEADER)) {
            DWORD done = 0;
            if (!ReadFile(pipe, reply->Inline + got, (DWORD)sizeof(reply->Inline) - got, &done, nullptr) || !done) {
                error = GetLastError();
                if (!error)
                    error = ERROR_BROKEN_PIPE;
                break;
            }
            got += done;
        }
        SCM_HEADER header;
        if (!error) {
            memcpy(&header, reply->Inline, sizeof(header));
            if (header.Magic != SCM_MAGIC || header.Size < sizeof(header) || header.Size > SCM_MAX_MESSAGE)
                error = ERROR_INVALID_DATA;
        }
        if (!error) {
            BYTE *data;
            if (header.Size <= sizeof(reply->Inline)) {
                data = reply->Inline;
                if (got < header.Size)
                    error = pipe_read(pipe, data + got, header.Size - got);
            } else {
                data = AdvAlloc(header.Size);
                if (!data) {
                    error = ERROR_NOT_ENOUGH_MEMORY;
                } else {
                    memcpy(data, reply->Inline, got);
                    if (got < header.Size)
                        error = pipe_read(pipe, data + got, header.Size - got);
                    if (error)
                        AdvFree(data);
                }
            }
            if (!error) {
                reply->Data = data;
                reply->Error = header.Code;
                reply->Body = header.Size > sizeof(header);
                ScmReaderInit(&reply->R, data, header.Size);
            }
        }
        if (!error) {
            give_connection(pipe);
            break;
        }
        CloseHandle(pipe);
        /* A lost reply can follow a completed create. Replaying it could create a second request. */
        if (create_sent)
            break;
        /* a dropped connection is retried on a new one, other failures are final. */
        if (error != ERROR_BROKEN_PIPE && error != ERROR_PIPE_NOT_CONNECTED && error != ERROR_NO_DATA)
            break;
    }
    ScmWriterFree(w);
    if (error && error != ERROR_NOT_ENOUGH_MEMORY && error != RPC_S_SERVER_UNAVAILABLE)
        error = RPC_S_SERVER_UNAVAILABLE;
    return error;
}

/* the request's answer as a win32 error. */
static DWORD call(SCM_WRITER *w, SC_REPLY *reply)
{
    DWORD error = transact(w, reply);
    return error ? error : reply->Error;
}

static DWORD call_simple(SCM_WRITER *w)
{
    SC_REPLY reply;
    DWORD error = call(w, &reply);
    reply_free(&reply);
    return error;
}

/*
 * a process's first manager call waits for the event services.exe signals when its pipe is ready. a process that
 * starts before the manager creates the event itself: anyone may wait on it, the system owns it.
 */
#define SCM_READY_TIMEOUT_MS 180000

static HANDLE open_ready_event(DWORD *error)
{
    HANDLE event = OpenEventW(SYNCHRONIZE, FALSE, SCM_START_EVENT);
    if (event || GetLastError() != ERROR_FILE_NOT_FOUND) {
        *error = event ? ERROR_SUCCESS : GetLastError();
        return event;
    }

    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;0x100000;;;WD)(A;;GA;;;SY)", 1, &sd, nullptr)) {
        *error = GetLastError();
        return nullptr;
    }
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), sd, FALSE};
    event = CreateEventW(&attributes, TRUE, FALSE, SCM_START_EVENT);
    DWORD created = GetLastError();
    LocalFree(sd);
    if (event && created == ERROR_ALREADY_EXISTS) {
        CloseHandle(event);
        event = OpenEventW(SYNCHRONIZE, FALSE, SCM_START_EVENT);
        created = event ? ERROR_SUCCESS : GetLastError();
    }
    *error = event ? ERROR_SUCCESS : created;
    return event;
}

static DWORD scm_wait_until_ready(void)
{
    if (g_ready)
        return ERROR_SUCCESS;
    DWORD error;
    HANDLE event = open_ready_event(&error);
    if (!event)
        return error;
    DWORD waited = WaitForSingleObject(event, SCM_READY_TIMEOUT_MS);
    CloseHandle(event);
    if (waited == WAIT_TIMEOUT)
        return ERROR_TIMEOUT;
    if (waited != WAIT_OBJECT_0)
        return GetLastError();
    g_ready = 1;
    return ERROR_SUCCESS;
}

static BOOL fail(DWORD error)
{
    AdvSetError(error);
    return FALSE;
}

/* ------------------------------------------------------------------ the manager */

ADVAPI SC_HANDLE WINAPI OpenSCManagerW(LPCWSTR machine, LPCWSTR database, DWORD access)
{
    DWORD error = scm_wait_until_ready();
    if (error) {
        AdvSetError(error);
        return nullptr;
    }
    if (!AdvIsLocalSystem(machine)) {
        AdvSetError(RPC_S_SERVER_UNAVAILABLE);
        return nullptr;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_OPEN_MANAGER);
    ScmPutString(&w, database);
    ScmPutU32(&w, access);
    SC_REPLY reply;
    error = call(&w, &reply);
    SC_OBJECT *object = nullptr;
    if (!error) {
        UINT64 id = ScmGetU64(&reply.R);
        object = object_new(SCK_MANAGER, id);
        if (!object) {
            SCM_WRITER close;
            ScmWriterInit(&close, SCM_OP_CLOSE_HANDLE);
            ScmPutU64(&close, id);
            call_simple(&close);
            error = ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    reply_free(&reply);
    if (error)
        AdvSetError(error);
    return object;
}

ADVAPI SC_HANDLE WINAPI OpenSCManagerA(LPCSTR machine, LPCSTR database, DWORD access)
{
    PWSTR m = AdvAnsiToWide(machine), d = AdvAnsiToWide(database);
    SC_HANDLE h = (!machine || m) && (!database || d) ? OpenSCManagerW(m, d, access) : nullptr;
    AdvFree(m);
    AdvFree(d);
    return h;
}

ADVAPI BOOL WINAPI CloseServiceHandle(SC_HANDLE handle)
{
    SC_OBJECT *o = object_any(handle);
    if (!o)
        return fail(ERROR_INVALID_HANDLE);
    if (o->Kind == SCK_LOCK) {
        /* UnlockServiceDatabase releases a lock, and so does closing it. */
        SCM_WRITER w;
        ScmWriterInit(&w, SCM_OP_UNLOCK_DATABASE);
        call_simple(&w);
        object_free(o);
        return TRUE;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_CLOSE_HANDLE);
    ScmPutU64(&w, o->Id);
    DWORD error = call_simple(&w);
    object_free(o);
    return error && error != ERROR_INVALID_HANDLE ? fail(error) : TRUE;
}

/* ------------------------------------------------------------------ services */

ADVAPI SC_HANDLE WINAPI OpenServiceW(SC_HANDLE manager, LPCWSTR name, DWORD access)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m) {
        AdvSetError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    if (!name) {
        AdvSetError(ERROR_INVALID_ADDRESS);
        return nullptr;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_OPEN_SERVICE);
    ScmPutU64(&w, m->Id);
    ScmPutString(&w, name);
    ScmPutU32(&w, access);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    SC_OBJECT *object = nullptr;
    if (!error) {
        UINT64 id = ScmGetU64(&reply.R);
        object = object_new(SCK_SERVICE, id);
        if (object) {
            if (name[0])
                object->Name = object_copy_name(name);
        } else {
            SCM_WRITER close;
            ScmWriterInit(&close, SCM_OP_CLOSE_HANDLE);
            ScmPutU64(&close, id);
            call_simple(&close);
            error = ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    reply_free(&reply);
    if (error)
        AdvSetError(error);
    return object;
}

ADVAPI SC_HANDLE WINAPI OpenServiceA(SC_HANDLE manager, LPCSTR name, DWORD access)
{
    PWSTR n = AdvAnsiToWide(name);
    SC_HANDLE h = name && !n ? nullptr : OpenServiceW(manager, n, access);
    AdvFree(n);
    return h;
}

ADVAPI SC_HANDLE WINAPI CreateServiceW(SC_HANDLE manager, LPCWSTR name, LPCWSTR display, DWORD access, DWORD type,
                                       DWORD start, DWORD error_control, LPCWSTR path, LPCWSTR group, LPDWORD tag,
                                       LPCWSTR dependencies, LPCWSTR account, LPCWSTR password)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m) {
        AdvSetError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    if (!name) {
        AdvSetError(ERROR_INVALID_ADDRESS);
        return nullptr;
    }
    /* Reserve both allocations before the manager can change the service database. */
    SC_OBJECT *object = AdvAllocZero(sizeof(*object));
    if (!object || !(object->Name = object_copy_name(name))) {
        AdvFree(object);
        AdvSetError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_CREATE_SERVICE);
    ScmPutU64(&w, m->Id);
    ScmPutString(&w, object->Name);
    ScmPutString(&w, display);
    ScmPutU32(&w, access);
    ScmPutU32(&w, type);
    ScmPutU32(&w, start);
    ScmPutU32(&w, error_control);
    ScmPutString(&w, path);
    ScmPutString(&w, group);
    ScmPutU32(&w, tag != nullptr);
    DWORD chars = 0;
    if (dependencies) {
        /* names ending with an empty one; count the characters. */
        while (dependencies[chars])
            chars += (DWORD)wcslen(dependencies + chars) + 1;
        chars++;
    }
    ScmPutChars(&w, dependencies, chars);
    ScmPutString(&w, account);
    ScmPutString(&w, password);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    UINT64 id = 0;
    DWORD new_tag = 0;
    if (!error) {
        id = ScmGetU64(&reply.R);
        new_tag = ScmGetU32(&reply.R);
        if (reply.R.Failed || !id || reply.R.Position != reply.R.Size)
            error = ERROR_INVALID_DATA;
    }
    reply_free(&reply);
    if (error) {
        AdvFree(object->Name);
        AdvFree(object);
        AdvSetError(error);
        return nullptr;
    }
    object_publish(object, SCK_SERVICE, id);
    if (tag)
        *tag = new_tag;
    return object;
}

ADVAPI SC_HANDLE WINAPI CreateServiceA(SC_HANDLE manager, LPCSTR name, LPCSTR display, DWORD access, DWORD type,
                                       DWORD start, DWORD error_control, LPCSTR path, LPCSTR group, LPDWORD tag,
                                       LPCSTR dependencies, LPCSTR account, LPCSTR password)
{
    PWSTR n = AdvAnsiToWide(name), d = AdvAnsiToWide(display), p = AdvAnsiToWide(path), g = AdvAnsiToWide(group),
          a = AdvAnsiToWide(account), pw = AdvAnsiToWide(password), deps = nullptr;
    BOOL ok = (!name || n) && (!display || d) && (!path || p) && (!group || g) && (!account || a) && (!password || pw);
    if (ok && dependencies) {
        /* convert the list name by name, keeping its terminator. */
        DWORD total = 0;
        while (dependencies[total])
            total += (DWORD)strlen(dependencies + total) + 1;
        total++;
        deps = AdvAllocZero((total + 1) * sizeof(WCHAR));
        if (!deps) {
            ok = FALSE;
        } else {
            int out = 0;
            for (DWORD at = 0; dependencies[at];) {
                int len = (int)strlen(dependencies + at) + 1;
                out += MultiByteToWideChar(CP_ACP, 0, dependencies + at, len, deps + out, (int)total - out);
                at += (DWORD)len;
            }
        }
    }
    SC_HANDLE h = ok ? CreateServiceW(manager, n, d, access, type, start, error_control, p, g, tag, deps, a, pw) : nullptr;
    DWORD error = ok ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
    AdvFree(n);
    AdvFree(d);
    AdvFree(p);
    AdvFree(g);
    AdvFree(a);
    AdvFree(pw);
    AdvFree(deps);
    if (!h)
        AdvSetError(error);
    return h;
}

ADVAPI BOOL WINAPI DeleteService(SC_HANDLE service)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_DELETE_SERVICE);
    ScmPutU64(&w, s->Id);
    DWORD error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

static DWORD multi_chars(const WCHAR *m)
{
    DWORD chars = 0;
    if (!m)
        return 0;
    while (m[chars])
        chars += (DWORD)wcslen(m + chars) + 1;
    return chars + 1;
}

ADVAPI BOOL WINAPI ChangeServiceConfigW(SC_HANDLE service, DWORD type, DWORD start, DWORD error_control, LPCWSTR path,
                                        LPCWSTR group, LPDWORD tag, LPCWSTR dependencies, LPCWSTR account,
                                        LPCWSTR password, LPCWSTR display)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_CHANGE_CONFIG);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, type);
    ScmPutU32(&w, start);
    ScmPutU32(&w, error_control);
    ScmPutString(&w, path);
    ScmPutString(&w, group);
    ScmPutU32(&w, tag != nullptr);
    ScmPutChars(&w, dependencies, multi_chars(dependencies));
    ScmPutString(&w, account);
    ScmPutString(&w, password);
    ScmPutString(&w, display);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (!error && tag)
        *tag = ScmGetU32(&reply.R);
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI ChangeServiceConfigA(SC_HANDLE service, DWORD type, DWORD start, DWORD error_control, LPCSTR path,
                                        LPCSTR group, LPDWORD tag, LPCSTR dependencies, LPCSTR account,
                                        LPCSTR password, LPCSTR display)
{
    PWSTR p = AdvAnsiToWide(path), g = AdvAnsiToWide(group), a = AdvAnsiToWide(account), pw = AdvAnsiToWide(password),
          d = AdvAnsiToWide(display), deps = nullptr;
    BOOL ok = (!path || p) && (!group || g) && (!account || a) && (!password || pw) && (!display || d);
    if (ok && dependencies) {
        DWORD total = 0;
        while (dependencies[total])
            total += (DWORD)strlen(dependencies + total) + 1;
        total++;
        deps = AdvAllocZero((total + 1) * sizeof(WCHAR));
        if (!deps) {
            ok = FALSE;
        } else {
            int out = 0;
            for (DWORD at = 0; dependencies[at];) {
                int len = (int)strlen(dependencies + at) + 1;
                out += MultiByteToWideChar(CP_ACP, 0, dependencies + at, len, deps + out, (int)total - out);
                at += (DWORD)len;
            }
        }
    }
    BOOL result = ok && ChangeServiceConfigW(service, type, start, error_control, p, g, tag, deps, a, pw, d);
    AdvFree(p);
    AdvFree(g);
    AdvFree(a);
    AdvFree(pw);
    AdvFree(d);
    AdvFree(deps);
    return result;
}

/* ------------------------------------------------------------------ configuration */

ADVAPI BOOL WINAPI ChangeServiceConfig2W(SC_HANDLE service, DWORD level, LPVOID info)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    if (!info)
        return fail(ERROR_INVALID_PARAMETER);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_CHANGE_CONFIG2);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, level);
    switch (level) {
    case SERVICE_CONFIG_DESCRIPTION:
        ScmPutString(&w, ((SERVICE_DESCRIPTIONW *)info)->lpDescription);
        break;
    case SERVICE_CONFIG_FAILURE_ACTIONS: {
        SERVICE_FAILURE_ACTIONSW *a = info;
        if (a->cActions && !a->lpsaActions) {
            ScmWriterFree(&w);
            return fail(ERROR_INVALID_PARAMETER);
        }
        ScmPutU32(&w, a->dwResetPeriod);
        ScmPutU32(&w, 1);
        ScmPutString(&w, a->lpRebootMsg);
        ScmPutString(&w, a->lpCommand);
        ScmPutU32(&w, a->cActions);
        for (DWORD i = 0; i < a->cActions; i++) {
            ScmPutU32(&w, (UINT32)a->lpsaActions[i].Type);
            ScmPutU32(&w, a->lpsaActions[i].Delay);
        }
        break;
    }
    case SERVICE_CONFIG_DELAYED_AUTO_START_INFO:
        ScmPutU32(&w, ((SERVICE_DELAYED_AUTO_START_INFO *)info)->fDelayedAutostart != 0);
        break;
    case SERVICE_CONFIG_FAILURE_ACTIONS_FLAG:
        ScmPutU32(&w, ((SERVICE_FAILURE_ACTIONS_FLAG *)info)->fFailureActionsOnNonCrashFailures != 0);
        break;
    case SERVICE_CONFIG_SERVICE_SID_INFO:
        ScmPutU32(&w, ((SERVICE_SID_INFO *)info)->dwServiceSidType);
        break;
    case SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO: {
        const WCHAR *p = ((SERVICE_REQUIRED_PRIVILEGES_INFOW *)info)->pmszRequiredPrivileges;
        ScmPutChars(&w, p, multi_chars(p));
        break;
    }
    case SERVICE_CONFIG_PRESHUTDOWN_INFO:
        ScmPutU32(&w, ((SERVICE_PRESHUTDOWN_INFO *)info)->dwPreshutdownTimeout);
        break;
    case SERVICE_CONFIG_LAUNCH_PROTECTED:
        ScmPutU32(&w, ((SERVICE_LAUNCH_PROTECTED_INFO *)info)->dwLaunchProtected);
        break;
    default:
        break;
    }
    DWORD error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI ChangeServiceConfig2A(SC_HANDLE service, DWORD level, LPVOID info)
{
    if (!info)
        return fail(ERROR_INVALID_PARAMETER);
    BOOL result;
    switch (level) {
    case SERVICE_CONFIG_DESCRIPTION: {
        SERVICE_DESCRIPTIONA *a = info;
        PWSTR text = AdvAnsiToWide(a->lpDescription);
        SERVICE_DESCRIPTIONW w = {text};
        result = (!a->lpDescription || text) && ChangeServiceConfig2W(service, level, &w);
        AdvFree(text);
        return result;
    }
    case SERVICE_CONFIG_FAILURE_ACTIONS: {
        SERVICE_FAILURE_ACTIONSA *a = info;
        PWSTR reboot = AdvAnsiToWide(a->lpRebootMsg), command = AdvAnsiToWide(a->lpCommand);
        SERVICE_FAILURE_ACTIONSW w = {a->dwResetPeriod, reboot, command, a->cActions, a->lpsaActions};
        result = (!a->lpRebootMsg || reboot) && (!a->lpCommand || command) && ChangeServiceConfig2W(service, level, &w);
        AdvFree(reboot);
        AdvFree(command);
        return result;
    }
    case SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO: {
        SERVICE_REQUIRED_PRIVILEGES_INFOA *a = info;
        PWSTR list = nullptr;
        if (a->pmszRequiredPrivileges) {
            DWORD total = 0;
            while (a->pmszRequiredPrivileges[total])
                total += (DWORD)strlen(a->pmszRequiredPrivileges + total) + 1;
            total++;
            list = AdvAllocZero((total + 1) * sizeof(WCHAR));
            if (list) {
                int out = 0;
                for (DWORD at = 0; a->pmszRequiredPrivileges[at];) {
                    int len = (int)strlen(a->pmszRequiredPrivileges + at) + 1;
                    out += MultiByteToWideChar(CP_ACP, 0, a->pmszRequiredPrivileges + at, len, list + out, (int)total - out);
                    at += (DWORD)len;
                }
            }
        }
        SERVICE_REQUIRED_PRIVILEGES_INFOW w = {list};
        result = (!a->pmszRequiredPrivileges || list) && ChangeServiceConfig2W(service, level, &w);
        AdvFree(list);
        return result;
    }
    default:
        return ChangeServiceConfig2W(service, level, info);
    }
}

/* copies an answer string to *at inside the caller's buffer, already checked to fit. */
static WCHAR *place(BYTE **at, const WCHAR *chars, UINT32 count)
{
    WCHAR *p = (WCHAR *)*at;
    memcpy(p, chars, count * sizeof(WCHAR));
    p[count] = 0;
    *at += (count + 1) * sizeof(WCHAR);
    return p;
}

ADVAPI BOOL WINAPI QueryServiceConfigW(SC_HANDLE service, LPQUERY_SERVICE_CONFIGW config, DWORD size, LPDWORD needed)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_CONFIG);
    ScmPutU64(&w, s->Id);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        return fail(error);
    }
    SCM_READER *r = &reply.R;
    DWORD type = ScmGetU32(r), start = ScmGetU32(r), error_control = ScmGetU32(r);
    UINT32 path_n, group_n, deps_n, account_n, display_n;
    const WCHAR *path = ScmGetChars(r, &path_n);
    const WCHAR *group = ScmGetChars(r, &group_n);
    DWORD tag = ScmGetU32(r);
    const WCHAR *deps = ScmGetChars(r, &deps_n);
    const WCHAR *account = ScmGetChars(r, &account_n);
    const WCHAR *display = ScmGetChars(r, &display_n);
    if (r->Failed) {
        reply_free(&reply);
        return fail(ERROR_INVALID_DATA);
    }
    /* The wire list may already have terminators. Keep the separators between entries. */
    while (deps_n && !deps[deps_n - 1])
        deps_n--;
    ULONGLONG chars = (ULONGLONG)path_n + 1 + group_n + 1 + deps_n + 2 + display_n + 1;
    if (account)
        chars += (ULONGLONG)account_n + 1;
    ULONGLONG bytes = sizeof(QUERY_SERVICE_CONFIGW) + chars * sizeof(WCHAR);
    if (bytes > 0xFFFFFFFFu) {
        reply_free(&reply);
        return fail(ERROR_ARITHMETIC_OVERFLOW);
    }
    DWORD total = (DWORD)bytes;
    BOOL ok = TRUE;
    if (!config || size < total) {
        *needed = total;
        error = ERROR_INSUFFICIENT_BUFFER;
        ok = FALSE;
    } else {
        BYTE *at = (BYTE *)(config + 1);
        config->dwServiceType = type;
        config->dwStartType = start;
        config->dwErrorControl = error_control;
        config->lpBinaryPathName = place(&at, path, path_n);
        config->lpLoadOrderGroup = place(&at, group, group_n);
        config->dwTagId = tag;
        config->lpDependencies = (WCHAR *)at;
        if (deps_n)
            memcpy(at, deps, deps_n * sizeof(WCHAR));
        config->lpDependencies[deps_n] = 0;
        config->lpDependencies[deps_n + 1] = 0;
        at += (deps_n + 2) * sizeof(WCHAR);
        config->lpServiceStartName = account ? place(&at, account, account_n) : nullptr;
        config->lpDisplayName = place(&at, display, display_n);
        *needed = total;
    }
    reply_free(&reply);
    return ok ? TRUE : fail(error);
}

ADVAPI BOOL WINAPI QueryServiceConfigA(SC_HANDLE service, LPQUERY_SERVICE_CONFIGA config, DWORD size, LPDWORD needed)
{
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    /* convert the wide answer string by string into the buffer after the structure. */
    DWORD wide_size = 0;
    QUERY_SERVICE_CONFIGW *wide = nullptr;
    if (!QueryServiceConfigW(service, nullptr, 0, &wide_size)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
            return FALSE;
    }
    wide = AdvAlloc(wide_size);
    if (!wide)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    if (!QueryServiceConfigW(service, wide, wide_size, &wide_size)) {
        AdvFree(wide);
        return FALSE;
    }
    /* The packed W answer places the next string immediately after both dependency terminators. */
    const WCHAR *after_deps = wide->lpServiceStartName ? wide->lpServiceStartName : wide->lpDisplayName;
    int deps_chars = (int)(after_deps - wide->lpDependencies);
    const WCHAR *strings[] = {wide->lpBinaryPathName, wide->lpLoadOrderGroup, wide->lpServiceStartName,
                              wide->lpDisplayName, wide->lpDependencies};
    const int counts[] = {-1, -1, -1, -1, deps_chars};
    int lengths[RTL_NUMBER_OF(strings)];
    ULONGLONG total = sizeof(QUERY_SERVICE_CONFIGA);
    for (DWORD i = 0; i < RTL_NUMBER_OF(strings); i++) {
        if (!strings[i])
            continue;
        lengths[i] = WideCharToMultiByte(CP_ACP, 0, strings[i], counts[i], nullptr, 0, nullptr, nullptr);
        if (!lengths[i]) {
            DWORD error = GetLastError();
            AdvFree(wide);
            return fail(error);
        }
        total += lengths[i];
    }
    if (total > 0xFFFFFFFFu) {
        AdvFree(wide);
        return fail(ERROR_ARITHMETIC_OVERFLOW);
    }
    *needed = (DWORD)total;
    if (!config || size < total) {
        AdvFree(wide);
        return fail(ERROR_INSUFFICIENT_BUFFER);
    }
    BYTE *at = (BYTE *)(config + 1);
    config->dwServiceType = wide->dwServiceType;
    config->dwStartType = wide->dwStartType;
    config->dwErrorControl = wide->dwErrorControl;
    config->dwTagId = wide->dwTagId;
    LPSTR *targets[] = {&config->lpBinaryPathName, &config->lpLoadOrderGroup, &config->lpServiceStartName,
                        &config->lpDisplayName, &config->lpDependencies};
    for (DWORD i = 0; i < RTL_NUMBER_OF(strings); i++) {
        if (!strings[i]) {
            *targets[i] = nullptr;
            continue;
        }
        *targets[i] = (LPSTR)at;
        if (!WideCharToMultiByte(CP_ACP, 0, strings[i], counts[i], (LPSTR)at, lengths[i], nullptr, nullptr)) {
            DWORD error = GetLastError();
            AdvFree(wide);
            return fail(error);
        }
        at += lengths[i];
    }
    AdvFree(wide);
    return TRUE;
}

typedef struct SC_RPC_RAW_SERVICE_CONFIG_ {
    PWSTR lpDisplayName;
    PWSTR lpDescription;
    PWSTR lpImagePath;
} SC_RPC_RAW_SERVICE_CONFIG_;
typedef union SC_RPC_SERVICE_CONFIG_ {
    SC_RPC_RAW_SERVICE_CONFIG_ *pRawConfig;
    ULONGLONG *pWnfStateName;
} SC_RPC_SERVICE_CONFIG_;

static PWSTR scm_dup_wstr(const WCHAR *s, UINT32 chars)
{
    if (!s)
        return nullptr;
    PWSTR copy = LocalAlloc(LMEM_FIXED, (chars + 1) * sizeof(WCHAR));
    if (!copy)
        return nullptr;
    if (chars)
        memcpy(copy, s, chars * sizeof(WCHAR));
    copy[chars] = 0;
    return copy;
}

DWORD ScmQueryServiceConfig(PVOID handle, DWORD level, PVOID *config)
{
    if (!config)
        return ERROR_INVALID_PARAMETER;
    *config = nullptr;
    if (level < 1 || level > 4)
        return ERROR_INVALID_LEVEL;
    SC_OBJECT *o = object_any(handle);
    if (!o)
        return ERROR_INVALID_HANDLE;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_SERVICE_CONFIG);
    ScmPutU64(&w, o->Id);
    ScmPutU32(&w, level);
    ScmPutU32(&w, o->Kind);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        return error;
    }
    SCM_READER *r = &reply.R;
    SC_RPC_SERVICE_CONFIG_ *out = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*out));
    if (!out) {
        reply_free(&reply);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    if (level == 1) {
        UINT32 dn, dd, di;
        const WCHAR *display = ScmGetChars(r, &dn);
        const WCHAR *desc = ScmGetChars(r, &dd);
        const WCHAR *image = ScmGetChars(r, &di);
        if (r->Failed) {
            LocalFree(out);
            reply_free(&reply);
            return ERROR_INVALID_DATA;
        }
        SC_RPC_RAW_SERVICE_CONFIG_ *raw = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*raw));
        if (!raw) {
            LocalFree(out);
            reply_free(&reply);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        raw->lpDisplayName = scm_dup_wstr(display, dn);
        raw->lpDescription = scm_dup_wstr(desc, dd);
        raw->lpImagePath = scm_dup_wstr(image, di);
        if ((display && !raw->lpDisplayName) || (desc && !raw->lpDescription) || (image && !raw->lpImagePath)) {
            LocalFree(raw->lpDisplayName);
            LocalFree(raw->lpDescription);
            LocalFree(raw->lpImagePath);
            LocalFree(raw);
            LocalFree(out);
            reply_free(&reply);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        out->pRawConfig = raw;
    } else {
        UINT32 length = 0;
        const void *bytes = ScmGetBytes(r, &length);
        if (r->Failed || !bytes || length != sizeof(WNF_STATE_NAME)) {
            LocalFree(out);
            reply_free(&reply);
            return ERROR_INVALID_DATA;
        }
        ULONGLONG *wnf = LocalAlloc(LMEM_FIXED, sizeof(*wnf));
        if (!wnf) {
            LocalFree(out);
            reply_free(&reply);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        memcpy(wnf, bytes, sizeof(*wnf));
        out->pWnfStateName = wnf;
    }
    reply_free(&reply);
    *config = out;
    return ERROR_SUCCESS;
}


static DWORD scm_align_up(DWORD v, DWORD a)
{
  return (v + a - 1u) & ~(a - 1u);
}

ADVAPI BOOL WINAPI QueryServiceConfig2W(SC_HANDLE service, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_CONFIG2);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, level);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        return fail(error);
    }
    SCM_READER *r = &reply.R;
    DWORD total = 0;
    BOOL ok = TRUE;
    switch (level) {
    case SERVICE_CONFIG_DESCRIPTION: {
        UINT32 n;
        const WCHAR *text = ScmGetChars(r, &n);
        total = sizeof(SERVICE_DESCRIPTIONW) + (text ? (n + 1) * 2 : 0);
        if (!buffer || size < total) {
            error = ERROR_INSUFFICIENT_BUFFER;
            ok = FALSE;
        } else {
            SERVICE_DESCRIPTIONW *d = (SERVICE_DESCRIPTIONW *)buffer;
            BYTE *at = (BYTE *)(d + 1);
            d->lpDescription = text ? place(&at, text, n) : nullptr;
        }
        break;
    }
    case SERVICE_CONFIG_FAILURE_ACTIONS: {
        DWORD reset = ScmGetU32(r);
        UINT32 reboot_n, command_n;
        const WCHAR *reboot = ScmGetChars(r, &reboot_n);
        const WCHAR *command = ScmGetChars(r, &command_n);
        DWORD count = ScmGetU32(r);
        if (count > SVC_ACTIONS_MAX_) {
            error = ERROR_INVALID_DATA;
            ok = FALSE;
            break;
        }
        total = sizeof(SERVICE_FAILURE_ACTIONSW) + count * sizeof(SC_ACTION) + (reboot ? (reboot_n + 1) * 2 : 0) +
                (command ? (command_n + 1) * 2 : 0);
        if (!buffer || size < total) {
            error = ERROR_INSUFFICIENT_BUFFER;
            ok = FALSE;
            break;
        }
        SERVICE_FAILURE_ACTIONSW *a = (SERVICE_FAILURE_ACTIONSW *)buffer;
        SC_ACTION *list = (SC_ACTION *)(a + 1);
        BYTE *at = (BYTE *)(list + count);
        for (DWORD i = 0; i < count; i++) {
            list[i].Type = (SC_ACTION_TYPE)ScmGetU32(r);
            list[i].Delay = ScmGetU32(r);
        }
        a->dwResetPeriod = reset;
        a->cActions = count;
        a->lpsaActions = count ? list : nullptr;
        a->lpRebootMsg = reboot ? place(&at, reboot, reboot_n) : nullptr;
        a->lpCommand = command ? place(&at, command, command_n) : nullptr;
        break;
    }
    case SERVICE_CONFIG_DELAYED_AUTO_START_INFO:
    case SERVICE_CONFIG_FAILURE_ACTIONS_FLAG:
    case SERVICE_CONFIG_SERVICE_SID_INFO:
    case SERVICE_CONFIG_PRESHUTDOWN_INFO:
    case SERVICE_CONFIG_LAUNCH_PROTECTED:
        total = sizeof(DWORD);
        if (!buffer || size < total) {
            error = ERROR_INSUFFICIENT_BUFFER;
            ok = FALSE;
        } else {
            *(DWORD *)buffer = ScmGetU32(r);
        }
        break;
    case SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO: {
        UINT32 n;
        const WCHAR *list = ScmGetChars(r, &n);
        total = sizeof(SERVICE_REQUIRED_PRIVILEGES_INFOW) + (list ? n * 2 : 0);
        if (!buffer || size < total) {
            error = ERROR_INSUFFICIENT_BUFFER;
            ok = FALSE;
        } else {
            SERVICE_REQUIRED_PRIVILEGES_INFOW *p = (SERVICE_REQUIRED_PRIVILEGES_INFOW *)buffer;
            if (list) {
                p->pmszRequiredPrivileges = (WCHAR *)(p + 1);
                memcpy(p + 1, list, n * sizeof(WCHAR));
            } else {
                p->pmszRequiredPrivileges = nullptr;
            }
        }
        break;
    }
    case SERVICE_CONFIG_TRIGGER_INFO: {
      SCM_READER probe = *r;
      DWORD count = ScmGetU32(&probe);
      if (probe.Failed || count > 64) {
        error = ERROR_INVALID_DATA;
        ok = FALSE;
        break;
      }
      DWORD need = (DWORD)sizeof(SERVICE_TRIGGER_INFO);
      if (count) {
        need = scm_align_up(need, (DWORD)sizeof(void *));
        need += count * (DWORD)sizeof(SERVICE_TRIGGER);
        for (DWORD i = 0; i < count && !probe.Failed; i++) {
          (void)ScmGetU32(&probe);
          (void)ScmGetU32(&probe);
          UINT32 glen = 0;
          const void *g = ScmGetBytes(&probe, &glen);
          if (!g || glen != sizeof(GUID)) {
            probe.Failed = TRUE;
            break;
          }
          need = scm_align_up(need, 8);
          need += (DWORD)sizeof(GUID);
          DWORD items = ScmGetU32(&probe);
          if (items > 64) {
            probe.Failed = TRUE;
            break;
          }
          if (items) {
            need = scm_align_up(need, (DWORD)sizeof(void *));
            need += items * (DWORD)sizeof(SERVICE_TRIGGER_SPECIFIC_DATA_ITEM);
            for (DWORD j = 0; j < items && !probe.Failed; j++) {
              (void)ScmGetU32(&probe);
              UINT32 dlen = 0;
              (void)ScmGetBytes(&probe, &dlen);
              if (dlen > 1024) {
                probe.Failed = TRUE;
                break;
              }
              if (dlen) {
                need = scm_align_up(need, 8);
                need += dlen;
              }
            }
          }
        }
      }
      if (probe.Failed) {
        error = ERROR_INVALID_DATA;
        ok = FALSE;
        break;
      }
      total = need;
      if (!buffer || size < total) {
        error = ERROR_INSUFFICIENT_BUFFER;
        ok = FALSE;
        break;
      }
      memset(buffer, 0, total);
      SERVICE_TRIGGER_INFO *ti = (SERVICE_TRIGGER_INFO *)buffer;
      (void)ScmGetU32(r);
      ti->cTriggers = count;
      if (count) {
        DWORD off = scm_align_up((DWORD)sizeof(SERVICE_TRIGGER_INFO),
                                 (DWORD)sizeof(void *));
        SERVICE_TRIGGER *trigs = (SERVICE_TRIGGER *)(buffer + off);
        ti->pTriggers = trigs;
        off += count * (DWORD)sizeof(SERVICE_TRIGGER);
        for (DWORD i = 0; i < count; i++) {
          trigs[i].dwTriggerType = ScmGetU32(r);
          trigs[i].dwAction = ScmGetU32(r);
          UINT32 glen = 0;
          const void *g = ScmGetBytes(r, &glen);
          off = scm_align_up(off, 8);
          GUID *gp = (GUID *)(buffer + off);
          memcpy(gp, g, sizeof(GUID));
          trigs[i].pTriggerSubtype = gp;
          off += (DWORD)sizeof(GUID);
          DWORD items = ScmGetU32(r);
          trigs[i].cDataItems = items;
          if (items) {
            off = scm_align_up(off, (DWORD)sizeof(void *));
            SERVICE_TRIGGER_SPECIFIC_DATA_ITEM *arr =
              (SERVICE_TRIGGER_SPECIFIC_DATA_ITEM *)(buffer + off);
            trigs[i].pDataItems = arr;
            off += items * (DWORD)sizeof(SERVICE_TRIGGER_SPECIFIC_DATA_ITEM);
            for (DWORD j = 0; j < items; j++) {
              arr[j].dwDataType = ScmGetU32(r);
              UINT32 dlen = 0;
              const void *d = ScmGetBytes(r, &dlen);
              arr[j].cbData = dlen;
              if (dlen) {
                off = scm_align_up(off, 8);
                memcpy(buffer + off, d, dlen);
                arr[j].pData = buffer + off;
                off += dlen;
              }
            }
          }
        }
      }
      break;
    }
    case SERVICE_CONFIG_PREFERRED_NODE: {
      DWORD node = ScmGetU32(r);
      total = 4;
      if (!buffer || size < total) {
        error = ERROR_INSUFFICIENT_BUFFER;
        ok = FALSE;
      }
      else {
        memset(buffer, 0, total);
        *(USHORT *)buffer = (USHORT)node;
      }
      break;
    }
    default:
        error = ERROR_INVALID_LEVEL;
        ok = FALSE;
        break;
    }
    if (r->Failed && ok) {
        error = ERROR_INVALID_DATA;
        ok = FALSE;
    }
    if (ok || error == ERROR_INSUFFICIENT_BUFFER)
        *needed = total;
    reply_free(&reply);
    return ok ? TRUE : fail(error);
}

ADVAPI BOOL WINAPI QueryServiceConfig2A(SC_HANDLE service, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed)
{
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    if (level != SERVICE_CONFIG_DESCRIPTION && level != SERVICE_CONFIG_FAILURE_ACTIONS &&
        level != SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO)
        return QueryServiceConfig2W(service, level, buffer, size, needed);
    DWORD wide_size = 0;
    if (!QueryServiceConfig2W(service, level, nullptr, 0, &wide_size) && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    BYTE *wide = AdvAlloc(wide_size);
    if (!wide)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    if (!QueryServiceConfig2W(service, level, wide, wide_size, &wide_size)) {
        AdvFree(wide);
        return FALSE;
    }
    DWORD total, extra = 0;
    const WCHAR *a = nullptr, *b = nullptr, *c = nullptr;
    DWORD list_chars = 0;
    if (level == SERVICE_CONFIG_DESCRIPTION) {
        a = ((SERVICE_DESCRIPTIONW *)wide)->lpDescription;
        total = sizeof(SERVICE_DESCRIPTIONA);
    } else if (level == SERVICE_CONFIG_FAILURE_ACTIONS) {
        SERVICE_FAILURE_ACTIONSW *f = (SERVICE_FAILURE_ACTIONSW *)wide;
        a = f->lpRebootMsg;
        b = f->lpCommand;
        total = sizeof(SERVICE_FAILURE_ACTIONSA) + f->cActions * sizeof(SC_ACTION);
    } else {
        c = ((SERVICE_REQUIRED_PRIVILEGES_INFOW *)wide)->pmszRequiredPrivileges;
        total = sizeof(SERVICE_REQUIRED_PRIVILEGES_INFOA);
        if (c)
            while (c[list_chars])
                list_chars += (DWORD)wcslen(c + list_chars) + 1;
    }
    DWORD an = a ? (DWORD)WideCharToMultiByte(CP_ACP, 0, a, -1, nullptr, 0, nullptr, nullptr) : 0;
    DWORD bn = b ? (DWORD)WideCharToMultiByte(CP_ACP, 0, b, -1, nullptr, 0, nullptr, nullptr) : 0;
    DWORD cn = c ? (DWORD)WideCharToMultiByte(CP_ACP, 0, c, (int)list_chars + 1, nullptr, 0, nullptr, nullptr) : 0;
    (void)extra;
    total += an + bn + cn;
    *needed = total;
    if (!buffer || size < total) {
        AdvFree(wide);
        return fail(ERROR_INSUFFICIENT_BUFFER);
    }
    if (level == SERVICE_CONFIG_DESCRIPTION) {
        SERVICE_DESCRIPTIONA *d = (SERVICE_DESCRIPTIONA *)buffer;
        BYTE *at = (BYTE *)(d + 1);
        d->lpDescription = a ? (LPSTR)at : nullptr;
        if (a)
            WideCharToMultiByte(CP_ACP, 0, a, -1, (LPSTR)at, (int)an, nullptr, nullptr);
    } else if (level == SERVICE_CONFIG_FAILURE_ACTIONS) {
        SERVICE_FAILURE_ACTIONSW *f = (SERVICE_FAILURE_ACTIONSW *)wide;
        SERVICE_FAILURE_ACTIONSA *d = (SERVICE_FAILURE_ACTIONSA *)buffer;
        SC_ACTION *list = (SC_ACTION *)(d + 1);
        BYTE *at = (BYTE *)(list + f->cActions);
        for (DWORD i = 0; i < f->cActions; i++)
            list[i] = f->lpsaActions[i];
        d->dwResetPeriod = f->dwResetPeriod;
        d->cActions = f->cActions;
        d->lpsaActions = f->cActions ? list : nullptr;
        d->lpRebootMsg = a ? (LPSTR)at : nullptr;
        if (a) {
            WideCharToMultiByte(CP_ACP, 0, a, -1, (LPSTR)at, (int)an, nullptr, nullptr);
            at += an;
        }
        d->lpCommand = b ? (LPSTR)at : nullptr;
        if (b)
            WideCharToMultiByte(CP_ACP, 0, b, -1, (LPSTR)at, (int)bn, nullptr, nullptr);
    } else {
        SERVICE_REQUIRED_PRIVILEGES_INFOA *d = (SERVICE_REQUIRED_PRIVILEGES_INFOA *)buffer;
        BYTE *at = (BYTE *)(d + 1);
        d->pmszRequiredPrivileges = c ? (LPSTR)at : nullptr;
        if (c)
            WideCharToMultiByte(CP_ACP, 0, c, (int)list_chars + 1, (LPSTR)at, (int)cn, nullptr, nullptr);
    }
    AdvFree(wide);
    return TRUE;
}

/* ------------------------------------------------------------------ status */

static BOOL query_status(SC_HANDLE service, SERVICE_STATUS_PROCESS *out)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_STATUS);
    ScmPutU64(&w, s->Id);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (!error) {
        DWORD *f = (DWORD *)out;
        for (int i = 0; i < 9; i++)
            f[i] = ScmGetU32(&reply.R);
        if (reply.R.Failed)
            error = ERROR_INVALID_DATA;
    }
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI QueryServiceStatus(SC_HANDLE service, LPSERVICE_STATUS status)
{
    if (!status)
        return fail(object_find(service, SCK_SERVICE) ? ERROR_INVALID_ADDRESS : ERROR_INVALID_HANDLE);
    SERVICE_STATUS_PROCESS p;
    if (!query_status(service, &p))
        return FALSE;
    memcpy(status, &p, sizeof(*status));
    return TRUE;
}

ADVAPI BOOL WINAPI QueryServiceStatusEx(
  SC_HANDLE service, SC_STATUS_TYPE level, LPBYTE buffer, DWORD size,
  LPDWORD needed)
{
  if (!object_find(service, SCK_SERVICE))
    return fail(ERROR_INVALID_HANDLE);
  if (level != SC_STATUS_PROCESS_INFO)
    return fail(ERROR_INVALID_LEVEL);
  if (!needed)
    return fail(ERROR_INVALID_ADDRESS);
  if (size < sizeof(SERVICE_STATUS_PROCESS)) {
    *needed = sizeof(SERVICE_STATUS_PROCESS);
    return fail(ERROR_INSUFFICIENT_BUFFER);
  }
  if (!buffer)
    return fail(ERROR_INVALID_ADDRESS);
  SERVICE_STATUS_PROCESS p;
  if (!query_status(service, &p))
    return FALSE;
  memcpy(buffer, &p, sizeof(p));
  *needed = sizeof(p);
  return TRUE;
}

/* ------------------------------------------------------------------ enumerations */

typedef struct ENUM_ITEM {
    const WCHAR *Name, *Display;
    UINT32 NameChars, DisplayChars;
    DWORD Status[9];
} ENUM_ITEM;

/*
 * lists services for both call families: structures first with their strings behind, as many as fit, then
 * ERROR_MORE_DATA and the bytes the rest needs.
 */
static BOOL enum_fill(ENUM_ITEM *items, DWORD count, BOOL process, BYTE *buffer, DWORD size, LPDWORD needed,
                      LPDWORD returned, LPDWORD resume, DWORD start_index)
{
    DWORD item_size = process ? sizeof(ENUM_SERVICE_STATUS_PROCESSW) : sizeof(ENUM_SERVICE_STATUSW);
    DWORD used = 0, fit = 0, remaining = 0;
    for (DWORD i = 0; i < count; i++) {
        DWORD bytes = item_size + (items[i].NameChars + 1) * 2 + (items[i].DisplayChars + 1) * 2;
        remaining += bytes;
        if (buffer && used + bytes <= size && fit == i) {
            used += bytes;
            fit++;
        }
    }
    if (fit) {
        BYTE *strings = buffer + (SIZE_T)fit * item_size;
        for (DWORD i = 0; i < fit; i++) {
            BYTE *entry = buffer + (SIZE_T)i * item_size;
            WCHAR *name = place(&strings, items[i].Name, items[i].NameChars);
            WCHAR *display = place(&strings, items[i].Display, items[i].DisplayChars);
            if (process) {
                ENUM_SERVICE_STATUS_PROCESSW *e = (ENUM_SERVICE_STATUS_PROCESSW *)entry;
                e->lpServiceName = name;
                e->lpDisplayName = display;
                memcpy(&e->ServiceStatusProcess, items[i].Status, sizeof(SERVICE_STATUS_PROCESS));
            } else {
                ENUM_SERVICE_STATUSW *e = (ENUM_SERVICE_STATUSW *)entry;
                e->lpServiceName = name;
                e->lpDisplayName = display;
                memcpy(&e->ServiceStatus, items[i].Status, sizeof(SERVICE_STATUS));
            }
        }
    }
    *returned = fit;
    if (fit == count) {
        *needed = 0;
        if (resume)
            *resume = 0;
        return TRUE;
    }
    DWORD rest = 0;
    for (DWORD i = fit; i < count; i++)
        rest += item_size + (items[i].NameChars + 1) * 2 + (items[i].DisplayChars + 1) * 2;
    (void)remaining;
    *needed = rest;
    if (resume)
        *resume = start_index + fit;
    return fail(ERROR_MORE_DATA);
}

static BOOL enum_services(SC_HANDLE manager, BOOL process, DWORD type, DWORD state, BYTE *buffer, DWORD size, LPDWORD needed,
                          LPDWORD returned, LPDWORD resume, LPCWSTR group)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m)
        return fail(ERROR_INVALID_HANDLE);
    if (!needed || !returned)
        return fail(ERROR_INVALID_ADDRESS);
    DWORD first = resume ? *resume : 0;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_ENUM_SERVICES);
    ScmPutU64(&w, m->Id);
    ScmPutU32(&w, type);
    ScmPutU32(&w, state);
    ScmPutU32(&w, first);
    ScmPutString(&w, group);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        *returned = 0;
        return fail(error);
    }
    SCM_READER *r = &reply.R;
    DWORD count = ScmGetU32(r);
    ENUM_ITEM *items = count && count < 100000 ? AdvAllocZero(count * sizeof(*items)) : nullptr;
    if (count && !items) {
        reply_free(&reply);
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    for (DWORD i = 0; i < count && !r->Failed; i++) {
        items[i].Name = ScmGetChars(r, &items[i].NameChars);
        items[i].Display = ScmGetChars(r, &items[i].DisplayChars);
        for (int k = 0; k < 9; k++)
            items[i].Status[k] = ScmGetU32(r);
    }
    BOOL ok;
    if (r->Failed) {
        ok = fail(ERROR_INVALID_DATA);
    } else {
        ok = enum_fill(items, count, process, buffer, size, needed, returned, resume, first);
    }
    AdvFree(items);
    reply_free(&reply);
    return ok;
}

ADVAPI BOOL WINAPI EnumServicesStatusExW(SC_HANDLE manager, SC_ENUM_TYPE level, DWORD type, DWORD state, LPBYTE services,
                                         DWORD size, LPDWORD needed, LPDWORD returned, LPDWORD resume, LPCWSTR group)
{
    if (level != SC_ENUM_PROCESS_INFO)
        return fail(ERROR_INVALID_LEVEL);
    return enum_services(manager, TRUE, type, state, services, size, needed, returned, resume, group);
}

ADVAPI BOOL WINAPI EnumServicesStatusW(SC_HANDLE manager, DWORD type, DWORD state, LPENUM_SERVICE_STATUSW services,
                                       DWORD size, LPDWORD needed, LPDWORD returned, LPDWORD resume)
{
    return enum_services(manager, FALSE, type, state, (BYTE *)services, size, needed, returned, resume, nullptr);
}

ADVAPI BOOL WINAPI EnumServiceGroupW(
  SC_HANDLE manager, DWORD type, DWORD state, LPBYTE services, DWORD size,
  LPDWORD needed, LPDWORD returned, LPDWORD resume, LPCWSTR group)
{
  return enum_services(
    manager, FALSE, type, state, services, size, needed, returned, resume,
    group);
}

ADVAPI DWORD WINAPI I_ScGetCurrentGroupStateW(
  SC_HANDLE manager, LPWSTR group_name, LPDWORD state)
{
  if (!state) {
    return ERROR_INVALID_PARAMETER;
  }
  SC_OBJECT *m = object_find(manager, SCK_MANAGER);
  if (!m) {
    return ERROR_INVALID_HANDLE;
  }
  if (!group_name || !*group_name) {
    return ERROR_INVALID_PARAMETER;
  }
  *state = 1;
  return ERROR_SUCCESS;
}

/* the A forms list the same services and convert what they put in the buffer. */
static BOOL enum_ansi(SC_HANDLE manager, BOOL process, DWORD type, DWORD state, BYTE *buffer, DWORD size, LPDWORD needed,
                      LPDWORD returned, LPDWORD resume, LPCSTR group)
{
    PWSTR wide_group = AdvAnsiToWide(group);
    if (group && !wide_group)
        return FALSE;
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m) {
        AdvFree(wide_group);
        return fail(ERROR_INVALID_HANDLE);
    }
    if (!needed || !returned) {
        AdvFree(wide_group);
        return fail(ERROR_INVALID_ADDRESS);
    }
    DWORD first = resume ? *resume : 0;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_ENUM_SERVICES);
    ScmPutU64(&w, m->Id);
    ScmPutU32(&w, type);
    ScmPutU32(&w, state);
    ScmPutU32(&w, first);
    ScmPutString(&w, wide_group);
    AdvFree(wide_group);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        *returned = 0;
        return fail(error);
    }
    SCM_READER *r = &reply.R;
    DWORD count = ScmGetU32(r);
    ENUM_ITEM *items = count && count < 100000 ? AdvAllocZero(count * sizeof(*items)) : nullptr;
    if (count && !items) {
        reply_free(&reply);
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    for (DWORD i = 0; i < count && !r->Failed; i++) {
        items[i].Name = ScmGetChars(r, &items[i].NameChars);
        items[i].Display = ScmGetChars(r, &items[i].DisplayChars);
        for (int k = 0; k < 9; k++)
            items[i].Status[k] = ScmGetU32(r);
    }
    BOOL ok = TRUE;
    if (r->Failed) {
        ok = fail(ERROR_INVALID_DATA);
    } else {
        DWORD item_size = process ? sizeof(ENUM_SERVICE_STATUS_PROCESSA) : sizeof(ENUM_SERVICE_STATUSA);
        DWORD used = 0, fit = 0, rest = 0;
        DWORD *name_bytes = AdvAllocZero((count + 1) * sizeof(DWORD) * 2);
        for (DWORD i = 0; i < count && name_bytes; i++) {
            name_bytes[2 * i] = (DWORD)WideCharToMultiByte(CP_ACP, 0, items[i].Name, (int)items[i].NameChars, nullptr, 0, nullptr, nullptr) + 1;
            name_bytes[2 * i + 1] = (DWORD)WideCharToMultiByte(CP_ACP, 0, items[i].Display, (int)items[i].DisplayChars, nullptr, 0, nullptr, nullptr) + 1;
            DWORD bytes = item_size + name_bytes[2 * i] + name_bytes[2 * i + 1];
            if (buffer && used + bytes <= size && fit == i) {
                used += bytes;
                fit++;
            } else {
                rest += bytes;
            }
        }
        if (!name_bytes) {
            ok = fail(ERROR_NOT_ENOUGH_MEMORY);
        } else {
            BYTE *strings = buffer + (SIZE_T)fit * item_size;
            for (DWORD i = 0; i < fit; i++) {
                BYTE *entry = buffer + (SIZE_T)i * item_size;
                LPSTR name = (LPSTR)strings;
                WideCharToMultiByte(CP_ACP, 0, items[i].Name, (int)items[i].NameChars, name, (int)name_bytes[2 * i], nullptr, nullptr);
                name[name_bytes[2 * i] - 1] = 0;
                strings += name_bytes[2 * i];
                LPSTR display = (LPSTR)strings;
                WideCharToMultiByte(CP_ACP, 0, items[i].Display, (int)items[i].DisplayChars, display, (int)name_bytes[2 * i + 1], nullptr, nullptr);
                display[name_bytes[2 * i + 1] - 1] = 0;
                strings += name_bytes[2 * i + 1];
                if (process) {
                    ENUM_SERVICE_STATUS_PROCESSA *e = (ENUM_SERVICE_STATUS_PROCESSA *)entry;
                    e->lpServiceName = name;
                    e->lpDisplayName = display;
                    memcpy(&e->ServiceStatusProcess, items[i].Status, sizeof(SERVICE_STATUS_PROCESS));
                } else {
                    ENUM_SERVICE_STATUSA *e = (ENUM_SERVICE_STATUSA *)entry;
                    e->lpServiceName = name;
                    e->lpDisplayName = display;
                    memcpy(&e->ServiceStatus, items[i].Status, sizeof(SERVICE_STATUS));
                }
            }
            *returned = fit;
            if (fit == count) {
                *needed = 0;
                if (resume)
                    *resume = 0;
            } else {
                *needed = rest;
                if (resume)
                    *resume = first + fit;
                ok = fail(ERROR_MORE_DATA);
            }
        }
        AdvFree(name_bytes);
    }
    AdvFree(items);
    reply_free(&reply);
    return ok;
}

ADVAPI BOOL WINAPI EnumServicesStatusExA(SC_HANDLE manager, SC_ENUM_TYPE level, DWORD type, DWORD state, LPBYTE services,
                                         DWORD size, LPDWORD needed, LPDWORD returned, LPDWORD resume, LPCSTR group)
{
    if (level != SC_ENUM_PROCESS_INFO)
        return fail(ERROR_INVALID_LEVEL);
    return enum_ansi(manager, TRUE, type, state, services, size, needed, returned, resume, group);
}

ADVAPI BOOL WINAPI EnumServicesStatusA(SC_HANDLE manager, DWORD type, DWORD state, LPENUM_SERVICE_STATUSA services,
                                       DWORD size, LPDWORD needed, LPDWORD returned, LPDWORD resume)
{
    return enum_ansi(manager, FALSE, type, state, (BYTE *)services, size, needed, returned, resume, nullptr);
}

ADVAPI BOOL WINAPI EnumDependentServicesW(SC_HANDLE service, DWORD state, LPENUM_SERVICE_STATUSW services, DWORD size,
                                          LPDWORD needed, LPDWORD returned)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    if (!needed || !returned)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_ENUM_DEPENDENTS);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, state);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (error) {
        reply_free(&reply);
        *returned = 0;
        return fail(error);
    }
    SCM_READER *r = &reply.R;
    DWORD count = ScmGetU32(r);
    ENUM_ITEM *items = count && count < 100000 ? AdvAllocZero(count * sizeof(*items)) : nullptr;
    if (count && !items) {
        reply_free(&reply);
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    for (DWORD i = 0; i < count && !r->Failed; i++) {
        items[i].Name = ScmGetChars(r, &items[i].NameChars);
        items[i].Display = ScmGetChars(r, &items[i].DisplayChars);
        for (int k = 0; k < 9; k++)
            items[i].Status[k] = ScmGetU32(r);
    }
    BOOL ok;
    if (r->Failed) {
        ok = fail(ERROR_INVALID_DATA);
    } else {
        /* all or none: the order is the stop order, which a partial list would break. */
        DWORD total = 0;
        for (DWORD i = 0; i < count; i++)
            total += sizeof(ENUM_SERVICE_STATUSW) + (items[i].NameChars + 1) * 2 + (items[i].DisplayChars + 1) * 2;
        if (!services || size < total) {
            *needed = total;
            *returned = 0;
            ok = fail(ERROR_MORE_DATA);
        } else {
            ok = enum_fill(items, count, FALSE, (BYTE *)services, size, needed, returned, nullptr, 0);
        }
    }
    AdvFree(items);
    reply_free(&reply);
    return ok;
}

ADVAPI BOOL WINAPI EnumDependentServicesA(SC_HANDLE service, DWORD state, LPENUM_SERVICE_STATUSA services, DWORD size,
                                          LPDWORD needed, LPDWORD returned)
{
    /* the wide list is converted in place through its own buffer. */
    DWORD wide_size = 0, count = 0;
    if (!needed || !returned)
        return fail(ERROR_INVALID_ADDRESS);
    if (EnumDependentServicesW(service, state, nullptr, 0, &wide_size, &count) || GetLastError() != ERROR_MORE_DATA) {
        if (GetLastError() == ERROR_INVALID_HANDLE || GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_INVALID_ADDRESS)
            return FALSE;
        /* no dependents. */
        *needed = 0;
        *returned = 0;
        return TRUE;
    }
    ENUM_SERVICE_STATUSW *wide = AdvAlloc(wide_size);
    if (!wide)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    if (!EnumDependentServicesW(service, state, wide, wide_size, &wide_size, &count)) {
        AdvFree(wide);
        return FALSE;
    }
    DWORD total = 0;
    for (DWORD i = 0; i < count; i++)
        total += sizeof(ENUM_SERVICE_STATUSA) +
                 (DWORD)WideCharToMultiByte(CP_ACP, 0, wide[i].lpServiceName, -1, nullptr, 0, nullptr, nullptr) +
                 (DWORD)WideCharToMultiByte(CP_ACP, 0, wide[i].lpDisplayName, -1, nullptr, 0, nullptr, nullptr);
    if (!services || size < total) {
        *needed = total;
        *returned = 0;
        AdvFree(wide);
        return fail(ERROR_MORE_DATA);
    }
    BYTE *strings = (BYTE *)services + (SIZE_T)count * sizeof(ENUM_SERVICE_STATUSA);
    for (DWORD i = 0; i < count; i++) {
        int n = WideCharToMultiByte(CP_ACP, 0, wide[i].lpServiceName, -1, (LPSTR)strings, 4096, nullptr, nullptr);
        services[i].lpServiceName = (LPSTR)strings;
        strings += n;
        n = WideCharToMultiByte(CP_ACP, 0, wide[i].lpDisplayName, -1, (LPSTR)strings, 4096, nullptr, nullptr);
        services[i].lpDisplayName = (LPSTR)strings;
        strings += n;
        services[i].ServiceStatus = wide[i].ServiceStatus;
    }
    *needed = 0;
    *returned = count;
    AdvFree(wide);
    return TRUE;
}

/* ------------------------------------------------------------------ starting and controlling */

ADVAPI BOOL WINAPI StartServiceW(SC_HANDLE service, DWORD count, LPCWSTR *arguments)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    if (count && !arguments)
        return fail(ERROR_INVALID_PARAMETER);
    for (DWORD i = 0; i < count; i++)
        if (!arguments[i])
            return fail(ERROR_INVALID_PARAMETER);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_START_SERVICE);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, count);
    for (DWORD i = 0; i < count; i++)
        ScmPutString(&w, arguments[i]);
    DWORD error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI StartServiceA(SC_HANDLE service, DWORD count, LPCSTR *arguments)
{
    if (count && !arguments)
        return fail(object_find(service, SCK_SERVICE) ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
    PWSTR *wide = count ? AdvAllocZero(count * sizeof(PWSTR)) : nullptr;
    if (count && !wide)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = TRUE;
    for (DWORD i = 0; i < count && ok; i++) {
        if (!arguments[i]) {
            ok = fail(ERROR_INVALID_PARAMETER);
            break;
        }
        wide[i] = AdvAnsiToWide(arguments[i]);
        ok = wide[i] != nullptr;
    }
    BOOL result = ok && StartServiceW(service, count, (LPCWSTR *)wide);
    for (DWORD i = 0; i < count; i++)
        AdvFree(wide[i]);
    AdvFree(wide);
    return result;
}

static BOOL control(SC_HANDLE service, DWORD control_code, DWORD level, DWORD reason, SERVICE_STATUS_PROCESS *out)
{
    SC_OBJECT *s = object_find(service, SCK_SERVICE);
    if (!s)
        return fail(ERROR_INVALID_HANDLE);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_CONTROL_SERVICE);
    ScmPutU64(&w, s->Id);
    ScmPutU32(&w, control_code);
    ScmPutU32(&w, level);
    if (level)
        ScmPutU32(&w, reason);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (reply.Data && reply.Body && out) {
        DWORD *f = (DWORD *)out;
        for (int i = 0; i < 9; i++)
            f[i] = ScmGetU32(&reply.R);
    }
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI ControlService(SC_HANDLE service, DWORD code, LPSERVICE_STATUS status)
{
    if (!status)
        return fail(object_find(service, SCK_SERVICE) ? ERROR_INVALID_ADDRESS : ERROR_INVALID_HANDLE);
    SERVICE_STATUS_PROCESS p;
    memset(&p, 0, sizeof(p));
    BOOL ok = control(service, code, 0, 0, &p);
    memcpy(status, &p, sizeof(*status));
    return ok;
}

typedef struct SERVICE_CONTROL_STATUS_REASON_PARAMSW {
    DWORD dwReason;
    LPWSTR pszComment;
    SERVICE_STATUS_PROCESS ServiceStatus;
} SERVICE_CONTROL_STATUS_REASON_PARAMSW;

typedef struct SERVICE_CONTROL_STATUS_REASON_PARAMSA {
    DWORD dwReason;
    LPSTR pszComment;
    SERVICE_STATUS_PROCESS ServiceStatus;
} SERVICE_CONTROL_STATUS_REASON_PARAMSA;

ADVAPI BOOL WINAPI ControlServiceExW(SC_HANDLE service, DWORD code, DWORD level, PVOID info)
{
    if (level != 1)
        return fail(ERROR_INVALID_LEVEL);
    if (!info)
        return fail(ERROR_INVALID_PARAMETER);
    SERVICE_CONTROL_STATUS_REASON_PARAMSW *p = info;
    return control(service, code, level, p->dwReason, &p->ServiceStatus);
}

ADVAPI BOOL WINAPI ControlServiceExA(SC_HANDLE service, DWORD code, DWORD level, PVOID info)
{
    if (level != 1)
        return fail(ERROR_INVALID_LEVEL);
    if (!info)
        return fail(ERROR_INVALID_PARAMETER);
    SERVICE_CONTROL_STATUS_REASON_PARAMSA *p = info;
    return control(service, code, level, p->dwReason, &p->ServiceStatus);
}

/* ------------------------------------------------------------------ security */

ADVAPI BOOL WINAPI QueryServiceObjectSecurity(SC_HANDLE handle, DWORD information, PSECURITY_DESCRIPTOR sd, DWORD size,
                                              LPDWORD needed)
{
    SC_OBJECT *o = object_any(handle);
    if (!o || (o->Kind != SCK_SERVICE && o->Kind != SCK_MANAGER))
        return fail(ERROR_INVALID_HANDLE);
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_SECURITY);
    ScmPutU64(&w, o->Id);
    ScmPutU32(&w, information);
    ScmPutU32(&w, sd ? size : 0);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (!error) {
        DWORD n = ScmGetU32(&reply.R);
        UINT32 length;
        const void *bytes = ScmGetBytes(&reply.R, &length);
        if (reply.R.Failed || !bytes || length > size) {
            error = ERROR_INSUFFICIENT_BUFFER;
        } else {
            memcpy(sd, bytes, length);
            *needed = n;
        }
    } else if (error == ERROR_INSUFFICIENT_BUFFER && reply.Body) {
        *needed = ScmGetU32(&reply.R);
    }
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI SetServiceObjectSecurity(SC_HANDLE handle, DWORD information, PSECURITY_DESCRIPTOR sd)
{
    SC_OBJECT *o = object_any(handle);
    if (!o || (o->Kind != SCK_SERVICE && o->Kind != SCK_MANAGER))
        return fail(ERROR_INVALID_HANDLE);
    if (!sd)
        return fail(ERROR_INVALID_ADDRESS);
    if (!IsValidSecurityDescriptor(sd))
        return FALSE;
    /* the manager takes a self relative descriptor. */
    DWORD length = GetSecurityDescriptorLength(sd);
    PSECURITY_DESCRIPTOR relative = AdvAlloc(length + 64);
    if (!relative)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    DWORD relative_length = length + 64;
    SECURITY_DESCRIPTOR_CONTROL control_bits = 0;
    DWORD revision;
    GetSecurityDescriptorControl(sd, &control_bits, &revision);
    if (control_bits & 0x8000) {
        memcpy(relative, sd, length);
        relative_length = length;
    } else if (!MakeSelfRelativeSD(sd, relative, &relative_length)) {
        AdvFree(relative);
        return FALSE;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_SET_SECURITY);
    ScmPutU64(&w, o->Id);
    ScmPutU32(&w, information);
    ScmPutBytes(&w, relative, relative_length);
    AdvFree(relative);
    DWORD error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

/* ------------------------------------------------------------------ database lock */

ADVAPI SC_LOCK WINAPI LockServiceDatabase(SC_HANDLE manager)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m) {
        AdvSetError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_LOCK_DATABASE);
    ScmPutU64(&w, m->Id);
    DWORD error = call_simple(&w);
    if (error) {
        AdvSetError(error);
        return nullptr;
    }
    SC_OBJECT *lock = object_new(SCK_LOCK, 0);
    if (!lock) {
        AdvSetError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    lock->Manager = m;
    return lock;
}

ADVAPI BOOL WINAPI UnlockServiceDatabase(SC_LOCK lock)
{
    SC_OBJECT *l = object_find(lock, SCK_LOCK);
    if (!l)
        return fail(ERROR_INVALID_SERVICE_LOCK);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_UNLOCK_DATABASE);
    DWORD error = call_simple(&w);
    object_free(l);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI QueryServiceLockStatusW(SC_HANDLE manager, LPQUERY_SERVICE_LOCK_STATUSW status, DWORD size, LPDWORD needed)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m)
        return fail(ERROR_INVALID_HANDLE);
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_QUERY_LOCK_STATUS);
    ScmPutU64(&w, m->Id);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (!error) {
        DWORD locked = ScmGetU32(&reply.R);
        UINT32 n;
        const WCHAR *owner = ScmGetChars(&reply.R, &n);
        DWORD duration = ScmGetU32(&reply.R);
        DWORD total = sizeof(QUERY_SERVICE_LOCK_STATUSW) + (n + 1) * 2;
        *needed = total;
        if (!status || size < total) {
            error = ERROR_INSUFFICIENT_BUFFER;
        } else {
            BYTE *at = (BYTE *)(status + 1);
            status->fIsLocked = locked;
            status->lpLockOwner = place(&at, owner ? owner : L"", owner ? n : 0);
            status->dwLockDuration = duration;
        }
    }
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI QueryServiceLockStatusA(SC_HANDLE manager, LPQUERY_SERVICE_LOCK_STATUSA status, DWORD size, LPDWORD needed)
{
    if (!needed)
        return fail(ERROR_INVALID_ADDRESS);
    BYTE wide[sizeof(QUERY_SERVICE_LOCK_STATUSW) + 1024];
    DWORD wide_needed;
    if (!QueryServiceLockStatusW(manager, (LPQUERY_SERVICE_LOCK_STATUSW)wide, sizeof(wide), &wide_needed))
        return FALSE;
    QUERY_SERVICE_LOCK_STATUSW *w = (QUERY_SERVICE_LOCK_STATUSW *)wide;
    DWORD owner = (DWORD)WideCharToMultiByte(CP_ACP, 0, w->lpLockOwner, -1, nullptr, 0, nullptr, nullptr);
    DWORD total = sizeof(QUERY_SERVICE_LOCK_STATUSA) + owner;
    *needed = total;
    if (!status || size < total)
        return fail(ERROR_INSUFFICIENT_BUFFER);
    status->fIsLocked = w->fIsLocked;
    status->lpLockOwner = (LPSTR)(status + 1);
    WideCharToMultiByte(CP_ACP, 0, w->lpLockOwner, -1, status->lpLockOwner, (int)owner, nullptr, nullptr);
    status->dwLockDuration = w->dwLockDuration;
    return TRUE;
}

/* ------------------------------------------------------------------ names */

static BOOL names(SC_HANDLE manager, DWORD op, LPCWSTR in, LPWSTR out, LPDWORD size)
{
    SC_OBJECT *m = object_find(manager, SCK_MANAGER);
    if (!m)
        return fail(ERROR_INVALID_HANDLE);
    if (!size || !in)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, op);
    ScmPutU64(&w, m->Id);
    ScmPutString(&w, in);
    SC_REPLY reply;
    DWORD error = call(&w, &reply);
    if (!error) {
        UINT32 n;
        const WCHAR *name = ScmGetChars(&reply.R, &n);
        if (reply.R.Failed || !name) {
            error = ERROR_INVALID_DATA;
        } else if (!out || *size < n + 1) {
            /* the size counts characters, without the terminator when the buffer is too small. */
            *size = n;
            error = ERROR_INSUFFICIENT_BUFFER;
        } else {
            memcpy(out, name, n * sizeof(WCHAR));
            out[n] = 0;
            *size = n;
        }
    }
    reply_free(&reply);
    return error ? fail(error) : TRUE;
}

ADVAPI BOOL WINAPI GetServiceDisplayNameW(SC_HANDLE manager, LPCWSTR name, LPWSTR display, LPDWORD size)
{
    return names(manager, SCM_OP_GET_DISPLAY_NAME, name, display, size);
}

ADVAPI BOOL WINAPI GetServiceKeyNameW(SC_HANDLE manager, LPCWSTR display, LPWSTR name, LPDWORD size)
{
    return names(manager, SCM_OP_GET_KEY_NAME, display, name, size);
}

static BOOL names_ansi(SC_HANDLE manager, DWORD op, LPCSTR in, LPSTR out, LPDWORD size)
{
    if (!size || !in)
        return fail(ERROR_INVALID_ADDRESS);
    PWSTR wide_in = AdvAnsiToWide(in);
    if (!wide_in)
        return FALSE;
    WCHAR wide[SVC_NAME_MAX_ + 2];
    DWORD n = RTL_NUMBER_OF(wide);
    BOOL ok = names(manager, op, wide_in, wide, &n);
    AdvFree(wide_in);
    if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    if (!ok) {
        *size = n;
        return FALSE;
    }
    int bytes = WideCharToMultiByte(CP_ACP, 0, wide, (int)n, nullptr, 0, nullptr, nullptr);
    if (!out || (int)*size < bytes + 1) {
        *size = (DWORD)bytes;
        return fail(ERROR_INSUFFICIENT_BUFFER);
    }
    WideCharToMultiByte(CP_ACP, 0, wide, (int)n, out, bytes, nullptr, nullptr);
    out[bytes] = 0;
    *size = (DWORD)bytes;
    return TRUE;
}

ADVAPI BOOL WINAPI GetServiceDisplayNameA(SC_HANDLE manager, LPCSTR name, LPSTR display, LPDWORD size)
{
    return names_ansi(manager, SCM_OP_GET_DISPLAY_NAME, name, display, size);
}

ADVAPI BOOL WINAPI GetServiceKeyNameA(SC_HANDLE manager, LPCSTR display, LPSTR name, LPDWORD size)
{
    return names_ansi(manager, SCM_OP_GET_KEY_NAME, display, name, size);
}

ADVAPI BOOL WINAPI NotifyBootConfigStatus(BOOL acceptable)
{
    DWORD error = scm_wait_until_ready();
    if (error)
        return fail(error);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_BOOT_CONFIG_STATUS);
    ScmPutU32(&w, acceptable != FALSE);
    error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

/* ------------------------------------------------------------------ notifications */

typedef struct NOTIFY_REG {
    struct NOTIFY_REG *Next;
    UINT64 Block;
    PSERVICE_NOTIFYW Notify;
    DWORD Version;
    HANDLE Thread;
} NOTIFY_REG;

static SRWLOCK g_notify_lock = SRWLOCK_INIT;
static NOTIFY_REG *g_notifies;
static HANDLE g_notify_pipe;
static UINT64 g_notify_block = 1;

static void WINAPI notify_apc(ULONG_PTR parameter)
{
    PSERVICE_NOTIFYW n = (PSERVICE_NOTIFYW)parameter;
    if (n->pfnNotifyCallback)
        n->pfnNotifyCallback(n);
}

/* reads the completions the manager writes and delivers each in the thread that asked. */
static DWORD WINAPI notify_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        SCM_HEADER header;
        if (pipe_read(g_notify_pipe, &header, sizeof(header)))
            break;
        if (header.Magic != SCM_MAGIC || header.Size < sizeof(header) || header.Size > SCM_MAX_MESSAGE)
            break;
        BYTE *data = AdvAlloc(header.Size);
        if (!data)
            break;
        memcpy(data, &header, sizeof(header));
        if (header.Size > sizeof(header) && pipe_read(g_notify_pipe, data + sizeof(header), header.Size - (DWORD)sizeof(header))) {
            AdvFree(data);
            break;
        }
        SCM_READER r;
        ScmReaderInit(&r, data, header.Size);
        UINT64 block = ScmGetU64(&r);
        DWORD status = ScmGetU32(&r), triggered = ScmGetU32(&r);
        DWORD process[9];
        for (int i = 0; i < 9; i++)
            process[i] = ScmGetU32(&r);
        UINT32 names_chars;
        const WCHAR *names = ScmGetChars(&r, &names_chars);
        NOTIFY_REG *reg = nullptr;
        AcquireSRWLockExclusive(&g_notify_lock);
        for (NOTIFY_REG **link = &g_notifies; *link; link = &(*link)->Next) {
            if ((*link)->Block == block) {
                reg = *link;
                *link = reg->Next;
                break;
            }
        }
        ReleaseSRWLockExclusive(&g_notify_lock);
        if (reg && !r.Failed) {
            PSERVICE_NOTIFYW n = reg->Notify;
            n->dwNotificationStatus = status;
            memcpy(&n->ServiceStatus, process, sizeof(process));
            if (reg->Version >= 2) {
                n->dwNotificationTriggered = triggered;
                n->pszServiceNames = nullptr;
                if (names && names_chars) {
                    WCHAR *copy = LocalAlloc(0, names_chars * sizeof(WCHAR));
                    if (copy) {
                        memcpy(copy, names, names_chars * sizeof(WCHAR));
                        n->pszServiceNames = copy;
                    }
                }
            }
            QueueUserAPC(notify_apc, reg->Thread, (ULONG_PTR)n);
        }
        if (reg) {
            CloseHandle(reg->Thread);
            AdvFree(reg);
        }
        AdvFree(data);
    }
    return 0;
}

static DWORD start_notifications(void)
{
    if (g_notify_pipe)
        return ERROR_SUCCESS;
    DWORD error = ERROR_SUCCESS;
    HANDLE pipe = connect_pipe(&error);
    if (!pipe)
        return error;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_NOTIFY_ATTACH);
    UINT32 size;
    UCHAR *message = ScmWriterFinish(&w, &size);
    SCM_HEADER header = {};
    error = message ? pipe_write(pipe, message, size) : ERROR_NOT_ENOUGH_MEMORY;
    ScmWriterFree(&w);
    if (!error)
        error = pipe_read(pipe, &header, sizeof(header));
    if (!error && (header.Magic != SCM_MAGIC || header.Code))
        error = header.Code ? header.Code : ERROR_INVALID_DATA;
    if (error) {
        CloseHandle(pipe);
        return error;
    }
    AcquireSRWLockExclusive(&g_notify_lock);
    if (g_notify_pipe) {
        ReleaseSRWLockExclusive(&g_notify_lock);
        CloseHandle(pipe);
        return ERROR_SUCCESS;
    }
    g_notify_pipe = pipe;
    ReleaseSRWLockExclusive(&g_notify_lock);
    HANDLE thread = CreateThread(nullptr, 0, notify_thread, nullptr, 0, nullptr);
    if (thread)
        CloseHandle(thread);
    return thread ? ERROR_SUCCESS : GetLastError();
}

#define NOTIFY_STATE_BITS 0x27F
#define NOTIFY_OBJECT_BITS 0x180
#define NOTIFY_KNOWN_BITS 0x3FF

/* registration checks; every failure is an invalid parameter, reported before anything is registered. */
static DWORD notify_check(SC_HANDLE handle, DWORD mask, const SERVICE_NOTIFYW *notify)
{
    SC_OBJECT *object = handle ? object_any(handle) : nullptr;
    if (!object || (object->Kind != SCK_SERVICE && object->Kind != SCK_MANAGER))
        return ERROR_INVALID_PARAMETER;
    if (!(mask & NOTIFY_KNOWN_BITS))
        return ERROR_INVALID_PARAMETER;
    if ((mask & NOTIFY_STATE_BITS) && (mask & NOTIFY_OBJECT_BITS))
        return ERROR_INVALID_PARAMETER;
    if (!notify || (notify->dwVersion != SERVICE_NOTIFY_STATUS_CHANGE_1 &&
                    notify->dwVersion != SERVICE_NOTIFY_STATUS_CHANGE_2))
        return ERROR_INVALID_PARAMETER;
    if (notify->dwVersion == SERVICE_NOTIFY_STATUS_CHANGE_1 && (mask & NOTIFY_OBJECT_BITS))
        return ERROR_INVALID_PARAMETER;
    if (!notify->pfnNotifyCallback)
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

/* asks the manager to complete the block when services change. the callback runs in this thread as an APC. */
static DWORD notify_change(SC_HANDLE handle, DWORD mask, PSERVICE_NOTIFYW notify)
{
    DWORD error = notify_check(handle, mask, notify);
    if (error)
        return error;
    SC_OBJECT *object = object_any(handle);
    error = scm_wait_until_ready();
    if (!error)
        error = start_notifications();
    if (error)
        return error;

    NOTIFY_REG *reg = AdvAllocZero(sizeof(*reg));
    if (!reg)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &reg->Thread,
                         THREAD_SET_CONTEXT_, FALSE, 0)) {
        error = GetLastError();
        AdvFree(reg);
        return error;
    }
    reg->Notify = notify;
    reg->Version = notify->dwVersion;
    AcquireSRWLockExclusive(&g_notify_lock);
    reg->Block = g_notify_block++;
    reg->Next = g_notifies;
    g_notifies = reg;
    ReleaseSRWLockExclusive(&g_notify_lock);

    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_NOTIFY_STATUS_CHANGE);
    ScmPutU64(&w, object->Id);
    ScmPutU64(&w, reg->Block);
    ScmPutU32(&w, mask);
    ScmPutU32(&w, notify->dwVersion);
    error = call_simple(&w);
    if (!error)
        return ERROR_SUCCESS;

    /* a refused registration never completes: remove it from the list unless it already did. */
    AcquireSRWLockExclusive(&g_notify_lock);
    BOOL listed = FALSE;
    for (NOTIFY_REG **link = &g_notifies; *link; link = &(*link)->Next) {
        if (*link == reg) {
            *link = reg->Next;
            listed = TRUE;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_notify_lock);
    if (listed) {
        CloseHandle(reg->Thread);
        AdvFree(reg);
    }
    return error;
}

ADVAPI DWORD WINAPI NotifyServiceStatusChangeW(SC_HANDLE service, DWORD mask, PSERVICE_NOTIFYW notify)
{
    return notify_change(service, mask, notify);
}

ADVAPI DWORD WINAPI NotifyServiceStatusChangeA(SC_HANDLE service, DWORD mask, PSERVICE_NOTIFYA notify)
{
    /* version 2 notification names are wide in this layout, as on windows. */
    return notify_change(service, mask, (PSERVICE_NOTIFYW)notify);
}

ADVAPI DWORD WINAPI WaitServiceState(SC_HANDLE service, DWORD notify_mask, DWORD timeout, HANDLE cancel_event)
{
    (void)cancel_event;
    /* waiting for a notification amounts to polling the state. */
    ULONGLONG deadline = GetTickCount64() + timeout;
    for (;;) {
        SERVICE_STATUS_PROCESS p;
        if (!query_status(service, &p))
            return GetLastError();
        DWORD bit = p.dwCurrentState >= 1 && p.dwCurrentState <= 7 ? 1u << (p.dwCurrentState - 1) : 0;
        if (notify_mask & bit)
            return ERROR_SUCCESS;
        if (timeout != INFINITE && GetTickCount64() >= deadline)
            return WAIT_TIMEOUT;
        Sleep(10);
    }
}

/* ------------------------------------------------------------------ service side */

typedef struct DISPATCH_ENTRY {
    WCHAR *Name;  /* the table's name. */
    WCHAR *Alias; /* the name the manager knows the service by, when different. */
    LPSERVICE_MAIN_FUNCTIONW MainW;
    LPSERVICE_MAIN_FUNCTIONA MainA;
    LPHANDLER_FUNCTION Handler;
    LPHANDLER_FUNCTION_EX HandlerEx;
    PVOID Context;
    SC_OBJECT *Status; /* the handle the service reports with, set once started. */
    BOOL Started;
    DWORD StartReason; /* why the manager started it. */
} DISPATCH_ENTRY;

static DISPATCH_ENTRY *g_entries;
static DWORD g_entry_count;
static BOOL g_ansi_table;
static volatile LONG g_dispatcher_started;
static SRWLOCK g_entries_lock = SRWLOCK_INIT;

static void free_entries(void)
{
    AcquireSRWLockExclusive(&g_entries_lock);
    for (DWORD i = 0; i < g_entry_count; i++) {
        AdvFree(g_entries[i].Name);
        AdvFree(g_entries[i].Alias);
    }
    AdvFree(g_entries);
    g_entries = nullptr;
    g_entry_count = 0;
    ReleaseSRWLockExclusive(&g_entries_lock);
}

/* finds a service entry by its table name or the name the manager gave it. */
static DISPATCH_ENTRY *find_entry(const WCHAR *name)
{
    for (DWORD i = 0; i < g_entry_count; i++)
        if (!_wcsicmp(g_entries[i].Name, name) || (g_entries[i].Alias && !_wcsicmp(g_entries[i].Alias, name)))
            return &g_entries[i];
    return nullptr;
}

typedef struct START_PARAMS {
    DISPATCH_ENTRY *Entry;
    DWORD Count;
    WCHAR **Wide;
    CHAR **Narrow;
} START_PARAMS;

static DWORD WINAPI service_main_thread(LPVOID context)
{
    START_PARAMS *p = context;
    if (p->Entry->MainA && g_ansi_table)
        p->Entry->MainA(p->Count, p->Narrow);
    else if (p->Entry->MainW)
        p->Entry->MainW(p->Count, p->Wide);
    for (DWORD i = 0; i < p->Count; i++) {
        AdvFree(p->Wide ? p->Wide[i] : nullptr);
        AdvFree(p->Narrow ? p->Narrow[i] : nullptr);
    }
    AdvFree(p->Wide);
    AdvFree(p->Narrow);
    AdvFree(p);
    return 0;
}

/* the process registers as a service and the pipe becomes the line the manager's controls arrive on. */
static HANDLE open_channel(DWORD *error)
{
    HANDLE pipe = connect_pipe(error);
    if (!pipe)
        return nullptr;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_OPEN_CHANNEL);
    ScmPutU32(&w, GetCurrentProcessId());
    UINT32 size;
    UCHAR *message = ScmWriterFinish(&w, &size);
    SCM_HEADER header = {};
    *error = message ? pipe_write(pipe, message, size) : ERROR_NOT_ENOUGH_MEMORY;
    ScmWriterFree(&w);
    if (!*error)
        *error = pipe_read(pipe, &header, sizeof(header));
    if (!*error && header.Magic != SCM_MAGIC)
        *error = ERROR_INVALID_DATA;
    if (!*error && header.Code)
        *error = header.Code;
    if (*error) {
        CloseHandle(pipe);
        return nullptr;
    }
    return pipe;
}

static DWORD answer(HANDLE pipe, DWORD code)
{
    SCM_HEADER h = {SCM_MAGIC, sizeof(h), code, 0};
    return pipe_write(pipe, &h, sizeof(h));
}

/* ------------------------------------------------------------------ manager controls */

/* a control as the manager wrote it on the channel; the block owns copies of the pieces. */
typedef struct CONTROL_MESSAGE {
    DWORD Control;
    WCHAR *Name;
    DWORD EventType;
    BYTE *EventData; /* NULL when there is none. */
    UINT64 StatusId;
    DWORD ArgumentCount;
    WCHAR **Arguments;
} CONTROL_MESSAGE;

static void control_release(CONTROL_MESSAGE *c)
{
    for (DWORD i = 0; i < c->ArgumentCount; i++)
        AdvFree(c->Arguments ? c->Arguments[i] : nullptr);
    AdvFree(c->Arguments);
    AdvFree(c->EventData);
    AdvFree(c->Name);
    memset(c, 0, sizeof(*c));
}

static WCHAR *copy_chars(const WCHAR *chars, UINT32 count)
{
    WCHAR *copy = AdvAlloc((count + 1) * sizeof(WCHAR));
    if (copy) {
        memcpy(copy, chars, count * sizeof(WCHAR));
        copy[count] = 0;
    }
    return copy;
}

static BOOL control_parse(const void *message, UINT32 size, CONTROL_MESSAGE *c)
{
    memset(c, 0, sizeof(*c));
    SCM_READER r;
    ScmReaderInit(&r, message, size);
    c->Control = ((const SCM_HEADER *)message)->Code;
    UINT32 chars, data_size;
    const WCHAR *name = ScmGetChars(&r, &chars);
    c->Name = copy_chars(name ? name : L"", name ? chars : 0);
    c->EventType = ScmGetU32(&r);
    const void *data = ScmGetBytes(&r, &data_size);
    if (data_size) {
        c->EventData = AdvAlloc(data_size);
        if (c->EventData)
            memcpy(c->EventData, data, data_size);
    }
    c->StatusId = ScmGetU64(&r);
    DWORD count = ScmGetU32(&r);
    if (r.Failed || !c->Name || (data_size && !c->EventData) || count > 4096) {
        control_release(c);
        return FALSE;
    }
    c->Arguments = count ? AdvAllocZero(count * sizeof(WCHAR *)) : nullptr;
    if (count && !c->Arguments) {
        control_release(c);
        return FALSE;
    }
    c->ArgumentCount = count;
    for (DWORD i = 0; i < count; i++) {
        const WCHAR *argument = ScmGetChars(&r, &chars);
        c->Arguments[i] = copy_chars(argument ? argument : L"", argument ? chars : 0);
        if (r.Failed || !c->Arguments[i]) {
            control_release(c);
            return FALSE;
        }
    }
    return TRUE;
}

/* a plain handler gets the controls up to the network ones, and those a service defines. */
static BOOL plain_handler_knows(DWORD control)
{
    return (control >= 1 && control <= 10) || (control >= 128 && control <= 255);
}

/* delivers the control to the handler the named service registered, without holding the lock while it runs. */
static DWORD deliver_control(const CONTROL_MESSAGE *c)
{
    LPHANDLER_FUNCTION plain = nullptr;
    LPHANDLER_FUNCTION_EX extended = nullptr;
    PVOID context = nullptr;
    AcquireSRWLockShared(&g_entries_lock);
    DISPATCH_ENTRY *entry = find_entry(c->Name);
    if (entry) {
        plain = entry->Handler;
        extended = entry->HandlerEx;
        context = entry->Context;
    }
    ReleaseSRWLockShared(&g_entries_lock);
    if (!plain && !extended)
        return ERROR_SERVICE_CANNOT_ACCEPT_CTRL;

    DWORD result;
    if (extended) {
        result = extended(c->Control, c->EventType, c->EventData, context);
    } else if (plain_handler_knows(c->Control)) {
        plain(c->Control);
        result = ERROR_SUCCESS;
    } else {
        return ERROR_CALL_NOT_IMPLEMENTED;
    }

    /* a service told to stop takes no more controls until it registers a handler again. */
    if (c->Control == SERVICE_CONTROL_STOP || c->Control == SERVICE_CONTROL_SHUTDOWN ||
        c->Control == SERVICE_CONTROL_PRESHUTDOWN) {
        AcquireSRWLockExclusive(&g_entries_lock);
        entry = find_entry(c->Name);
        if (entry) {
            entry->Handler = nullptr;
            entry->HandlerEx = nullptr;
        }
        ReleaseSRWLockExclusive(&g_entries_lock);
    }
    return result;
}

/* the main function's arguments: the name, then those of StartService, in the form the table was built for. */
static START_PARAMS *start_params_make(DISPATCH_ENTRY *entry, const CONTROL_MESSAGE *c)
{
    START_PARAMS *p = AdvAllocZero(sizeof(*p));
    if (!p)
        return nullptr;
    p->Entry = entry;
    p->Count = c->ArgumentCount + 1;
    p->Wide = AdvAllocZero(p->Count * sizeof(WCHAR *));
    p->Narrow = g_ansi_table ? AdvAllocZero(p->Count * sizeof(CHAR *)) : nullptr;
    BOOL ok = p->Wide && (!g_ansi_table || p->Narrow);
    for (DWORD i = 0; ok && i < p->Count; i++) {
        const WCHAR *text = i ? c->Arguments[i - 1] : c->Name;
        size_t bytes = (wcslen(text) + 1) * sizeof(WCHAR);
        p->Wide[i] = AdvAlloc(bytes);
        ok = p->Wide[i] != nullptr;
        if (ok)
            memcpy(p->Wide[i], text, bytes);
        if (ok && g_ansi_table) {
            p->Narrow[i] = AdvWideToAnsi(text);
            ok = p->Narrow[i] != nullptr;
        }
    }
    if (!ok) {
        for (DWORD i = 0; i < p->Count; i++) {
            AdvFree(p->Wide ? p->Wide[i] : nullptr);
            AdvFree(p->Narrow ? p->Narrow[i] : nullptr);
        }
        AdvFree(p->Wide);
        AdvFree(p->Narrow);
        AdvFree(p);
        return nullptr;
    }
    return p;
}

/*
 * the manager starts a service. a one service process takes the first entry whatever the name, then answers to the
 * given name. the main function runs on its own thread; the answer only says it has begun.
 */
static DWORD control_start(const CONTROL_MESSAGE *c)
{
    AcquireSRWLockExclusive(&g_entries_lock);
    DISPATCH_ENTRY *entry = nullptr;
    if (c->Control == SCM_CTRL_START_OWN) {
        entry = g_entries;
        if (entry && _wcsicmp(entry->Name, c->Name) && !entry->Alias)
            entry->Alias = copy_chars(c->Name, (UINT32)wcslen(c->Name));
    } else {
        entry = find_entry(c->Name);
    }
    DWORD error = ERROR_SUCCESS;
    START_PARAMS *params = nullptr;
    if (!entry)
        error = ERROR_SERVICE_NOT_IN_EXE;
    else if (entry->Started)
        error = ERROR_SERVICE_ALREADY_RUNNING;
    else if (!(params = start_params_make(entry, c)))
        error = ERROR_NOT_ENOUGH_MEMORY;
    SC_OBJECT *status = error ? nullptr : object_new(SCK_STATUS, c->StatusId);
    if (!error && !status)
        error = ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
        entry->Status = status;
        entry->Started = TRUE;
        entry->StartReason = c->EventType;
        entry->Handler = nullptr;
        entry->HandlerEx = nullptr;
    }
    ReleaseSRWLockExclusive(&g_entries_lock);

    if (!error) {
        HANDLE thread = CreateThread(nullptr, 0, service_main_thread, params, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
            return ERROR_SUCCESS;
        }
        error = GetLastError();
        AcquireSRWLockExclusive(&g_entries_lock);
        entry->Status = nullptr;
        entry->Started = FALSE;
        ReleaseSRWLockExclusive(&g_entries_lock);
        object_free(status);
    }
    if (error != ERROR_SUCCESS && params) {
        for (DWORD i = 0; i < params->Count; i++) {
            AdvFree(params->Wide[i]);
            AdvFree(params->Narrow ? params->Narrow[i] : nullptr);
        }
        AdvFree(params->Wide);
        AdvFree(params->Narrow);
        AdvFree(params);
    }
    return error;
}

/* answers the manager's controls until it says the process is done or goes away. */
static void run_controls(HANDLE pipe)
{
    for (;;) {
        SCM_HEADER header;
        if (pipe_read(pipe, &header, sizeof(header)) || header.Magic != SCM_MAGIC || header.Size < sizeof(header) ||
            header.Size > SCM_MAX_MESSAGE)
            return;
        BYTE *message = AdvAlloc(header.Size);
        if (!message)
            return;
        memcpy(message, &header, sizeof(header));
        DWORD error = header.Size > sizeof(header)
                          ? pipe_read(pipe, message + sizeof(header), header.Size - (DWORD)sizeof(header))
                          : ERROR_SUCCESS;
        CONTROL_MESSAGE control;
        if (error || !control_parse(message, header.Size, &control)) {
            AdvFree(message);
            if (error)
                return;
            if (answer(pipe, ERROR_INVALID_DATA))
                return;
            continue;
        }
        AdvFree(message);

        BOOL finished = control.Control == SCM_CTRL_QUIT && !control.Name[0];
        DWORD result;
        if (finished)
            result = ERROR_SUCCESS;
        else if (control.Control == SCM_CTRL_START_OWN || control.Control == SCM_CTRL_START_SHARE)
            result = control_start(&control);
        else
            result = deliver_control(&control);
        control_release(&control);
        if (answer(pipe, result) || finished)
            return;
    }
}

static BOOL start_dispatcher(const WCHAR *const *names, void *const *mains, DWORD count, BOOL ansi)
{
    if (InterlockedExchange(&g_dispatcher_started, 1) == 1)
        return fail(ERROR_SERVICE_ALREADY_RUNNING);
    if (!count)
        return fail(ERROR_INVALID_PARAMETER);
    g_entries = AdvAllocZero(count * sizeof(DISPATCH_ENTRY));
    if (!g_entries)
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    g_entry_count = count;
    g_ansi_table = ansi;
    for (DWORD i = 0; i < count; i++) {
        g_entries[i].Name = AdvAlloc((wcslen(names[i]) + 1) * sizeof(WCHAR));
        if (!g_entries[i].Name) {
            free_entries();
            return fail(ERROR_NOT_ENOUGH_MEMORY);
        }
        wcscpy(g_entries[i].Name, names[i]);
        if (ansi)
            g_entries[i].MainA = (LPSERVICE_MAIN_FUNCTIONA)mains[i];
        else
            g_entries[i].MainW = (LPSERVICE_MAIN_FUNCTIONW)mains[i];
    }
    /* a service is a manager client first. */
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        DWORD error = GetLastError();
        free_entries();
        return fail(error);
    }
    CloseServiceHandle(manager);
    DWORD error;
    HANDLE pipe = open_channel(&error);
    if (!pipe) {
        free_entries();
        return fail(error);
    }
    /* services shut down before the system goes: below the programs' level, after services.exe's. */
    SetProcessShutdownParameters(0x100, 0);
    run_controls(pipe);
    CloseHandle(pipe);
    free_entries();
    return TRUE;
}

ADVAPI BOOL WINAPI StartServiceCtrlDispatcherW(const SERVICE_TABLE_ENTRYW *table)
{
    if (g_dispatcher_started)
        return fail(ERROR_SERVICE_ALREADY_RUNNING);
    DWORD count = 0;
    if (table)
        while (table[count].lpServiceName)
            count++;
    if (!count) {
        InterlockedExchange(&g_dispatcher_started, 1);
        return fail(ERROR_INVALID_PARAMETER);
    }
    /* a svchost.exe group can have more than sixty services. */
    const WCHAR **names = AdvAlloc(count * sizeof(*names));
    void **mains = AdvAlloc(count * sizeof(*mains));
    if (!names || !mains) {
        AdvFree(names);
        AdvFree(mains);
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    for (DWORD i = 0; i < count; i++) {
        names[i] = table[i].lpServiceName;
        mains[i] = (void *)table[i].lpServiceProc;
    }
    BOOL result = start_dispatcher(names, mains, count, FALSE);
    AdvFree(names);
    AdvFree(mains);
    return result;
}

ADVAPI BOOL WINAPI StartServiceCtrlDispatcherA(const SERVICE_TABLE_ENTRYA *table)
{
    if (g_dispatcher_started)
        return fail(ERROR_SERVICE_ALREADY_RUNNING);
    DWORD count = 0;
    if (table)
        while (table[count].lpServiceName)
            count++;
    if (!count) {
        InterlockedExchange(&g_dispatcher_started, 1);
        return fail(ERROR_INVALID_PARAMETER);
    }
    WCHAR **names = AdvAllocZero(count * sizeof(*names));
    void **mains = AdvAlloc(count * sizeof(*mains));
    if (!names || !mains) {
        AdvFree(names);
        AdvFree(mains);
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    BOOL ok = TRUE;
    for (DWORD i = 0; i < count; i++) {
        names[i] = AdvAnsiToWide(table[i].lpServiceName);
        mains[i] = (void *)table[i].lpServiceProc;
        ok = ok && names[i] != nullptr;
    }
    BOOL result = ok && start_dispatcher((const WCHAR *const *)names, mains, count, TRUE);
    for (DWORD i = 0; i < count; i++)
        AdvFree(names[i]);
    AdvFree(names);
    AdvFree(mains);
    return result;
}

static SERVICE_STATUS_HANDLE register_handler(const WCHAR *name, LPHANDLER_FUNCTION plain, LPHANDLER_FUNCTION_EX ex,
                                              PVOID context)
{
    if (!name) {
        AdvSetError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    AcquireSRWLockExclusive(&g_entries_lock);
    DISPATCH_ENTRY *e = g_entries ? find_entry(name) : nullptr;
    SERVICE_STATUS_HANDLE handle = nullptr;
    DWORD error = ERROR_SUCCESS;
    if (!e)
        error = ERROR_SERVICE_NOT_IN_EXE;
    else if (!plain && !ex)
        error = ERROR_INVALID_PARAMETER;
    else {
        e->Handler = plain;
        e->HandlerEx = ex;
        e->Context = context;
        handle = e->Status;
    }
    ReleaseSRWLockExclusive(&g_entries_lock);
    if (error)
        AdvSetError(error);
    return handle;
}

ADVAPI SERVICE_STATUS_HANDLE WINAPI RegisterServiceCtrlHandlerW(LPCWSTR name, LPHANDLER_FUNCTION handler)
{
    return register_handler(name, handler, nullptr, nullptr);
}

ADVAPI SERVICE_STATUS_HANDLE WINAPI RegisterServiceCtrlHandlerExW(LPCWSTR name, LPHANDLER_FUNCTION_EX handler, LPVOID context)
{
    return register_handler(name, nullptr, handler, context);
}

ADVAPI SERVICE_STATUS_HANDLE WINAPI RegisterServiceCtrlHandlerA(LPCSTR name, LPHANDLER_FUNCTION handler)
{
    PWSTR n = AdvAnsiToWide(name);
    SERVICE_STATUS_HANDLE h = name && !n ? nullptr : RegisterServiceCtrlHandlerW(n, handler);
    AdvFree(n);
    return h;
}

ADVAPI SERVICE_STATUS_HANDLE WINAPI RegisterServiceCtrlHandlerExA(LPCSTR name, LPHANDLER_FUNCTION_EX handler, LPVOID context)
{
    PWSTR n = AdvAnsiToWide(name);
    SERVICE_STATUS_HANDLE h = name && !n ? nullptr : RegisterServiceCtrlHandlerExW(n, handler, context);
    AdvFree(n);
    return h;
}

ADVAPI BOOL WINAPI SetServiceStatus(SERVICE_STATUS_HANDLE handle, LPSERVICE_STATUS status)
{
    if (!handle)
        return fail(ERROR_INVALID_HANDLE);
    SC_OBJECT *o = object_find(handle, SCK_STATUS);
    if (!o)
        return fail(ERROR_INVALID_HANDLE);
    if (!status)
        return fail(ERROR_INVALID_ADDRESS);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_SET_STATUS);
    ScmPutU64(&w, o->Id);
    const DWORD *f = (const DWORD *)status;
    for (int i = 0; i < 7; i++)
        ScmPutU32(&w, f[i]);
    DWORD error = call_simple(&w);
    if (error)
        return fail(error);
    if (status->dwCurrentState == SERVICE_STOPPED) {
        /* it has stopped: no more controls, and the handle is gone. */
        AcquireSRWLockExclusive(&g_entries_lock);
        for (DWORD i = 0; i < g_entry_count; i++) {
            if (g_entries[i].Status == o) {
                g_entries[i].Status = nullptr;
                g_entries[i].Handler = nullptr;
                g_entries[i].HandlerEx = nullptr;
                g_entries[i].Started = FALSE;
            }
        }
        ReleaseSRWLockExclusive(&g_entries_lock);
        object_free(o);
    }
    return TRUE;
}

/* the service of this process a status handle belongs to: its name and why the manager started it. */
DWORD AdvScStatusHandleInfo(HANDLE handle, WCHAR *name, DWORD name_chars, DWORD *start_reason)
{
    SC_OBJECT *o = handle ? object_find(handle, SCK_STATUS) : nullptr;
    DWORD error = ERROR_SERVICE_NOT_IN_EXE;
    AcquireSRWLockShared(&g_entries_lock);
    for (DWORD i = 0; o && i < g_entry_count; i++) {
        if (g_entries[i].Status != o)
            continue;
        if (name && name_chars) {
            DWORD n = 0;
            while (n + 1 < name_chars && g_entries[i].Name[n]) {
                name[n] = g_entries[i].Name[n];
                n++;
            }
            name[n] = 0;
        }
        if (start_reason)
            *start_reason = g_entries[i].StartReason;
        error = ERROR_SUCCESS;
        break;
    }
    ReleaseSRWLockShared(&g_entries_lock);
    return error;
}

ADVAPI BOOL WINAPI SetServiceBits(SERVICE_STATUS_HANDLE handle, DWORD bits, BOOL set, BOOL update)
{
    SC_OBJECT *o = handle ? object_find(handle, SCK_STATUS) : nullptr;
    if (!o)
        return fail(ERROR_INVALID_HANDLE);
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_SET_BITS);
    ScmPutU64(&w, o->Id);
    ScmPutU32(&w, bits);
    ScmPutU32(&w, set != 0);
    ScmPutU32(&w, update != 0);
    DWORD error = call_simple(&w);
    return error ? fail(error) : TRUE;
}

/* ------------------------------------------------------------------ elevation */

/* the request both launches send to the broker, and its answer. */
static DWORD launch_for_broker(UINT32 operation, LPCWSTR application, LPCWSTR command_line, LPCWSTR directory, DWORD creation_flags,
                                const STARTUPINFOW *startup, PROCESS_INFORMATION *info, DWORD *elevation)
{
    if (!command_line || !info)
        return ERROR_INVALID_PARAMETER;
    memset(info, 0, sizeof(*info));
    DWORD error = scm_wait_until_ready();
    if (error)
        return error;
    SCM_WRITER w;
    ScmWriterInit(&w, operation);
    ScmPutString(&w, application);
    ScmPutString(&w, command_line);
    ScmPutString(&w, directory);
    ScmPutString(&w, startup ? startup->lpDesktop : nullptr);
    ScmPutString(&w, startup ? startup->lpTitle : nullptr);
    ScmPutU32(&w, creation_flags);
    ScmPutU32(&w, startup ? startup->dwFlags : 0);
    ScmPutU32(&w, startup ? startup->wShowWindow : 1);
    SC_REPLY reply;
    error = call(&w, &reply);
    if (!error) {
        info->dwProcessId = ScmGetU32(&reply.R);
        info->dwThreadId = ScmGetU32(&reply.R);
        DWORD kind = ScmGetU32(&reply.R);
        info->hProcess = (HANDLE)(ULONG_PTR)ScmGetU64(&reply.R);
        info->hThread = (HANDLE)(ULONG_PTR)ScmGetU64(&reply.R);
        if (reply.R.Failed)
            error = ERROR_INVALID_DATA;
        else if (elevation)
            *elevation = kind;
    }
    reply_free(&reply);
    AdvSetError(error);
    return error;
}

/*
 * starts a process with administrator rights. services.exe, standing in for the windows appinfo service, creates it
 * with the caller's linked token and the caller as parent, and returns handles in this process. the startup info is
 * what ShellExecute provides: window, desktop and title. error 0 means a process was created, ERROR_CANCELLED that
 * the machine policy refused, or that the token has no administrator behind it.
 */
ADVAPI DWORD WINAPI LaunchElevated(LPCWSTR application, LPCWSTR command_line, LPCWSTR directory, DWORD creation_flags,
                                   const STARTUPINFOW *startup, PROCESS_INFORMATION *info, DWORD *elevation)
{
    return launch_for_broker(SCM_OP_LAUNCH_ELEVATED, application, command_line, directory, creation_flags, startup, info,
                             elevation);
}

/*
 * the exchange of identities that the local authentication packages need: lsass, on windows, knows the logon session a
 * client speaks for and gives it to the server that accepts the client's token. here the manager keeps the client's
 * token under a ticket that only the two ends of an exchange see, and gives it to the server as a handle of its own.
 */
ADVAPI DWORD WINAPI SspiPublishToken(BYTE *ticket)
{
    if (!ticket)
        return ERROR_INVALID_PARAMETER;
    DWORD error = scm_wait_until_ready();
    if (error)
        return error;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_SSPI_PUBLISH);
    SC_REPLY reply;
    error = call(&w, &reply);
    if (!error) {
        UINT32 length;
        const void *bytes = ScmGetBytes(&reply.R, &length);
        if (reply.R.Failed || length != 16)
            error = ERROR_INVALID_DATA;
        else
            memcpy(ticket, bytes, 16);
    }
    reply_free(&reply);
    AdvSetError(error);
    return error;
}

ADVAPI DWORD WINAPI SspiRedeemToken(const BYTE *ticket, HANDLE *token)
{
    if (!ticket || !token)
        return ERROR_INVALID_PARAMETER;
    *token = nullptr;
    DWORD error = scm_wait_until_ready();
    if (error)
        return error;
    SCM_WRITER w;
    ScmWriterInit(&w, SCM_OP_SSPI_REDEEM);
    ScmPutBytes(&w, ticket, 16);
    SC_REPLY reply;
    error = call(&w, &reply);
    if (!error) {
        UINT64 handle = ScmGetU64(&reply.R);
        if (reply.R.Failed)
            error = ERROR_INVALID_DATA;
        else
            *token = (HANDLE)(ULONG_PTR)handle;
    }
    reply_free(&reply);
    AdvSetError(error);
    return error;
}

/*
 * the same for a process that must not be elevated: a server that runs as the interactive user, which takes the limited
 * half of an elevated caller's token and the caller's own token otherwise. ole32 asks for it when a class says so.
 */
ADVAPI DWORD WINAPI LaunchUnelevated(LPCWSTR application, LPCWSTR command_line, LPCWSTR directory, DWORD creation_flags,
                                     const STARTUPINFOW *startup, PROCESS_INFORMATION *info, DWORD *elevation)
{
    return launch_for_broker(SCM_OP_LAUNCH_UNELEVATED, application, command_line, directory, creation_flags, startup, info,
                             elevation);
}
