/*
 * User providers publish to the shared ETW session table. The controller also
 * reads registered kernel-provider events from its own mapping and writes
 * both streams in the MIMEETL2 format. Public argument and mode checks follow
 * sechost.dll build 26300.
 */
#define MIME_BUILD_ADVAPI32 1
#include "advapi32_private.h"
#include <mime/ntapi.h>
#include <mime/etwshare.h>
#include <mime/etwkm.h>

#define ERROR_WMI_GUID_NOT_FOUND_ 4200
#define ERROR_WMI_INSTANCE_NOT_FOUND_ 4201
#define ERROR_BAD_LENGTH_ 24
#define ERROR_MORE_DATA_ 234
#define ERROR_CANCELLED_ 1223
#define ERROR_CTX_CLOSE_PENDING_ 7007

#define CONTROL_QUERY 0
#define CONTROL_STOP 1
#define CONTROL_UPDATE 2
#define CONTROL_FLUSH 3
#define CONTROL_INCREMENT_FILE 4

#define MODE_SEQUENTIAL 0x1
#define MODE_CIRCULAR 0x2
#define MODE_APPEND 0x4
#define MODE_NEWFILE 0x8
#define MODE_PREALLOCATE 0x20
#define MODE_NONSTOPPABLE 0x40
#define MODE_REAL_TIME 0x100
#define MODE_BUFFERING 0x400
#define MODE_PRIVATE_LOGGER 0x800
#define MODE_KBYTES 0x2000
#define MODE_RELOG 0x10000
#define MODE_PRIVATE_IN_PROC 0x20000

#define PROCESS_MODE_REAL_TIME 0x100
#define PROCESS_MODE_EVENT_RECORD 0x10000000

#define WNODE_FLAG_TRACED_GUID 0x20000
#define WNODE_FLAG_VERSIONED_PROPERTIES 0x00800000

typedef struct WNODE_HEADER_ {
    ULONG BufferSize;
    ULONG ProviderId;
    ULONGLONG HistoricalContext __attribute__((aligned(8)));
    LONGLONG TimeStamp __attribute__((aligned(8)));
    GUID Guid;
    ULONG ClientContext;
    ULONG Flags;
} WNODE_HEADER_;

typedef struct EVENT_TRACE_PROPERTIES_ {
    WNODE_HEADER_ Wnode;
    ULONG BufferSize;
    ULONG MinimumBuffers;
    ULONG MaximumBuffers;
    ULONG MaximumFileSize;
    ULONG LogFileMode;
    ULONG FlushTimer;
    ULONG EnableFlags;
    LONG AgeLimit;
    ULONG NumberOfBuffers;
    ULONG FreeBuffers;
    ULONG EventsLost;
    ULONG BuffersWritten;
    ULONG LogBuffersLost;
    ULONG RealTimeBuffersLost;
    HANDLE LoggerThreadId;
    ULONG LogFileNameOffset;
    ULONG LoggerNameOffset;
} EVENT_TRACE_PROPERTIES_;

#define PROPERTIES_SIZE ((ULONG)sizeof(EVENT_TRACE_PROPERTIES_))

typedef struct ENABLE_TRACE_PARAMETERS_ {
    ULONG Version;
    ULONG EnableProperty;
    ULONG ControlFlags;
    GUID SourceId;
    PVOID EnableFilterDesc;
    ULONG FilterDescCount;
} ENABLE_TRACE_PARAMETERS_;

/* the system's own sessions have these guids and names, and no other session may have them. */
static const GUID g_system_trace_control = {0x9e814aad, 0x3204, 0x11d2, {0x9a, 0x82, 0x00, 0x60, 0x08, 0xa8, 0x69, 0x39}};
static const GUID g_circular_kernel_context = {0x54dea73a, 0xed1f, 0x42a4, {0xaf, 0x71, 0x3e, 0x63, 0xd0, 0x56, 0xf1, 0x74}};

ADVAPI BOOL WINAPI CheckTokenMembership(HANDLE token, PSID sid, PBOOL member);

/* ------------------------------------------------------------------ access */

/* administrators, the system, and the performance log users may start and stop sessions. */
static BOOL may_control(void)
{
    static const struct {
        BYTE authority;
        BYTE count;
        DWORD first, second;
    } groups[] = {{5, 2, 32, 544}, {5, 1, 18, 0}, {5, 2, 32, 559}, {5, 1, 19, 0}, {5, 1, 20, 0}};
    for (int i = 0; i < 5; i++) {
        BYTE storage[SECURITY_MAX_SID_SIZE];
        PSID sid = groups[i].count == 2 ? AdvMakeSid(storage, groups[i].authority, 2, groups[i].first, groups[i].second)
                                        : AdvMakeSid(storage, groups[i].authority, 1, groups[i].first);
        BOOL member = FALSE;
        if (CheckTokenMembership(nullptr, sid, &member) && member)
            return TRUE;
    }
    return FALSE;
}

/* Kept in the StartTrace controller's address space. ETWS_TABLE only provides
 * the public session ID/epoch for local lookup, never a channel or output file. */
typedef struct {
    ULONG Epoch, Mode, FlushTimer;
    ULONGLONG Serial, BatchStart;
    GUID Source;
    WCHAR Name[128];
    HANDLE File;
    ULONG BufferSize;
    ULONGLONG FileLimit, FileCursor, Flushed;
    ETWKM_CONNECTION Connection;
} KERNEL_TRACE;

static KERNEL_TRACE g_kernel_traces[ETWS_MAX_SESSIONS];
static ULONGLONG g_kernel_serial;

static KERNEL_TRACE *kernel_trace(ULONG id, ULONG epoch)
{
    ULONG index = id - ETWS_FIRST_ID;
    if (!epoch || index >= RTL_NUMBER_OF(g_kernel_traces))
        return nullptr;
    KERNEL_TRACE *log = &g_kernel_traces[index];
    return log->Epoch == epoch ? log : nullptr;
}

static const ETWKM_VIEW *kernel_view(const KERNEL_TRACE *log)
{
    return (const ETWKM_VIEW *)(ULONG_PTR)log->Connection.View;
}

static NTSTATUS kernel_stop(KERNEL_TRACE *log)
{
    if (!log->Connection.Channel)
        return STATUS_SUCCESS;
    ETWKM_REQUEST r = {.Channel = log->Connection.Channel, .Control = ETWKM_STOP};
    NTSTATUS status = NtTraceControl(ETWKM_CONTROL, &r, sizeof(r), nullptr, 0, nullptr);
    if (NT_SUCCESS(status))
        log->Connection.Channel = 0;
    return status;
}

static void kernel_dispose(KERNEL_TRACE *log)
{
    if (log->Connection.View)
        NtUnmapViewOfSection(NtCurrentProcess(), (PVOID)(ULONG_PTR)log->Connection.View);
    if (log->File)
        NtClose(log->File);
    memset(log, 0, sizeof(*log));
}

static BOOL kernel_file_mode(ULONG mode)
{
    return !(mode & (MODE_PRIVATE_LOGGER | MODE_BUFFERING | MODE_CIRCULAR | MODE_NEWFILE | MODE_RELOG));
}

/* Copy only a completed slot. A writer can overwrite a slot at any time,
 * so the sequence is checked again after copying the entire record. */
static ULONG kernel_record(const ETWKM_VIEW *view, ULONGLONG limit, ULONGLONG *cursor, PVOID buffer)
{
    ULONGLONG published = __atomic_load_n(&view->Published, __ATOMIC_ACQUIRE);
    ULONGLONG oldest = published > ETWKM_SLOTS ? published - ETWKM_SLOTS : 0;
    if (*cursor < oldest)
        *cursor = oldest < limit ? oldest : limit;
    if (*cursor >= limit)
        return 0;

    ULONGLONG seq = ++*cursor;
    const ETWKM_SLOT *slot = &view->Slots[(seq - 1) % ETWKM_SLOTS];
    if (__atomic_load_n(&slot->Sequence, __ATOMIC_ACQUIRE) != seq)
        return 0;
    ULONG length = __atomic_load_n(&slot->Record.Length, __ATOMIC_RELAXED);
    if (length < sizeof(ETWS_RECORD) || length > ETWKM_MAX_RECORD || (length & 7))
        return 0;

    memcpy(buffer, (const BYTE *)slot + offsetof(ETWKM_SLOT, Record), length);
    __atomic_thread_fence(__ATOMIC_ACQ_REL);
    if (__atomic_load_n(&slot->Sequence, __ATOMIC_ACQUIRE) != seq)
        return 0;
    const ETWS_RECORD *record = buffer;
    if (record->Length != length || record->Kind != 1 || record->PayloadSize > length - sizeof(*record))
        return 0;
    return length;
}

/* Both producer streams use the same MIMEETL2 block format and append under the
 * ETWS_TABLE lock. Kernel payloads go only to the controller's original file
 * handle, which is kept from StartTrace rather than reopened by a shared name. */
static NTSTATUS kernel_flush(KERNEL_TRACE *log, ETWS_SESSION *s)
{
    if (!log || !log->Connection.View)
        return STATUS_SUCCESS;
    const ETWKM_VIEW *view = kernel_view(log);
    log->Flushed = __atomic_load_n(&view->Published, __ATOMIC_ACQUIRE);
    log->BatchStart = 0;
    if (!log->File || log->FileCursor >= log->Flushed)
        return STATUS_SUCCESS;

    if (log->BufferSize < 4 || log->BufferSize > 1024)
        return STATUS_DATA_ERROR;
    ULONG bytes = log->BufferSize * 1024;
    BYTE *block = AdvAlloc(bytes);
    if (!block)
        return STATUS_NO_MEMORY;

    FILE_STANDARD_INFORMATION info;
    IO_STATUS_BLOCK io;
    NTSTATUS status = NtQueryInformationFile(log->File, &io, &info, sizeof(info), FileStandardInformation);
    ULONGLONG offset = NT_SUCCESS(status) ? info.EndOfFile.QuadPart : 0;
    if (NT_SUCCESS(status) && (offset < bytes || offset % bytes || offset / bytes >= 0xffffffffu))
        status = STATUS_DATA_ERROR;

    BYTE scratch[ETWKM_MAX_RECORD] __attribute__((aligned(8)));
    while (NT_SUCCESS(status) && log->FileCursor < log->Flushed) {
        ETWS_BLOCK_HDR *header = (ETWS_BLOCK_HDR *)block;
        ULONG used = sizeof(*header), lost = 0;
        ULONGLONG cursor = log->FileCursor;
        while (cursor < log->Flushed) {
            ULONGLONG before = cursor;
            ULONG length = kernel_record(view, log->Flushed, &cursor, scratch);
            if (!length) {
                lost += (ULONG)(cursor - before);
                continue;
            }
            if (length > bytes - used) {
                cursor = before;
                break;
            }
            lost += (ULONG)(cursor - before - 1);
            memcpy(block + used, scratch, length);
            used += length;
        }
        if (used == sizeof(*header)) {
            s->EventsLost += lost;
            if (log->FileCursor == cursor)
                break;
            log->FileCursor = cursor;
            continue;
        }
        if (offset / bytes >= 0xffffffffu) {
            status = STATUS_INTEGER_OVERFLOW;
            break;
        }
        if (log->FileLimit && offset >= log->FileLimit) {
            s->EventsLost += (ULONG)(log->Flushed - log->FileCursor);
            log->FileCursor = log->Flushed;
            break;
        }
        *header = (ETWS_BLOCK_HDR){ETWS_BLOCK_MAGIC, used};
        memset(block + used, 0xff, bytes - used);
        LARGE_INTEGER at = {.QuadPart = (LONGLONG)offset};
        status = NtWriteFile(log->File, nullptr, nullptr, nullptr, &io, block, bytes, &at, nullptr);
        if (NT_SUCCESS(status) && io.Information != bytes)
            status = STATUS_UNSUCCESSFUL;
        if (NT_SUCCESS(status)) {
            log->FileCursor = cursor;
            offset += bytes;
            s->FileOffset = offset;
            s->FileBuffers = s->BuffersWritten = (ULONG)(offset / bytes);
            s->EventsLost += lost;
        }
    }
    AdvFree(block);
    return status;
}

static NTSTATUS finish_trace_file(KERNEL_TRACE *log, ETWS_SESSION *s)
{
    BOOL pinned = log && log->File && log->Connection.View;
    if (!pinned && !s->CurrentFile[0])
        return STATUS_SUCCESS;
    LARGE_INTEGER now;
    NtQuerySystemTime(&now);
    if (pinned) {
        NTSTATUS status = etws_write_file_header_handle_nt(s, log->File, log->BufferSize, now.QuadPart);
        IO_STATUS_BLOCK io;
        return NT_SUCCESS(status) ? NtFlushBuffersFile(log->File, &io) : status;
    }
    etws_write_file_header_nt(s, FALSE, now.QuadPart);
    return STATUS_SUCCESS;
}

static NTSTATUS kernel_enable(KERNEL_TRACE *log, const ETWS_PROVIDER *provider, ULONG control)
{
    if (!log || etwkm_reserved_provider(&provider->Guid) ||
        (!log->Connection.Channel && control != ETWKM_ENABLE))
        return STATUS_SUCCESS;
    if (!log->Connection.Channel && log->Connection.View)
        return STATUS_INVALID_DEVICE_STATE;
    ETWKM_REQUEST r = {.Channel = log->Connection.Channel, .Control = control,
                        .Source = log->Source, .Provider = *provider};
    ETWKM_CONNECTION reply;
    NTSTATUS status = NtTraceControl(ETWKM_CONTROL, &r, sizeof(r), r.Channel ? nullptr : &reply,
                                      r.Channel ? 0 : sizeof(reply), nullptr);
    if (NT_SUCCESS(status) && !r.Channel)
        log->Connection = reply;
    return status;
}

/* ------------------------------------------------------------------ properties, in and out of the table */

static ULONG hex_name_length(const WCHAR *s)
{
    return s ? (ULONG)wcslen(s) : 0;
}

static ETWS_SESSION *session_by_handle(ETWS_TABLE *table, ULONGLONG handle)
{
    ULONG id = (USHORT)handle;
    if (id < ETWS_FIRST_ID || id >= ETWS_FIRST_ID + ETWS_MAX_SESSIONS)
        return nullptr;
    ETWS_SESSION *s = &table->Sessions[id - ETWS_FIRST_ID];
    return s->Used && s->Id == id ? s : nullptr;
}

static ETWS_SESSION *session_by_name(ETWS_TABLE *table, PCWSTR name)
{
    for (ULONG i = 0; i < ETWS_MAX_SESSIONS; i++)
        if (table->Sessions[i].Used && !_wcsicmp(table->Sessions[i].Name, name))
            return &table->Sessions[i];
    return nullptr;
}

/* copies a session into the caller's properties, and its names where the caller made room for them. */
static ULONG fill_properties(const ETWS_SESSION *s, EVENT_TRACE_PROPERTIES_ *p)
{
    ULONG size = p->Wnode.BufferSize, flags = p->Wnode.Flags, name_offset = p->LoggerNameOffset, file_offset = p->LogFileNameOffset;
    p->Wnode.ProviderId = 0;
    p->Wnode.HistoricalContext = s->Id;
    p->Wnode.TimeStamp = s->StartTime;
    p->Wnode.Guid = s->Guid;
    p->Wnode.ClientContext = s->ClockType;
    p->Wnode.Flags = (flags & WNODE_FLAG_VERSIONED_PROPERTIES) | WNODE_FLAG_TRACED_GUID;
    p->Wnode.BufferSize = size;
    p->BufferSize = s->BufferSize;
    p->MinimumBuffers = s->MinimumBuffers;
    p->MaximumBuffers = s->MaximumBuffers;
    p->MaximumFileSize = s->MaximumFileSize;
    p->LogFileMode = s->LogFileMode;
    p->FlushTimer = s->FlushTimer;
    p->EnableFlags = s->EnableFlags;
    p->AgeLimit = s->AgeLimit;
    p->NumberOfBuffers = s->NumberOfBuffers;
    p->FreeBuffers = s->FreeBuffers;
    p->EventsLost = s->EventsLost;
    p->BuffersWritten = s->BuffersWritten;
    p->LogBuffersLost = s->LogBuffersLost;
    p->RealTimeBuffersLost = s->RealTimeBuffersLost;
    p->LoggerThreadId = (HANDLE)(ULONG_PTR)s->LoggerThreadId;
    p->LoggerNameOffset = name_offset;
    p->LogFileNameOffset = file_offset;
    ULONG result = ERROR_SUCCESS;
    if (name_offset) {
        ULONG bytes = (hex_name_length(s->Name) + 1) * sizeof(WCHAR);
        if (name_offset + bytes <= size)
            memcpy((BYTE *)p + name_offset, s->Name, bytes);
        else
            result = ERROR_MORE_DATA_;
    }
    if (file_offset) {
        ULONG bytes = (hex_name_length(s->File) + 1) * sizeof(WCHAR);
        if (file_offset + bytes <= size)
            memcpy((BYTE *)p + file_offset, s->File, bytes);
        else
            result = ERROR_MORE_DATA_;
    }
    return result;
}

/* the checks of the caller's properties that every control function makes: the size, the offsets, the extension. */
static ULONG check_properties(const EVENT_TRACE_PROPERTIES_ *p, ULONG *header)
{
    if (p->Wnode.BufferSize < PROPERTIES_SIZE)
        return ERROR_BAD_LENGTH_;
    if (p->LoggerNameOffset && (p->LoggerNameOffset < PROPERTIES_SIZE || p->LoggerNameOffset > p->Wnode.BufferSize))
        return ERROR_INVALID_PARAMETER;
    if (p->LogFileNameOffset && (p->LogFileNameOffset < PROPERTIES_SIZE || p->LogFileNameOffset > p->Wnode.BufferSize))
        return ERROR_INVALID_PARAMETER;
    *header = PROPERTIES_SIZE;
    if (p->Wnode.Flags & WNODE_FLAG_VERSIONED_PROPERTIES) {
        *header = PROPERTIES_SIZE + 24;
        if (p->Wnode.BufferSize < *header)
            return ERROR_BAD_LENGTH_;
    }
    return ERROR_SUCCESS;
}

static ULONG validate_mode(const EVENT_TRACE_PROPERTIES_ *p, BOOL has_file)
{
    ULONG mode = p->LogFileMode;
    if (!(mode & (MODE_REAL_TIME | MODE_BUFFERING)) && !has_file)
        return ERROR_BAD_PATHNAME;
    if ((mode & MODE_BUFFERING) && has_file)
        return ERROR_INVALID_PARAMETER;
    if ((mode & MODE_SEQUENTIAL) && (mode & MODE_CIRCULAR))
        return ERROR_INVALID_PARAMETER;
    if ((mode & (MODE_REAL_TIME | MODE_PRIVATE_LOGGER)) == (MODE_REAL_TIME | MODE_PRIVATE_LOGGER) ||
        ((mode & MODE_APPEND) && (mode & (MODE_REAL_TIME | MODE_CIRCULAR | MODE_NEWFILE))) ||
        ((mode & MODE_PREALLOCATE) && (!p->MaximumFileSize || (mode & MODE_NEWFILE) || !has_file)) ||
        ((mode & MODE_KBYTES) && (!p->MaximumFileSize || !has_file)) ||
        ((mode & MODE_RELOG) && (mode & (MODE_PRIVATE_LOGGER | MODE_NEWFILE | MODE_APPEND | MODE_CIRCULAR)) != MODE_PRIVATE_LOGGER))
        return ERROR_INVALID_PARAMETER;
    if (mode & MODE_NEWFILE) {
        if (!p->MaximumFileSize || (mode & MODE_CIRCULAR) || !has_file || !memcmp(&p->Wnode.Guid, &g_system_trace_control, sizeof(GUID)))
            return ERROR_INVALID_PARAMETER;
    } else if ((mode & MODE_CIRCULAR) && !p->MaximumFileSize) {
        return ERROR_INVALID_PARAMETER;
    }
    if ((mode & MODE_NONSTOPPABLE) || ((mode & MODE_PRIVATE_IN_PROC) && !(mode & MODE_PRIVATE_LOGGER)))
        return ERROR_INVALID_PARAMETER;
    if ((mode & 0x8000800) == 0x8000800)
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

/* ------------------------------------------------------------------ starting, controlling and stopping */

static ULONG default_processors(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors ? info.dwNumberOfProcessors : 1;
}

static ULONG start_trace(PULONGLONG handle_out, PCWSTR name, EVENT_TRACE_PROPERTIES_ *p)
{
    if (!p || !handle_out)
        return ERROR_INVALID_PARAMETER;
    if (!name)
        return ERROR_INVALID_NAME;
    ULONG header;
    ULONG error = check_properties(p, &header);
    if (error)
        return error;
    SIZE_T name_length = wcslen(name);
    BOOL kernel = !_wcsicmp(name, L"NT Kernel Logger") || !_wcsicmp(name, L"Circular Kernel Context Logger");
    if (kernel)
        return ERROR_NOT_SUPPORTED;
    if (!memcmp(&p->Wnode.Guid, &g_system_trace_control, sizeof(GUID)) || !memcmp(&p->Wnode.Guid, &g_circular_kernel_context, sizeof(GUID)))
        return ERROR_INVALID_PARAMETER;
    PCWSTR file = p->LogFileNameOffset ? (PCWSTR)((BYTE *)p + p->LogFileNameOffset) : nullptr;
    SIZE_T file_length = file ? wcsnlen(file, (p->Wnode.BufferSize - p->LogFileNameOffset) / sizeof(WCHAR)) : 0;
    SIZE_T needed = header + (name_length + 1) * sizeof(WCHAR) + (file ? (file_length + 1) * sizeof(WCHAR) : 0);
    if (p->Wnode.BufferSize < needed)
        return ERROR_BAD_LENGTH_;
    if (!name_length)
        return ERROR_INVALID_NAME;
    if (file && file_length >= RTL_NUMBER_OF(((ETWS_SESSION *)nullptr)->File))
        return ERROR_FILENAME_EXCED_RANGE;
    error = validate_mode(p, file_length != 0);
    if (error)
        return error;
    if ((p->LogFileMode & MODE_NEWFILE) && (!wcschr(file, L'%') || wcschr(file, L'%') != wcsrchr(file, L'%') || !wcsstr(file, L"%d")))
        return ERROR_INVALID_NAME;
    if (name_length >= RTL_NUMBER_OF(((ETWS_SESSION *)nullptr)->Name))
        return ERROR_INVALID_NAME;
    if (p->BufferSize > 1024 || (p->MaximumBuffers && p->MaximumBuffers < p->MinimumBuffers))
        return ERROR_INVALID_PARAMETER;
    if (!(p->LogFileMode & MODE_PRIVATE_LOGGER) && !may_control())
        return ERROR_ACCESS_DENIED;
    ETWS_TABLE *table = etws_table(TRUE);
    if (!table)
        return ERROR_NOT_ENOUGH_MEMORY;
    WCHAR full[MAX_PATH] = L"";
    if (file_length) {
        DWORD n = GetFullPathNameW(file, MAX_PATH, full, nullptr);
        if (!n || n >= MAX_PATH)
            return ERROR_FILENAME_EXCED_RANGE;
    }
    etws_lock(table);
    ETWS_SESSION *s = nullptr;
    if (session_by_name(table, name)) {
        error = ERROR_ALREADY_EXISTS;
    } else {
        for (ULONG i = 0; i < ETWS_MAX_SESSIONS && !s; i++)
            if (!table->Sessions[i].Used)
                s = &table->Sessions[i];
        if (!s)
            error = ERROR_NO_SYSTEM_RESOURCES;
    }
    if (!error) {
        ULONG index = (ULONG)(s - table->Sessions);
        KERNEL_TRACE *log = &g_kernel_traces[index];
        NTSTATUS status = kernel_stop(log);
        if (!NT_SUCCESS(status)) {
            etws_unlock(table);
            return RtlNtStatusToDosError(status);
        }
        kernel_dispose(log);
        BOOL bridge = kernel_file_mode(p->LogFileMode);
        ULONG next_epoch = s->Epoch + 1;
        if (!next_epoch)
            next_epoch = 1;
        memset(s, 0, sizeof(*s));
        s->Epoch = next_epoch;
        s->Id = index + ETWS_FIRST_ID;
        s->ProcessId = GetCurrentProcessId();
        s->Guid = p->Wnode.Guid;
        wcscpy(s->Name, name);
        wcscpy(s->File, full);
        s->BufferSize = p->BufferSize ? p->BufferSize : 4;
        if (s->BufferSize < 4)
            s->BufferSize = 4;
        s->MinimumBuffers = p->MinimumBuffers ? p->MinimumBuffers : 2 * default_processors();
        if (s->MinimumBuffers < 2)
            s->MinimumBuffers = 2;
        s->MaximumBuffers = p->MaximumBuffers ? p->MaximumBuffers : s->MinimumBuffers + 20;
        s->MaximumFileSize = p->MaximumFileSize;
        ULONG mode = p->LogFileMode;
        if (mode & MODE_NEWFILE)
            mode |= MODE_SEQUENTIAL;
        if (mode & MODE_BUFFERING)
            mode &= ~MODE_REAL_TIME;
        s->LogFileMode = mode;
        s->FlushTimer = p->FlushTimer;
        s->EnableFlags = p->EnableFlags & 0x7FFFFFFF;
        s->AgeLimit = p->AgeLimit;
        s->ClockType = p->Wnode.ClientContext ? p->Wnode.ClientContext : 1;
        s->NumberOfBuffers = s->MinimumBuffers;
        s->FreeBuffers = s->MinimumBuffers - 1;
        s->LoggerThreadId = GetCurrentThreadId();
        s->FileCounter = 1;
        LARGE_INTEGER now;
        NtQuerySystemTime(&now);
        s->StartTime = now.QuadPart;
        HANDLE kernel_file = nullptr;
        NTSTATUS fstatus = full[0] ? etws_open_log_file_handle_nt(s, bridge ? full : nullptr,
                                                                 bridge ? &kernel_file : nullptr) : STATUS_SUCCESS;
        if (!NT_SUCCESS(fstatus)) {
            error = RtlNtStatusToDosError(fstatus);
        } else {
            if (bridge) {
                log->Epoch = next_epoch;
                log->Serial = ++g_kernel_serial;
                log->Mode = mode;
                log->FlushTimer = p->FlushTimer;
                log->Source = p->Wnode.Guid;
                wcscpy(log->Name, name);
                log->File = kernel_file;
                log->BufferSize = s->BufferSize;
                log->FileLimit = (ULONGLONG)p->MaximumFileSize << ((mode & MODE_KBYTES) ? 10 : 20);
            }
            s->Used = 1;
            etws_changed(table);
            fill_properties(s, p);
            *handle_out = s->Id;
        }
    }
    etws_unlock(table);
    return error;
}

ADVAPI ULONG WINAPI StartTraceW(PULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    ULONG error = start_trace(handle, name, properties);
    if (error)
        SetLastError(error);
    return error;
}

/* answers an ansi call in the caller's properties: the numbers, then the names narrowed where the caller has room. */
static ULONG copy_back_ansi(EVENT_TRACE_PROPERTIES_ *p, const BYTE *copy, ULONG header, ULONG size, ULONG name_offset,
                            ULONG file_offset)
{
    const EVENT_TRACE_PROPERTIES_ *w = (const EVENT_TRACE_PROPERTIES_ *)copy;
    ULONG saved = p->Wnode.Flags, error = ERROR_SUCCESS;
    memcpy(p, w, header);
    p->Wnode.BufferSize = size;
    p->Wnode.Flags = (saved & WNODE_FLAG_VERSIONED_PROPERTIES) | WNODE_FLAG_TRACED_GUID;
    p->LoggerNameOffset = name_offset;
    p->LogFileNameOffset = file_offset;
    ULONG offsets[2] = {name_offset, file_offset}, from[2] = {w->LoggerNameOffset, w->LogFileNameOffset};
    for (int i = 0; i < 2; i++) {
        if (!offsets[i])
            continue;
        int n = WideCharToMultiByte(CP_ACP, 0, (const WCHAR *)(copy + from[i]), -1, nullptr, 0, nullptr, nullptr);
        if (offsets[i] + n <= size)
            WideCharToMultiByte(CP_ACP, 0, (const WCHAR *)(copy + from[i]), -1, (PSTR)p + offsets[i], n, nullptr, nullptr);
        else
            error = ERROR_MORE_DATA_;
    }
    return error;
}

#define ANSI_NAMES (128 * sizeof(WCHAR) + 260 * sizeof(WCHAR))

ADVAPI ULONG WINAPI StartTraceA(PULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    ULONG error = ERROR_SUCCESS, header = 0;
    PWSTR wide_name = name ? AdvAnsiToWide(name) : nullptr;
    BYTE *copy = nullptr;
    if (!properties || !handle)
        error = ERROR_INVALID_PARAMETER;
    else if (!name)
        error = ERROR_INVALID_NAME;
    else if (!(error = check_properties(properties, &header)) && !wide_name)
        error = ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
        copy = AdvAllocZero(header + ANSI_NAMES);
        if (!copy)
            error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (!error) {
        EVENT_TRACE_PROPERTIES_ *w = (EVENT_TRACE_PROPERTIES_ *)copy;
        ULONG size = properties->Wnode.BufferSize, name_offset = properties->LoggerNameOffset, file_offset = properties->LogFileNameOffset;
        memcpy(copy, properties, header);
        w->Wnode.BufferSize = header + ANSI_NAMES;
        w->LoggerNameOffset = name_offset ? header : 0;
        w->LogFileNameOffset = file_offset ? header + 128 * sizeof(WCHAR) : 0;
        if (file_offset) {
            PWSTR file = AdvAnsiToWide((PCSTR)properties + file_offset);
            if (file) {
                _snwprintf((WCHAR *)(copy + w->LogFileNameOffset), 260, L"%ls", file);
                AdvFree(file);
            }
        }
        error = start_trace(handle, wide_name, w);
        if (!error)
            copy_back_ansi(properties, copy, header, size, name_offset, file_offset);
    }
    AdvFree(copy);
    AdvFree(wide_name);
    if (error)
        SetLastError(error);
    return error;
}

static ULONG control_trace(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *p, ULONG code)
{
    if (!p)
        return ERROR_INVALID_PARAMETER;
    ULONG header;
    ULONG error = check_properties(p, &header);
    if (error)
        return error;
    if (!handle && (!name || !*name))
        return ERROR_INVALID_PARAMETER;
    if ((p->LogFileMode & MODE_APPEND) && code == CONTROL_UPDATE && p->LogFileNameOffset)
        return ERROR_INVALID_PARAMETER;
    if (code > CONTROL_INCREMENT_FILE)
        return ERROR_INVALID_PARAMETER;
    ETWS_TABLE *table = etws_table(FALSE);
    if (!table)
        return ERROR_WMI_INSTANCE_NOT_FOUND_;
    etws_lock(table);
    ETWS_SESSION *s = handle ? session_by_handle(table, handle) : session_by_name(table, name);
    KERNEL_TRACE *log = s ? kernel_trace((ULONG)(s - table->Sessions) + ETWS_FIRST_ID, s->Epoch) : nullptr;
    if (log && !handle && _wcsicmp(log->Name, name))
        log = nullptr;
    if (!s) {
        error = ERROR_WMI_INSTANCE_NOT_FOUND_;
    } else if (code != CONTROL_QUERY &&
               (log || !((s->LogFileMode & MODE_PRIVATE_LOGGER) && s->ProcessId == GetCurrentProcessId())) &&
               !may_control()) {
        error = ERROR_ACCESS_DENIED;
    } else {
        PCWSTR update_file = (code == CONTROL_UPDATE && p->LogFileNameOffset)
                                 ? (PCWSTR)((const BYTE *)p + p->LogFileNameOffset)
                                 : nullptr;
        SIZE_T update_file_len = update_file ? wcsnlen(update_file, (p->Wnode.BufferSize - p->LogFileNameOffset) / sizeof(WCHAR)) : 0;
        if ((s->LogFileMode & MODE_BUFFERING) && code == CONTROL_FLUSH) {
            error = ERROR_FILE_NOT_FOUND;
        } else if ((s->LogFileMode & MODE_BUFFERING) && code == CONTROL_UPDATE && update_file_len) {
            error = ERROR_INVALID_PARAMETER;
        } else {
            switch (code) {
            case CONTROL_UPDATE:
                if (p->FlushTimer) {
                    s->FlushTimer = p->FlushTimer;
                    if (log)
                        log->FlushTimer = p->FlushTimer;
                }
                if (p->MaximumBuffers >= s->MinimumBuffers)
                    s->MaximumBuffers = p->MaximumBuffers;
                if (p->EnableFlags)
                    s->EnableFlags = p->EnableFlags & 0x7FFFFFFF;
                if (p->AgeLimit)
                    s->AgeLimit = p->AgeLimit;
                if (p->MaximumFileSize && (s->LogFileMode & (MODE_CIRCULAR | MODE_NEWFILE)))
                    s->MaximumFileSize = p->MaximumFileSize;
                if (update_file_len) {
                    if ((s->LogFileMode & MODE_APPEND) || update_file_len >= RTL_NUMBER_OF(s->File)) {
                        error = ERROR_INVALID_PARAMETER;
                        break;
                    }
                    WCHAR full[MAX_PATH] = L"";
                    DWORD n = GetFullPathNameW(update_file, MAX_PATH, full, nullptr);
                    if (!n || n >= MAX_PATH) {
                        error = ERROR_FILENAME_EXCED_RANGE;
                        break;
                    }
                    if (s->CurrentFile[0])
                        etws_flush_file_blocks_nt(s, s->Write, FALSE);
                    NTSTATUS status = kernel_flush(log, s);
                    if (!NT_SUCCESS(status)) {
                        error = RtlNtStatusToDosError(status);
                        break;
                    }
                    status = finish_trace_file(log, s);
                    if (!NT_SUCCESS(status)) {
                        error = RtlNtStatusToDosError(status);
                        break;
                    }
                    wcscpy(s->File, full);
                    s->FileCounter = 1;
                    s->SwitchPending = 0;
                    HANDLE file = nullptr;
                    status = etws_open_log_file_handle_nt(s, log ? full : nullptr, log ? &file : nullptr);
                    if (!NT_SUCCESS(status)) {
                        error = RtlNtStatusToDosError(status);
                        break;
                    }
                    if (log) {
                        if (log->File)
                            NtClose(log->File);
                        log->File = file;
                        log->BufferSize = s->BufferSize;
                    }
                }
                error = fill_properties(s, p);
                break;
            case CONTROL_FLUSH:
            case CONTROL_STOP: {
                BOOL stopping = code == CONTROL_STOP;
                NTSTATUS status = stopping && log ? kernel_stop(log) : STATUS_SUCCESS;
                if (!NT_SUCCESS(status)) {
                    error = RtlNtStatusToDosError(status);
                    break;
                }
                if (s->CurrentFile[0])
                    etws_flush_file_blocks_nt(s, s->Write, stopping);
                status = kernel_flush(log, s);
                if (!NT_SUCCESS(status)) {
                    error = RtlNtStatusToDosError(status);
                    break;
                }
                s->FlushedWrite = s->Write;
                s->PendingFirstTime = 0;
                if (s->CurrentFile[0] || (log && log->File)) {
                    status = finish_trace_file(log, s);
                    if (!NT_SUCCESS(status)) {
                        error = RtlNtStatusToDosError(status);
                        break;
                    }
                    if (stopping && s->SwitchPending)
                        etws_switch_log_file_nt(s);
                }
                error = fill_properties(s, p);
                if (stopping) {
                    s->Stopped = 1;
                    s->Used = 0;
                    if (log && !(log->Mode & MODE_REAL_TIME))
                        kernel_dispose(log);
                    else if (log && log->File) {
                        NtClose(log->File);
                        log->File = nullptr;
                    }
                    etws_changed(table);
                }
                break;
            }
            case CONTROL_INCREMENT_FILE:
                if (!(s->LogFileMode & MODE_NEWFILE)) {
                    error = ERROR_INVALID_PARAMETER;
                    break;
                }
                etws_flush_file_blocks_nt(s, s->Write, FALSE);
                {
                    NTSTATUS fstatus = etws_switch_log_file_nt(s);
                    if (!NT_SUCCESS(fstatus)) {
                        error = RtlNtStatusToDosError(fstatus);
                        break;
                    }
                }
                error = fill_properties(s, p);
                break;
            default:
                error = fill_properties(s, p);
                break;
            }
        }
    }
    etws_unlock(table);
    return error;
}

ADVAPI ULONG WINAPI ControlTraceW(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties, ULONG code)
{
    ULONG error = control_trace(handle, name, properties, code);
    if (error && error != ERROR_MORE_DATA_)
        SetLastError(error);
    return error;
}

/* an ansi call runs on a wide copy of the properties and answers in the caller's, with the names narrowed. */
static ULONG control_ansi(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *p, ULONG code)
{
    if (!p)
        return ERROR_INVALID_PARAMETER;
    ULONG header;
    ULONG error = check_properties(p, &header);
    if (error)
        return error;
    PWSTR wide_name = name ? AdvAnsiToWide(name) : nullptr;
    if (name && !wide_name)
        return ERROR_NOT_ENOUGH_MEMORY;
    ULONG size = p->Wnode.BufferSize;
    ULONG wide_size = header + 2 * 128 * sizeof(WCHAR) + 2 * 260 * sizeof(WCHAR);
    BYTE *copy = AdvAllocZero(wide_size);
    if (!copy) {
        AdvFree(wide_name);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    EVENT_TRACE_PROPERTIES_ *w = (EVENT_TRACE_PROPERTIES_ *)copy;
    memcpy(copy, p, header);
    w->Wnode.BufferSize = wide_size;
    ULONG original_name = p->LoggerNameOffset, original_file = p->LogFileNameOffset;
    w->LoggerNameOffset = original_name ? header : 0;
    w->LogFileNameOffset = original_file ? header + 128 * sizeof(WCHAR) : 0;
    if (original_file && code == CONTROL_UPDATE) {
        PWSTR file = AdvAnsiToWide((PCSTR)p + original_file);
        if (file) {
            wcscpy((WCHAR *)(copy + w->LogFileNameOffset), file);
            AdvFree(file);
        }
    }
    error = control_trace(handle, wide_name, w, code);
    if (!error || error == ERROR_MORE_DATA_)
        error = copy_back_ansi(p, copy, header, size, original_name, original_file);
    AdvFree(copy);
    AdvFree(wide_name);
    return error;
}

ADVAPI ULONG WINAPI ControlTraceA(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties, ULONG code)
{
    ULONG error = control_ansi(handle, name, properties, code);
    if (error && error != ERROR_MORE_DATA_)
        SetLastError(error);
    return error;
}

ADVAPI ULONG WINAPI StopTraceW(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceW(handle, name, properties, CONTROL_STOP);
}

ADVAPI ULONG WINAPI StopTraceA(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceA(handle, name, properties, CONTROL_STOP);
}

ADVAPI ULONG WINAPI QueryTraceW(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceW(handle, name, properties, CONTROL_QUERY);
}

ADVAPI ULONG WINAPI QueryTraceA(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceA(handle, name, properties, CONTROL_QUERY);
}

ADVAPI ULONG WINAPI UpdateTraceW(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceW(handle, name, properties, CONTROL_UPDATE);
}

ADVAPI ULONG WINAPI UpdateTraceA(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceA(handle, name, properties, CONTROL_UPDATE);
}

ADVAPI ULONG WINAPI FlushTraceW(ULONGLONG handle, PCWSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceW(handle, name, properties, CONTROL_FLUSH);
}

ADVAPI ULONG WINAPI FlushTraceA(ULONGLONG handle, PCSTR name, EVENT_TRACE_PROPERTIES_ *properties)
{
    return ControlTraceA(handle, name, properties, CONTROL_FLUSH);
}

/* each running session answers a query into the next entry of the caller's array. */
static ULONG query_all(EVENT_TRACE_PROPERTIES_ **array, ULONG capacity, PULONG count, BOOL wide)
{
    if (!count || (capacity && (!array || !*array)))
        return ERROR_INVALID_PARAMETER;
    *count = 0;
    ETWS_TABLE *table = etws_table(FALSE);
    ULONG found = 0;
    for (ULONG i = 0; table && i < ETWS_MAX_SESSIONS; i++) {
        EVENT_TRACE_PROPERTIES_ scratch = {};
        EVENT_TRACE_PROPERTIES_ *p;
        if (found >= capacity) {
            scratch.Wnode.BufferSize = PROPERTIES_SIZE;
            p = &scratch;
        } else {
            p = array[found];
        }
        p->Wnode.HistoricalContext = i + ETWS_FIRST_ID;
        ULONG error = wide ? control_trace(p->Wnode.HistoricalContext, nullptr, p, CONTROL_QUERY)
                           : control_ansi(p->Wnode.HistoricalContext, nullptr, p, CONTROL_QUERY);
        if (!error || error == ERROR_MORE_DATA_)
            found++;
    }
    *count = found;
    return capacity < found ? ERROR_MORE_DATA_ : ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI QueryAllTracesW(EVENT_TRACE_PROPERTIES_ **properties, ULONG capacity, PULONG count)
{
    ULONG error = query_all(properties, capacity, count, TRUE);
    if (error && error != ERROR_MORE_DATA_)
        SetLastError(error);
    return error;
}

ADVAPI ULONG WINAPI QueryAllTracesA(EVENT_TRACE_PROPERTIES_ **properties, ULONG capacity, PULONG count)
{
    ULONG error = query_all(properties, capacity, count, FALSE);
    if (error && error != ERROR_MORE_DATA_)
        SetLastError(error);
    return error;
}

/* ------------------------------------------------------------------ enabling providers */

#define CONTROL_DISABLE 0
#define CONTROL_ENABLE 1
#define CONTROL_CAPTURE 2

#define ETWS_FILTER_TYPE_PID 0x80000004u
#define ETWS_FILTER_TYPE_EXECUTABLE_NAME 0x80000008u
#define ETWS_FILTER_TYPE_PACKAGE_ID 0x80000010u
#define ETWS_FILTER_TYPE_PACKAGE_APP_ID 0x80000020u
#define ETWS_FILTER_TYPE_EVENT_ID 0x80000200u
#define ETWS_FILTER_TYPE_STACKWALK 0x80001000u
#define ETWS_FILTER_DESC_LIMIT 64

typedef struct ETWS_FILTER_DESC {
    ULONGLONG Pointer;
    ULONG Size, Type;
} ETWS_FILTER_DESC;

typedef struct ETWS_CAPTURED_FILTERS {
    ETWS_EVENT_ID_FILTER EventIds;
    UCHAR PidCount;
    UCHAR HasPackageFilter;
    ULONG Pids[ETWS_MAX_PIDS];
    WCHAR Executables[ETWS_EXEC_CHARS];
} ETWS_CAPTURED_FILTERS;

static ULONG capture_filters(const ENABLE_TRACE_PARAMETERS_ *parameters, ETWS_CAPTURED_FILTERS *out)
{
    const ETWS_FILTER_DESC *descriptors = parameters->EnableFilterDesc;
    ULONG count = parameters->FilterDescCount;
    if (count > ETWS_FILTER_DESC_LIMIT || (count && !descriptors))
        return ERROR_INVALID_PARAMETER;

    HANDLE process = GetCurrentProcess();
    for (ULONG i = 0; i < count; i++) {
        ETWS_FILTER_DESC descriptor;
        ULONG_PTR offset = i * sizeof(descriptor);
        if ((ULONG_PTR)descriptors > (ULONG_PTR)-1 - offset ||
            !ReadProcessMemory(process, (const void *)((ULONG_PTR)descriptors + offset), &descriptor,
                               sizeof(descriptor), nullptr))
            return ERROR_INVALID_PARAMETER;
        if (descriptor.Type == ETWS_FILTER_TYPE_EVENT_ID) {
            if (out->EventIds.Count || !descriptor.Pointer || descriptor.Pointer > (ULONG_PTR)-1 ||
                descriptor.Size < FIELD_OFFSET(ETWS_EVENT_ID_FILTER, Ids) || descriptor.Size > sizeof(out->EventIds))
                return ERROR_INVALID_PARAMETER;
            ETWS_EVENT_ID_FILTER filter = {};
            if (!ReadProcessMemory(process, (const void *)(ULONG_PTR)descriptor.Pointer, &filter, descriptor.Size, nullptr) ||
                !filter.Count || filter.Count > ETWS_MAX_EVENT_IDS ||
                descriptor.Size != FIELD_OFFSET(ETWS_EVENT_ID_FILTER, Ids) + filter.Count * sizeof(USHORT))
                return ERROR_INVALID_PARAMETER;
            out->EventIds = filter;
        } else if (descriptor.Type == ETWS_FILTER_TYPE_PID) {
            if (out->PidCount || !descriptor.Pointer || descriptor.Pointer > (ULONG_PTR)-1 ||
                !descriptor.Size || (descriptor.Size & 3) || descriptor.Size > sizeof(out->Pids))
                return ERROR_INVALID_PARAMETER;
            ULONG pids[ETWS_MAX_PIDS] = {};
            if (!ReadProcessMemory(process, (const void *)(ULONG_PTR)descriptor.Pointer, pids, descriptor.Size, nullptr))
                return ERROR_INVALID_PARAMETER;
            out->PidCount = (UCHAR)(descriptor.Size / sizeof(ULONG));
            memcpy(out->Pids, pids, descriptor.Size);
        } else if (descriptor.Type == ETWS_FILTER_TYPE_EXECUTABLE_NAME) {
            if (!descriptor.Pointer || descriptor.Pointer > (ULONG_PTR)-1 ||
                descriptor.Size < sizeof(WCHAR) || (descriptor.Size & 1) ||
                descriptor.Size > sizeof(out->Executables))
                return ERROR_INVALID_PARAMETER;
            WCHAR buf[ETWS_EXEC_CHARS] = {};
            if (!ReadProcessMemory(process, (const void *)(ULONG_PTR)descriptor.Pointer, buf, descriptor.Size, nullptr))
                return ERROR_INVALID_PARAMETER;
            ULONG chars = descriptor.Size / sizeof(WCHAR);
            if (chars >= ETWS_EXEC_CHARS)
                chars = ETWS_EXEC_CHARS - 1;
            buf[chars] = 0;
            memcpy(out->Executables, buf, sizeof(out->Executables));
        } else if (descriptor.Type == ETWS_FILTER_TYPE_PACKAGE_ID || descriptor.Type == ETWS_FILTER_TYPE_PACKAGE_APP_ID) {
            if (!descriptor.Pointer || descriptor.Pointer > (ULONG_PTR)-1 ||
                descriptor.Size < sizeof(WCHAR) || (descriptor.Size & 1) || descriptor.Size > 1024)
                return ERROR_INVALID_PARAMETER;
            WCHAR probe[512];
            if (!ReadProcessMemory(process, (const void *)(ULONG_PTR)descriptor.Pointer, probe, descriptor.Size, nullptr))
                return ERROR_INVALID_PARAMETER;
            out->HasPackageFilter = 1;
        } else if (descriptor.Type == ETWS_FILTER_TYPE_STACKWALK) {
            if (!descriptor.Pointer || descriptor.Pointer > (ULONG_PTR)-1 || !descriptor.Size)
                return ERROR_INVALID_PARAMETER;
        }
    }
    return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI EnableTraceEx2(ULONGLONG handle, const GUID *provider, ULONG code, UCHAR level, ULONGLONG any, ULONGLONG all,
                                   ULONG timeout, ENABLE_TRACE_PARAMETERS_ *parameters)
{
    ULONG property = 0;
    ULONG error = ERROR_SUCCESS;
    ETWS_CAPTURED_FILTERS filters = {};
    if (parameters) {
        ENABLE_TRACE_PARAMETERS_ captured = {};
        HANDLE process = GetCurrentProcess();
        SIZE_T prefix = FIELD_OFFSET(ENABLE_TRACE_PARAMETERS_, FilterDescCount);
        if (!ReadProcessMemory(process, parameters, &captured, prefix, nullptr) ||
            captured.ControlFlags || (captured.Version != 1 && captured.Version != 2)) {
            error = ERROR_INVALID_PARAMETER;
        } else {
            property = captured.EnableProperty;
            if (captured.Version == 1 && captured.EnableFilterDesc) {
                captured.FilterDescCount = 1;
                error = capture_filters(&captured, &filters);
            } else if (captured.Version == 2) {
                ULONG_PTR base = (ULONG_PTR)parameters;
                if (base > (ULONG_PTR)-1 - prefix ||
                    !ReadProcessMemory(process, (const void *)(base + prefix), &captured.FilterDescCount,
                                       sizeof(captured.FilterDescCount), nullptr))
                    error = ERROR_INVALID_PARAMETER;
                else
                    error = capture_filters(&captured, &filters);
            }
        }
    }
    if (!error && (code > CONTROL_CAPTURE || !provider))
        error = ERROR_INVALID_PARAMETER;
    ETWS_TABLE *table = error ? nullptr : etws_table(FALSE);
    if (!error && !table)
        error = ERROR_INVALID_HANDLE;
    if (!error) {
        etws_lock(table);
        ETWS_SESSION *s = session_by_handle(table, handle);
        if (!s) {
            error = ERROR_INVALID_HANDLE;
        } else if (!((s->LogFileMode & MODE_PRIVATE_LOGGER) && s->ProcessId == GetCurrentProcessId()) && !may_control()) {
            error = ERROR_ACCESS_DENIED;
        } else {
            ETWS_PROVIDER requested = {
                .Guid = *provider, .Level = level, .MatchAny = any, .MatchAll = all, .Property = property,
                .PidCount = filters.PidCount, .HasPackageFilter = filters.HasPackageFilter,
                .EventIds = filters.EventIds, .Used = TRUE,
            };
            memcpy(requested.Pids, filters.Pids, sizeof(requested.Pids));
            memcpy(requested.Executables, filters.Executables, sizeof(requested.Executables));
            ETWS_PROVIDER *slot = nullptr, *free_slot = nullptr;
            for (ULONG i = 0; i < ETWS_MAX_PROVIDERS; i++) {
                if (s->Providers[i].Used && !memcmp(&s->Providers[i].Guid, &requested.Guid, sizeof(GUID)))
                    slot = &s->Providers[i];
                else if (!s->Providers[i].Used && !free_slot)
                    free_slot = &s->Providers[i];
            }
            if (code == CONTROL_ENABLE && !slot && !free_slot) {
                error = ERROR_NO_SYSTEM_RESOURCES;
            } else {
                KERNEL_TRACE *log = kernel_trace((ULONG)(s - table->Sessions) + ETWS_FIRST_ID, s->Epoch);
                NTSTATUS status = kernel_enable(log, &requested, code);
                /* The old user-only control path also works with older kernels,
                 * reserved kernel providers and callers without channel access. */
                if (!NT_SUCCESS(status) && status != STATUS_NOT_SUPPORTED &&
                    (status != STATUS_ACCESS_DENIED || (log && log->Connection.Channel)))
                    error = RtlNtStatusToDosError(status);
                if (!error) {
                    if (code == CONTROL_CAPTURE) {
                        if (slot)
                            slot->CaptureSeq++;
                    } else if (code == CONTROL_DISABLE) {
                        if (slot)
                            slot->Used = 0;
                    } else {
                        requested.CaptureSeq = slot ? slot->CaptureSeq : 0;
                        *(slot ? slot : free_slot) = requested;
                    }
                    etws_changed(table);
                }
            }
        }
        etws_unlock(table);
    }
    if (error)
        SetLastError(error);
    return error;
}

ADVAPI ULONG WINAPI EnableTrace(ULONG enable, ULONG flags, ULONG level, const GUID *provider, ULONGLONG handle)
{
    return EnableTraceEx2(handle, provider, enable ? CONTROL_ENABLE : CONTROL_DISABLE, (UCHAR)level, flags, 0, 0, nullptr);
}

ADVAPI ULONG WINAPI EnableTraceEx(const GUID *provider, const GUID *source, ULONGLONG handle, ULONG enable, UCHAR level, ULONGLONG any,
                                  ULONGLONG all, ULONG property, PVOID filter)
{
    ENABLE_TRACE_PARAMETERS_ parameters = {1, property, 0, {}, filter, 0};
    if (source)
        parameters.SourceId = *source;
    return EnableTraceEx2(handle, provider, enable ? CONTROL_ENABLE : CONTROL_DISABLE, level, any, all, 0, &parameters);
}

/* the 64 buckets windows hashes a provider guid into, which its lists walk in ascending bucket order. */
static ULONG guid_bucket(const GUID *guid)
{
    const ULONG *d = (const ULONG *)guid;
    return (d[0] ^ d[1] ^ d[2] ^ d[3]) & 0x3Fu;
}

/* EtwpUmglProviders, the providers of the user mode global logger, and the meta providers of the kernel's events. */
static const GUID g_fixed_providers[] = {
    {0xd781ca11, 0x61c0, 0x4387, {0xb8, 0x3d, 0xaf, 0x52, 0xd3, 0xd2, 0xdd, 0x6a}},
    {0xd3de60b2, 0xa663, 0x45d5, {0x98, 0x26, 0xa0, 0xa5, 0x94, 0x9d, 0x2c, 0xb0}},
    {0xc861d0e2, 0xa2c1, 0x4d36, {0x9f, 0x9c, 0x97, 0x0b, 0xab, 0x94, 0x3a, 0x12}},
    {0xbddad2c1, 0x52d1, 0x4aea, {0x94, 0xd6, 0xb3, 0xca, 0x92, 0x36, 0xf6, 0x2e}},
    {0x05867806, 0xc246, 0x43ef, {0xa1, 0x47, 0xe1, 0x7d, 0x2b, 0xdb, 0x14, 0x96}},
    {0x2cb15d1d, 0x5fc1, 0x11d2, {0xab, 0xe1, 0x00, 0xa0, 0xc9, 0x11, 0xf5, 0x18}},
    {0x222962ab, 0x6180, 0x4b88, {0xa8, 0x25, 0x34, 0x6b, 0x75, 0xf2, 0xa2, 0x4a}},
    {0x3ac66736, 0xcc59, 0x4cff, {0x81, 0x15, 0x8d, 0xf5, 0x0e, 0x39, 0x81, 0x6b}},
    {0x42695762, 0xea50, 0x497a, {0x90, 0x68, 0x5c, 0xbb, 0xb3, 0x5e, 0x0b, 0x95}},
    {0x3beef58a, 0x6e0f, 0x445d, {0xb2, 0xa4, 0x37, 0xab, 0x73, 0x7b, 0xd4, 0x7e}},
    {0xfcb9baaf, 0xe529, 0x4980, {0x92, 0xe9, 0xce, 0xd1, 0xa6, 0xaa, 0xdf, 0xdf}},
    {0xfef3a8b6, 0x318d, 0x4b67, {0xa9, 0x6a, 0x3b, 0x0f, 0x6b, 0x8f, 0x18, 0xfe}},
    {0xc6c5265f, 0xeae8, 0x4650, {0xaa, 0xe4, 0x9d, 0x48, 0x60, 0x3d, 0x85, 0x10}},
    {0xbafa072a, 0x918a, 0x4bed, {0xb6, 0x22, 0xbc, 0x15, 0x20, 0x97, 0x09, 0x8f}},
    {0xd4bbee17, 0xb545, 0x4888, {0x85, 0x8b, 0x74, 0x41, 0x69, 0x01, 0x5b, 0x25}},
    {0x3d5c43e3, 0x0f1c, 0x4202, {0xb8, 0x17, 0x17, 0x4c, 0x00, 0x70, 0xdc, 0x79}},
    {0xfbd09363, 0x9e22, 0x4661, {0xb8, 0xbf, 0xe7, 0xa3, 0x4b, 0x53, 0x5b, 0x8c}},
    {0x721ddfd3, 0xdacc, 0x4e1e, {0xb2, 0x6a, 0xa2, 0xcb, 0x31, 0xd4, 0x70, 0x5a}},
    {0x82958ca9, 0xb6cd, 0x47f8, {0xa3, 0xa8, 0x03, 0xae, 0x85, 0xa4, 0xbc, 0x24}},
    {0xfebd7460, 0x3d1d, 0x47eb, {0xaf, 0x49, 0xc9, 0xee, 0xb1, 0xe1, 0x46, 0xf2}},
    {0xc134884a, 0x32d5, 0x4488, {0x80, 0xe5, 0x14, 0xed, 0x7a, 0xbb, 0x82, 0x69}},
    {0x151f55dc, 0x467d, 0x471f, {0x83, 0xb5, 0x5f, 0x88, 0x9d, 0x46, 0xff, 0x66}},
    {0xbfeb0324, 0x1cee, 0x496f, {0xa4, 0x09, 0x2a, 0xc2, 0xb4, 0x8a, 0x63, 0x22}},
    {0x16156bd9, 0xfab4, 0x4cfa, {0xa2, 0x32, 0x89, 0xd1, 0x09, 0x90, 0x58, 0xe3}},
    {0x599a2a76, 0x4d91, 0x4910, {0x9a, 0xc7, 0x7d, 0x33, 0xf2, 0xe9, 0x7a, 0x6c}},
    {0x434286f7, 0x6f1b, 0x45bb, {0xb3, 0x7e, 0x95, 0xf6, 0x23, 0x04, 0x6c, 0x7c}},
    {0x4f061568, 0xe215, 0x499f, {0xab, 0x2e, 0xed, 0xa0, 0xae, 0x89, 0x0a, 0x5b}},
};

static const GUID g_unlisted_provider = {0x3595ab5c, 0x042a, 0x4c8e, {0xb9, 0x42, 0x2d, 0x05, 0x9b, 0xfe, 0xb1, 0xb1}};

typedef struct GUID_ORDER_ITEM {
    GUID Guid;
    ULONG Bucket;
    ULONG Order;
} GUID_ORDER_ITEM;

/* Collects every provider that is registered or enabled, ordered by (bucket asc, newest first). */
static ULONG collect_providers_ordered(GUID *guids, ULONG capacity, BOOL include_fixed, BOOL filter_unlisted)
{
    ETWS_TABLE *table = etws_table(FALSE);
    GUID_ORDER_ITEM items[ETWS_MAX_REGS + ETWS_MAX_SESSIONS * 4];
    ULONG count = 0;
    if (table) {
        etws_lock(table);
        for (ULONG i = 0; i < ETWS_MAX_REGS; i++) {
            const ETWS_REG_ENTRY *re = &table->Regs[i];
            if (!re->Used)
                continue;
            if (filter_unlisted && !memcmp(&re->Guid, &g_unlisted_provider, sizeof(GUID)))
                continue;
            BOOL seen = FALSE;
            for (ULONG k = 0; k < count; k++) {
                if (!memcmp(&items[k].Guid, &re->Guid, sizeof(GUID))) {
                    if (re->Order > items[k].Order)
                        items[k].Order = re->Order;
                    seen = TRUE;
                    break;
                }
            }
            if (!seen && count < RTL_NUMBER_OF(items)) {
                items[count].Guid = re->Guid;
                items[count].Bucket = guid_bucket(&re->Guid);
                items[count].Order = re->Order;
                count++;
            }
        }
        for (ULONG s = 0; s < ETWS_MAX_SESSIONS; s++) {
            if (!table->Sessions[s].Used)
                continue;
            for (ULONG p = 0; p < ETWS_MAX_PROVIDERS; p++) {
                const ETWS_PROVIDER *provider = &table->Sessions[s].Providers[p];
                if (!provider->Used)
                    continue;
                if (filter_unlisted && !memcmp(&provider->Guid, &g_unlisted_provider, sizeof(GUID)))
                    continue;
                BOOL seen = FALSE;
                for (ULONG k = 0; k < count; k++) {
                    if (!memcmp(&items[k].Guid, &provider->Guid, sizeof(GUID))) {
                        seen = TRUE;
                        break;
                    }
                }
                if (!seen && count < RTL_NUMBER_OF(items)) {
                    items[count].Guid = provider->Guid;
                    items[count].Bucket = guid_bucket(&provider->Guid);
                    items[count].Order = s * ETWS_MAX_PROVIDERS + p;
                    count++;
                }
            }
        }
        etws_unlock(table);
    }
    /* Sort by Bucket ascending, Order descending (newest first within a bucket). */
    for (ULONG i = 1; i < count; i++) {
        GUID_ORDER_ITEM key = items[i];
        ULONG j = i;
        while (j > 0 && (items[j - 1].Bucket > key.Bucket ||
                         (items[j - 1].Bucket == key.Bucket && items[j - 1].Order < key.Order))) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = key;
    }
    ULONG out = 0;
    for (ULONG i = 0; i < count; i++) {
        if (out < capacity)
            guids[out] = items[i].Guid;
        out++;
    }
    if (include_fixed) {
        for (ULONG i = 0; i < RTL_NUMBER_OF(g_fixed_providers); i++) {
            if (out < capacity)
                guids[out] = g_fixed_providers[i];
            out++;
        }
    }
    return out;
}

typedef struct TRACE_GUID_PROPERTIES_ {
    GUID Guid;
    ULONG GuidType;
    ULONG LoggerId;
    ULONG EnableLevel;
    ULONG EnableFlags;
    BOOLEAN IsEnable;
} TRACE_GUID_PROPERTIES_;

ADVAPI ULONG WINAPI EnumerateTraceGuids(TRACE_GUID_PROPERTIES_ **properties, ULONG capacity, PULONG registered)
{
    if (!registered || (capacity && (!properties || !*properties))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    GUID guids[ETWS_MAX_REGS + ETWS_MAX_SESSIONS * 4];
    ULONG count = collect_providers_ordered(guids, RTL_NUMBER_OF(guids), FALSE, FALSE);
    ETWS_TABLE *table = etws_table(FALSE);
    for (ULONG i = 0; i < count && i < capacity; i++) {
        memset(properties[i], 0, sizeof(*properties[i]));
        properties[i]->Guid = guids[i];
        if (table) {
            etws_lock(table);
            for (ULONG s = 0; s < ETWS_MAX_SESSIONS && !properties[i]->IsEnable; s++) {
                if (!table->Sessions[s].Used)
                    continue;
                for (ULONG p = 0; p < ETWS_MAX_PROVIDERS; p++) {
                    const ETWS_PROVIDER *prov = &table->Sessions[s].Providers[p];
                    if (prov->Used && !memcmp(&prov->Guid, &guids[i], sizeof(GUID))) {
                        properties[i]->LoggerId = table->Sessions[s].Id;
                        properties[i]->EnableLevel = prov->Level;
                        properties[i]->EnableFlags = (ULONG)prov->MatchAny;
                        properties[i]->IsEnable = TRUE;
                        break;
                    }
                }
            }
            etws_unlock(table);
        }
    }
    *registered = count;
    return capacity < count ? ERROR_MORE_DATA_ : ERROR_SUCCESS;
}

#define INSTANCE_LEGACY_ 1u
#define INSTANCE_PRE_ENABLE_ 2u

static ULONG put_trace_enable_info(BYTE *at, ULONG logger, UCHAR level, ULONG prop, ULONGLONG any, ULONGLONG all, BOOL legacy)
{
    memset(at, 0, 32);
    *(ULONG *)at = 1;
    at[4] = level;
    *(USHORT *)(at + 6) = (USHORT)logger;
    ULONG out_prop = prop;
    if (!(out_prop & ETWS_ENABLE_PROP_IGNORE_KW0))
        out_prop |= ETWS_ENABLE_PROP_ENABLE_KW0;
    *(ULONG *)(at + 8) = legacy ? (prop & ~(ETWS_ENABLE_PROP_IGNORE_KW0 | ETWS_ENABLE_PROP_ENABLE_KW0)) : out_prop;
    *(ULONGLONG *)(at + 16) = any;
    *(ULONGLONG *)(at + 24) = legacy ? 0 : all;
    return 32;
}

ADVAPI ULONG WINAPI EnumerateTraceGuidsEx(ULONG klass, PVOID in, ULONG in_size, PVOID out, ULONG out_size, PULONG returned)
{
    ULONG error = ERROR_SUCCESS;
    if (!returned || (out_size && !out)) {
        error = ERROR_INVALID_PARAMETER;
    } else if (klass == 0) {
        GUID guids[ETWS_MAX_REGS + ETWS_MAX_SESSIONS * 4 + 32];
        ULONG count = collect_providers_ordered(guids, RTL_NUMBER_OF(guids), TRUE, TRUE);
        *returned = count * sizeof(GUID);
        if (out_size < *returned)
            error = ERROR_INSUFFICIENT_BUFFER;
        else
            memcpy(out, guids, *returned);
    } else if (klass == 1) {
        if (!in || in_size < sizeof(GUID)) {
            error = ERROR_INVALID_PARAMETER;
        } else {
            ETWS_TABLE *table = etws_table(FALSE);
            struct {
                ULONG SessionIdx;
                ULONG Logger;
                UCHAR Level;
                ULONG Property;
                ULONGLONG Any, All;
                ETWS_PROVIDER Prov;
                ULONG SessionMode;
                ULONG SessionPid;
            } enables[ETWS_MAX_SESSIONS];
            ETWS_REG_ENTRY regs[64];
            ULONG enable_count = 0, reg_count = 0;
            if (table) {
                etws_lock(table);
                for (ULONG i = 0; i < ETWS_MAX_REGS && reg_count < RTL_NUMBER_OF(regs); i++) {
                    if (table->Regs[i].Used && !memcmp(&table->Regs[i].Guid, in, sizeof(GUID)))
                        regs[reg_count++] = table->Regs[i];
                }
                for (ULONG s = 0; s < ETWS_MAX_SESSIONS && enable_count < RTL_NUMBER_OF(enables); s++) {
                    if (!table->Sessions[s].Used)
                        continue;
                    for (ULONG p = 0; p < ETWS_MAX_PROVIDERS; p++) {
                        const ETWS_PROVIDER *provider = &table->Sessions[s].Providers[p];
                        if (provider->Used && !memcmp(&provider->Guid, in, sizeof(GUID))) {
                            enables[enable_count].SessionIdx = s;
                            enables[enable_count].Logger = table->Sessions[s].Id;
                            enables[enable_count].Level = provider->Level;
                            enables[enable_count].Property = provider->Property;
                            enables[enable_count].Any = provider->MatchAny;
                            enables[enable_count].All = provider->MatchAll;
                            enables[enable_count].Prov = *provider;
                            enables[enable_count].SessionMode = table->Sessions[s].LogFileMode;
                            enables[enable_count].SessionPid = table->Sessions[s].ProcessId;
                            enable_count++;
                        }
                    }
                }
                etws_unlock(table);
            }
            if (!reg_count && !enable_count) {
                error = ERROR_WMI_GUID_NOT_FOUND_;
            } else {
                ULONG max_size = 8 + reg_count * (16 + 32 * enable_count) + (enable_count ? 2 * (16 + 32 * enable_count) : 0);
                BYTE *buf = AdvAllocZero(max_size);
                if (!buf) {
                    error = ERROR_NOT_ENOUGH_MEMORY;
                } else {
                    ULONG at = 8, instances = 0, last = 0;
                    for (ULONG r = 0; r < reg_count; r++) {
                        ULONG start = at, cnt = 0;
                        at += 16;
                        for (ULONG e = 0; e < enable_count; e++) {
                            ETWS_SESSION dummy = {};
                            dummy.LogFileMode = enables[e].SessionMode;
                            dummy.ProcessId = enables[e].SessionPid;
                            if (etws_provider_covers(&dummy, &enables[e].Prov, regs[r].ProcessId, regs[r].Image)) {
                                at += put_trace_enable_info(buf + at, enables[e].Logger, enables[e].Level,
                                                            enables[e].Property, enables[e].Any, enables[e].All, FALSE);
                                cnt++;
                            }
                        }
                        *(ULONG *)(buf + start + 4) = cnt;
                        *(ULONG *)(buf + start + 8) = regs[r].ProcessId;
                        *(ULONG *)(buf + start + 12) = regs[r].IsLegacy ? INSTANCE_LEGACY_ : 0;
                        if (instances++)
                            *(ULONG *)(buf + last) = start - last;
                        last = start;
                    }
                    for (ULONG kind = 0; enable_count && kind < 2; kind++) {
                        ULONG start = at;
                        at += 16;
                        for (ULONG e = 0; e < enable_count; e++)
                            at += put_trace_enable_info(buf + at, enables[e].Logger, enables[e].Level,
                                                        enables[e].Property, enables[e].Any, enables[e].All, kind == 1);
                        *(ULONG *)(buf + start + 4) = enable_count;
                        *(ULONG *)(buf + start + 8) = 0;
                        *(ULONG *)(buf + start + 12) = INSTANCE_PRE_ENABLE_ | (kind ? INSTANCE_LEGACY_ : 0);
                        if (instances++)
                            *(ULONG *)(buf + last) = start - last;
                        last = start;
                    }
                    *(ULONG *)buf = instances;
                    *returned = at;
                    if (out_size < at)
                        error = ERROR_INSUFFICIENT_BUFFER;
                    else
                        memcpy(out, buf, at);
                    AdvFree(buf);
                }
            }
        }
    } else if (klass == 2) {
        *returned = 0;
    } else {
        error = ERROR_INVALID_PARAMETER;
    }
    if (error)
        SetLastError(error);
    return error;
}

/* ------------------------------------------------------------------ information about the tracing machinery */

enum { TraceVersionInfo = 8, TraceProviderBinaryTracking = 15, TraceMaxLoggersQuery = 16, TraceMaxPmcCounterQuery = 19,
       TraceStreamCount = 20, TraceInfoClassMax = 31 };

static BOOLEAN g_binary_tracking;

ADVAPI ULONG WINAPI TraceSetInformation(ULONGLONG handle, ULONG klass, PVOID info, ULONG size)
{
    ULONG error = ERROR_SUCCESS;
    if (klass >= TraceInfoClassMax || klass == 0) {
        error = ERROR_INVALID_PARAMETER;
    } else if (klass == TraceProviderBinaryTracking) {
        if (!info || size != sizeof(BOOLEAN))
            error = ERROR_INVALID_PARAMETER;
        else if (!may_control())
            error = ERROR_ACCESS_DENIED;
        else
            g_binary_tracking = *(BOOLEAN *)info != 0;
    } else if (klass == TraceStreamCount) {
        if (!info || size != sizeof(ULONG) || !*(ULONG *)info)
            error = ERROR_INVALID_PARAMETER;
        else if (!may_control())
            error = ERROR_ACCESS_DENIED;
        else {
            ETWS_TABLE *table = etws_table(FALSE);
            etws_lock(table);
            error = table && session_by_handle(table, handle) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
            etws_unlock(table);
        }
    } else {
        error = ERROR_NOT_SUPPORTED;
    }
    if (error)
        SetLastError(error);
    return error;
}

ADVAPI ULONG WINAPI TraceQueryInformation(ULONGLONG handle, ULONG klass, PVOID info, ULONG size, PULONG returned)
{
    ULONG error = ERROR_SUCCESS, needed = 0;
    switch (klass) {
    case TraceVersionInfo:
        needed = 8;
        break;
    case TraceMaxLoggersQuery:
    case TraceStreamCount:
        needed = sizeof(ULONG);
        break;
    case TraceProviderBinaryTracking:
        needed = sizeof(BOOLEAN);
        break;
    case TraceMaxPmcCounterQuery:
        error = ERROR_NOT_SUPPORTED;
        break;
    default:
        error = klass >= TraceInfoClassMax || klass == 0 ? ERROR_INVALID_PARAMETER : ERROR_NOT_SUPPORTED;
        break;
    }
    if (!error && !info && size)
        error = ERROR_INVALID_PARAMETER;
    if (!error) {
        if (returned)
            *returned = needed;
        if (size < needed) {
            error = ERROR_INSUFFICIENT_BUFFER;
        } else if (klass == TraceVersionInfo) {
            ULONG version[2] = {3, 0};
            memcpy(info, version, sizeof(version));
        } else if (klass == TraceMaxLoggersQuery) {
            *(ULONG *)info = ETWS_MAX_SESSIONS;
        } else if (klass == TraceStreamCount) {
            ETWS_TABLE *table = etws_table(FALSE);
            if (table)
                etws_lock(table);
            BOOL found = table && session_by_handle(table, handle);
            if (table)
                etws_unlock(table);
            if (found)
                *(ULONG *)info = 1;
            else
                error = ERROR_INVALID_HANDLE;
        } else {
            *(BOOLEAN *)info = g_binary_tracking;
        }
    }
    if (error)
        SetLastError(error);
    return error;
}

/* the trace of the last branch records is a feature of the processor's performance monitor. */
ADVAPI ULONG WINAPI TraceConfigureLastBranchRecord(ULONGLONG handle, PVOID a, PVOID b, ULONG c)
{
    (void)handle;
    (void)a;
    (void)b;
    (void)c;
    SetLastError(ERROR_NOT_SUPPORTED);
    return ERROR_NOT_SUPPORTED;
}

/* ------------------------------------------------------------------ who may start sessions for a provider */

#define PROVIDER_ACCESS_KEY L"SYSTEM\\CurrentControlSet\\Control\\WMI\\Security"
#define EVENT_SECURITY_SET_DACL 0
#define EVENT_SECURITY_SET_SACL 1
#define EVENT_SECURITY_ADD_DACL 2
#define EVENT_SECURITY_ADD_SACL 3
#define EVENT_SECURITY_DELETE_DACL 4
#define EVENT_SECURITY_DELETE_SACL 5

ADVAPI BOOL WINAPI AddAccessAllowedAce(PACL acl, DWORD revision, DWORD mask, PSID sid);
ADVAPI BOOL WINAPI AddAccessDeniedAce(PACL acl, DWORD revision, DWORD mask, PSID sid);

static void guid_name(const GUID *g, WCHAR out[40])
{
    _snwprintf(out, 40, L"%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g->Data1, g->Data2, g->Data3, g->Data4[0],
               g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

ADVAPI ULONG WINAPI EventAccessControl(const GUID *guid, ULONG operation, PSID sid, ULONG rights, BOOLEAN allow)
{
    ULONG error = ERROR_SUCCESS;
    if (!guid || !sid || operation > EVENT_SECURITY_ADD_SACL)
        return ERROR_INVALID_PARAMETER;
    if (!may_control())
        return ERROR_ACCESS_DENIED;
    WCHAR name[40];
    guid_name(guid, name);
    BYTE *old = nullptr;
    DWORD old_size = 0;
    HKEY key;
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, PROVIDER_ACCESS_KEY, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr)) {
        DWORD type;
        if (!RegQueryValueExW(key, name, nullptr, &type, nullptr, &old_size) && old_size) {
            old = AdvAlloc(old_size);
            if (old && RegQueryValueExW(key, name, nullptr, &type, old, &old_size))
                old_size = 0;
        }
        DWORD sid_length = AdvSidLength(sid);
        DWORD size = (operation == EVENT_SECURITY_ADD_DACL && old ? old_size : 8) + 8 + sid_length + 8;
        BYTE *acl = AdvAllocZero(size);
        if (acl) {
            RtlCreateAcl((PACL)acl, size, 2);
            /* the new entry first, then the entries that were there. */
            if (allow ? !AddAccessAllowedAce((PACL)acl, 2, rights, sid) : !AddAccessDeniedAce((PACL)acl, 2, rights, sid))
                error = GetLastError();
            if (!error)
                error = RegSetValueExW(key, name, 0, REG_BINARY, acl, ((PACL)acl)->AclSize);
            AdvFree(acl);
        } else {
            error = ERROR_NOT_ENOUGH_MEMORY;
        }
        RegCloseKey(key);
    } else {
        error = ERROR_ACCESS_DENIED;
    }
    AdvFree(old);
    return error;
}

ADVAPI ULONG WINAPI EventAccessQuery(const GUID *guid, PACL acl, PULONG size)
{
    if (!guid || !size)
        return ERROR_INVALID_PARAMETER;
    WCHAR name[40];
    guid_name(guid, name);
    DWORD stored = 0, type;
    HKEY key;
    ULONG error = ERROR_FILE_NOT_FOUND;
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, PROVIDER_ACCESS_KEY, 0, KEY_QUERY_VALUE, &key)) {
        if (!RegQueryValueExW(key, name, nullptr, &type, nullptr, &stored)) {
            if (*size < stored || !acl) {
                *size = stored;
                error = ERROR_INSUFFICIENT_BUFFER;
            } else {
                error = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)acl, &stored);
                *size = stored;
            }
        }
        RegCloseKey(key);
    }
    return error;
}

ADVAPI ULONG WINAPI EventAccessRemove(const GUID *guid)
{
    if (!guid)
        return ERROR_INVALID_PARAMETER;
    if (!may_control())
        return ERROR_ACCESS_DENIED;
    WCHAR name[40];
    guid_name(guid, name);
    HKEY key;
    ULONG error = ERROR_SUCCESS;
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, PROVIDER_ACCESS_KEY, 0, KEY_SET_VALUE, &key)) {
        error = RegDeleteValueW(key, name);
        RegCloseKey(key);
    } else {
        error = ERROR_FILE_NOT_FOUND;
    }
    return error;
}

/* ------------------------------------------------------------------ consumers */

typedef LONGLONG ALIGNED_LONGLONG __attribute__((aligned(8)));

typedef struct TIME_ZONE_INFORMATION_ {
    LONG Bias;
    WCHAR StandardName[32];
    USHORT StandardDate[8];
    LONG StandardBias;
    WCHAR DaylightName[32];
    USHORT DaylightDate[8];
    LONG DaylightBias;
} TIME_ZONE_INFORMATION_;

typedef struct EVENT_TRACE_HEADER_ {
    USHORT Size;
    USHORT FieldTypeFlags;
    UCHAR Type;
    UCHAR Level;
    USHORT Version;
    ULONG ThreadId;
    ULONG ProcessId;
    ALIGNED_LONGLONG TimeStamp;
    GUID Guid;
    ULONG ClientContext;
    ULONG Flags;
} EVENT_TRACE_HEADER_;

typedef struct EVENT_TRACE_ {
    EVENT_TRACE_HEADER_ Header;
    ULONG InstanceId;
    ULONG ParentInstanceId;
    GUID ParentGuid;
    PVOID MofData;
    ULONG MofLength;
    ULONG ClientContext;
} EVENT_TRACE_;

typedef struct TRACE_LOGFILE_HEADER_ {
    ULONG BufferSize;
    ULONG Version;
    ULONG ProviderVersion;
    ULONG NumberOfProcessors;
    ALIGNED_LONGLONG EndTime;
    ULONG TimerResolution;
    ULONG MaximumFileSize;
    ULONG LogFileMode;
    ULONG BuffersWritten;
    GUID LogInstanceGuid;
    PWSTR LoggerName;
    PWSTR LogFileName;
    TIME_ZONE_INFORMATION_ TimeZone;
    ALIGNED_LONGLONG BootTime;
    ALIGNED_LONGLONG PerfFreq;
    ALIGNED_LONGLONG StartTime;
    ULONG ReservedFlags;
    ULONG BuffersLost;
} TRACE_LOGFILE_HEADER_;

typedef struct EVENT_TRACE_LOGFILEW_ {
    PWSTR LogFileName;
    PWSTR LoggerName;
    ALIGNED_LONGLONG CurrentTime;
    ULONG BuffersRead;
    ULONG ProcessTraceMode;
    EVENT_TRACE_ CurrentEvent;
    TRACE_LOGFILE_HEADER_ LogfileHeader;
    PVOID BufferCallback;
    ULONG BufferSize;
    ULONG Filled;
    ULONG EventsLost;
    PVOID EventCallback;
    ULONG IsKernelTrace;
    PVOID Context;
} EVENT_TRACE_LOGFILEW_;

typedef struct EVENT_RECORD_ {
    USHORT Size;
    USHORT HeaderType;
    USHORT Flags;
    USHORT EventProperty;
    ULONG ThreadId;
    ULONG ProcessId;
    ALIGNED_LONGLONG TimeStamp;
    GUID ProviderId;
    USHORT Id;
    UCHAR Version;
    UCHAR Channel;
    UCHAR Level;
    UCHAR Opcode;
    USHORT Task;
    ULONGLONG Keyword __attribute__((aligned(8)));
    ULONGLONG ProcessorTime __attribute__((aligned(8)));
    GUID ActivityId;
    UCHAR ProcessorNumber;
    UCHAR Alignment;
    USHORT LoggerId;
    USHORT ExtendedDataCount;
    USHORT UserDataLength;
    PVOID ExtendedData;
    PVOID UserData;
    PVOID UserContext;
} EVENT_RECORD_;

#define MAX_CONSUMERS 32
#define INVALID_CONSUMER ((ULONGLONG)-1)
#define CONSUMER_TAG 0x4D450000u

typedef struct CONSUMER {
    BOOL Used;
    BOOL Closed;
    BOOL Processing;
    BOOL Done;
    BOOL RealTime;
    BOOL PreferKernel;
    ULONG Mode;
    WCHAR Logger[128];
    WCHAR File[260];
    PVOID RecordCallback;
    PVOID EventCallback;
    PVOID Context;
    PVOID BufferCallback;
    ULONG Session;
    ULONG Epoch;
    ULONGLONG Cursor;
    ULONGLONG KernelSerial, KernelCursor;
    ULONGLONG Start;
    LONGLONG LastTime;
    HANDLE FileHandle;
    ULONG FileBlockSize;
    ULONG FileBlockIndex;
    ULONG FileBlockPos;
    ULONG FileBlockUsed;
    BYTE *FileBlockBuf;
} CONSUMER;

static CONSUMER g_consumers[MAX_CONSUMERS];
static SRWLOCK g_consumer_lock = SRWLOCK_INIT;

static CONSUMER *consumer_of(ULONGLONG handle)
{
    ULONG index = (ULONG)handle - CONSUMER_TAG;
    if ((ULONG)(handle >> 32) || (ULONG)handle < CONSUMER_TAG || index >= MAX_CONSUMERS || !g_consumers[index].Used)
        return nullptr;
    return &g_consumers[index];
}

static ULONGLONG open_failed(ULONG error)
{
    SetLastError(error);
    return INVALID_CONSUMER;
}

static ULONGLONG open_trace(EVENT_TRACE_LOGFILEW_ *logfile)
{
    if (!logfile)
        return open_failed(ERROR_INVALID_PARAMETER);
    BOOL real_time = (logfile->ProcessTraceMode & PROCESS_MODE_REAL_TIME) != 0;
    if (real_time ? !logfile->LoggerName : !logfile->LogFileName)
        return open_failed(real_time ? ERROR_INVALID_NAME : ERROR_INVALID_PARAMETER);
    if (real_time && (logfile->LogFileName && *logfile->LogFileName))
        return open_failed(ERROR_INVALID_PARAMETER);
    ULONG session = 0;
    ULONG epoch = 0;
    ULONGLONG cursor = 0, kernel_serial = 0, kernel_cursor = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
    ETWS_ETL_HEADER etl_hdr = {};
    if (real_time) {
        ETWS_TABLE *table = etws_table(FALSE);
        if (!table)
            return open_failed(ERROR_WMI_INSTANCE_NOT_FOUND_);
        etws_lock(table);
        ETWS_SESSION *s = session_by_name(table, logfile->LoggerName);
        if (s) {
            session = (ULONG)(s - table->Sessions) + ETWS_FIRST_ID;
            epoch = s->Epoch;
            cursor = s->Write;
            KERNEL_TRACE *log = kernel_trace(session, epoch);
            if (log && (log->Mode & MODE_REAL_TIME) && !_wcsicmp(log->Name, logfile->LoggerName) && may_control()) {
                kernel_serial = log->Serial;
                if (log->Connection.View)
                    kernel_cursor = __atomic_load_n(&kernel_view(log)->Published, __ATOMIC_ACQUIRE);
            }
        }
        etws_unlock(table);
        if (!s)
            return open_failed(ERROR_WMI_INSTANCE_NOT_FOUND_);
    } else {
        file = CreateFileW(logfile->LogFileName, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return open_failed(GetLastError());
        DWORD read = 0;
        if (!ReadFile(file, &etl_hdr, sizeof(etl_hdr), &read, nullptr) || read != sizeof(etl_hdr) ||
            memcmp(etl_hdr.Magic, "MIMEETL2", 8) || etl_hdr.BufferSize < 4 || etl_hdr.BufferSize > 1024) {
            CloseHandle(file);
            return open_failed(ERROR_BAD_FORMAT);
        }
    }
    AcquireSRWLockExclusive(&g_consumer_lock);
    ULONG index = 0;
    while (index < MAX_CONSUMERS && g_consumers[index].Used)
        index++;
    if (index == MAX_CONSUMERS) {
        ReleaseSRWLockExclusive(&g_consumer_lock);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
        return open_failed(ERROR_NO_SYSTEM_RESOURCES);
    }
    CONSUMER *c = &g_consumers[index];
    memset(c, 0, sizeof(*c));
    c->Used = TRUE;
    c->RealTime = real_time;
    c->Mode = logfile->ProcessTraceMode;
    if (real_time)
        _snwprintf(c->Logger, RTL_NUMBER_OF(c->Logger), L"%ls", logfile->LoggerName);
    else
        _snwprintf(c->File, RTL_NUMBER_OF(c->File), L"%ls", logfile->LogFileName);
    c->RecordCallback = (logfile->ProcessTraceMode & PROCESS_MODE_EVENT_RECORD) ? logfile->EventCallback : nullptr;
    c->EventCallback = (logfile->ProcessTraceMode & PROCESS_MODE_EVENT_RECORD) ? nullptr : logfile->EventCallback;
    c->BufferCallback = logfile->BufferCallback;
    c->Context = logfile->Context;
    c->Session = session;
    c->Epoch = epoch;
    c->Cursor = cursor;
    c->KernelSerial = kernel_serial;
    c->KernelCursor = kernel_cursor;
    c->FileHandle = file;
    c->FileBlockSize = real_time ? 0 : etl_hdr.BufferSize * 1024;
    c->FileBlockIndex = 1;
    ReleaseSRWLockExclusive(&g_consumer_lock);
    memset(&logfile->LogfileHeader, 0, sizeof(logfile->LogfileHeader));
    if (!real_time) {
        logfile->LogfileHeader.BufferSize = etl_hdr.BufferSize * 1024;
        logfile->LogfileHeader.NumberOfProcessors = default_processors();
        logfile->LogfileHeader.MaximumFileSize = etl_hdr.MaximumFileSize;
        logfile->LogfileHeader.LogFileMode = etl_hdr.LogFileMode;
        logfile->LogfileHeader.BuffersWritten = etl_hdr.FileBuffers;
        logfile->LogfileHeader.LogInstanceGuid = etl_hdr.Guid;
        logfile->LogfileHeader.StartTime = etl_hdr.StartTime;
        logfile->LogfileHeader.EndTime = etl_hdr.EndTime;
        logfile->LogfileHeader.ReservedFlags = etl_hdr.ClockType;
    }
    logfile->IsKernelTrace = 0;
    return (ULONGLONG)(CONSUMER_TAG + index);
}

ADVAPI ULONGLONG WINAPI OpenTraceW(EVENT_TRACE_LOGFILEW_ *logfile)
{
    return open_trace(logfile);
}

/* the ansi record has the same fields with the two names as ansi strings. */
ADVAPI ULONGLONG WINAPI OpenTraceA(EVENT_TRACE_LOGFILEW_ *logfile)
{
    if (!logfile)
        return open_failed(ERROR_INVALID_PARAMETER);
    EVENT_TRACE_LOGFILEW_ wide = *logfile;
    PWSTR file = logfile->LogFileName ? AdvAnsiToWide((PCSTR)logfile->LogFileName) : nullptr;
    PWSTR logger = logfile->LoggerName ? AdvAnsiToWide((PCSTR)logfile->LoggerName) : nullptr;
    wide.LogFileName = file;
    wide.LoggerName = logger;
    ULONGLONG handle = open_trace(&wide);
    DWORD error = GetLastError();
    AdvFree(file);
    AdvFree(logger);
    logfile->LogfileHeader = wide.LogfileHeader;
    SetLastError(error);
    return handle;
}

static BOOL next_kernel_event(CONSUMER *c, BYTE **buffer, ULONG *capacity, BOOL *finished)
{
    KERNEL_TRACE *log = kernel_trace(c->Session, c->Epoch);
    if (!log || log->Serial != c->KernelSerial || !log->Connection.View)
        return FALSE;
    const ETWKM_VIEW *view = kernel_view(log);
    ULONGLONG published = __atomic_load_n(&view->Published, __ATOMIC_ACQUIRE);
    if (c->KernelCursor >= published)
        return FALSE;
    ULONGLONG limit = published;
    if (!*finished && log->FlushTimer) {
        if (published > log->Flushed) {
            ULONGLONG now = GetTickCount64();
            if (!log->BatchStart)
                log->BatchStart = now + 1;
            if (now + 1 - log->BatchStart >= (ULONGLONG)log->FlushTimer * 2000) {
                log->Flushed = published;
                log->BatchStart = 0;
            }
        }
        limit = log->Flushed;
    }
    if (c->KernelCursor >= limit)
        return FALSE;
    if (*capacity < ETWKM_MAX_RECORD) {
        BYTE *memory = AdvAlloc(ETWKM_MAX_RECORD);
        if (!memory) {
            c->KernelCursor = limit;
            return FALSE;
        }
        AdvFree(*buffer);
        *buffer = memory;
        *capacity = ETWKM_MAX_RECORD;
    }
    while (c->KernelCursor < limit) {
        if (kernel_record(view, limit, &c->KernelCursor, *buffer)) {
            *finished = FALSE;
            return TRUE;
        }
    }
    return FALSE;
}

/* takes the next event of a consumer into a buffer of the caller's, or says there is none. */
static BOOL next_event(CONSUMER *c, BYTE **buffer, ULONG *capacity, BOOL *finished)
{
    *finished = FALSE;
    if (c->RealTime) {
        ETWS_TABLE *table = etws_table(FALSE);
        if (!table) {
            *finished = TRUE;
            return FALSE;
        }
        etws_lock(table);
        ULONG slot_idx = c->Session - ETWS_FIRST_ID;
        ETWS_SESSION *s = (c->Session >= ETWS_FIRST_ID && slot_idx < ETWS_MAX_SESSIONS) ? &table->Sessions[slot_idx] : nullptr;
        BOOL got = FALSE;
        if (!s || s->Epoch != c->Epoch) {
            *finished = TRUE;
        } else {
            if (c->KernelSerial && c->PreferKernel) {
                c->PreferKernel = FALSE;
                if (next_kernel_event(c, buffer, capacity, finished)) {
                    etws_unlock(table);
                    return TRUE;
                }
            }
            if (s->FlushTimer && !s->Stopped && s->PendingFirstTime) {
                LARGE_INTEGER now = {};
                NtQuerySystemTime(&now);
                if (now.QuadPart - s->PendingFirstTime >= (LONGLONG)s->FlushTimer * 2LL * 10000000LL) {
                    s->FlushedWrite = s->Write;
                    s->PendingFirstTime = 0;
                }
            }
            ULONGLONG limit = (!s->Used || s->Stopped || !s->FlushTimer) ? s->Write : s->FlushedWrite;
            if (c->Cursor < s->Floor) {
                c->Cursor = s->Floor;
                s->RealTimeBuffersLost++;
            }
            while (c->Cursor < limit && !got) {
                const ETWS_RECORD *record = (const ETWS_RECORD *)&s->Ring[c->Cursor % ETWS_RING];
                ULONG length = record->Length;
                ULONG remaining = ETWS_RING - (ULONG)(c->Cursor % ETWS_RING);
                if (length < 8 || (length & 7) || length > remaining ||
                    length > limit - c->Cursor || (record->Kind != 1 && record->Kind != 2) ||
                    (record->Kind == 1 && (length < sizeof(*record) || record->PayloadSize > length - sizeof(*record)))) {
                    c->Cursor = limit;
                    s->RealTimeBuffersLost++;
                    break;
                }
                if (record->Kind == 1) {
                    if (length > *capacity) {
                        AdvFree(*buffer);
                        *buffer = AdvAlloc(length);
                        *capacity = *buffer ? length : 0;
                    }
                    if (*buffer) {
                        memcpy(*buffer, record, length);
                        got = TRUE;
                    }
                }
                c->Cursor += length;
            }
            if (!got && !s->Used && c->Cursor >= s->Write)
                *finished = TRUE;
            if (c->KernelSerial) {
                if (got)
                    c->PreferKernel = TRUE;
                else
                    got = next_kernel_event(c, buffer, capacity, finished);
            }
        }
        etws_unlock(table);
        return got;
    }
    if (!c->FileBlockBuf && c->FileBlockSize)
        c->FileBlockBuf = AdvAlloc(c->FileBlockSize);
    if (!c->FileBlockBuf) {
        *finished = TRUE;
        return FALSE;
    }
    for (;;) {
        if (c->FileBlockPos >= c->FileBlockUsed) {
            LARGE_INTEGER at = {.QuadPart = (LONGLONG)c->FileBlockIndex * (LONGLONG)c->FileBlockSize};
            DWORD read = 0;
            if (!SetFilePointerEx(c->FileHandle, at, nullptr, FILE_BEGIN) ||
                !ReadFile(c->FileHandle, c->FileBlockBuf, c->FileBlockSize, &read, nullptr) ||
                read < sizeof(ETWS_BLOCK_HDR)) {
                *finished = TRUE;
                return FALSE;
            }
            const ETWS_BLOCK_HDR *bh = (const ETWS_BLOCK_HDR *)c->FileBlockBuf;
            c->FileBlockIndex++;
            if (bh->Magic != ETWS_BLOCK_MAGIC || bh->UsedBytes < sizeof(ETWS_BLOCK_HDR) || bh->UsedBytes > read)
                continue;
            c->FileBlockPos = sizeof(ETWS_BLOCK_HDR);
            c->FileBlockUsed = bh->UsedBytes;
        }
        if (c->FileBlockPos + sizeof(ETWS_RECORD) > c->FileBlockUsed) {
            c->FileBlockPos = c->FileBlockUsed;
            continue;
        }
        const ETWS_RECORD *r = (const ETWS_RECORD *)(c->FileBlockBuf + c->FileBlockPos);
        if (r->Length < sizeof(ETWS_RECORD) || (r->Length & 7) ||
            c->FileBlockPos + r->Length > c->FileBlockUsed ||
            r->PayloadSize > r->Length - sizeof(ETWS_RECORD)) {
            c->FileBlockPos = c->FileBlockUsed;
            continue;
        }
        if (r->Length > *capacity) {
            AdvFree(*buffer);
            *buffer = AdvAlloc(r->Length);
            *capacity = *buffer ? r->Length : 0;
        }
        if (!*buffer)
            return FALSE;
        memcpy(*buffer, r, r->Length);
        c->FileBlockPos += r->Length;
        return TRUE;
    }
}

static void deliver_event(CONSUMER *c, const ETWS_RECORD *r)
{
    const BYTE *payload = (const BYTE *)r + sizeof(*r);
    if (c->RecordCallback) {
        struct {
            USHORT Reserved, Type, Linkage, Size;
            ULONGLONG Address;
        } related = {.Type = 1, .Size = sizeof(GUID), .Address = (ULONG_PTR)&r->Related};
        EVENT_RECORD_ event = {};
        event.Size = 80; /* sizeof(EVENT_HEADER), not sizeof(EVENT_RECORD) */
        event.Flags = r->Reserved == 0x20 || r->Reserved == 0x40 ? (USHORT)r->Reserved
                                                               : sizeof(PVOID) == 8 ? 0x40 : 0x20;
        event.ThreadId = r->ThreadId;
        event.ProcessId = r->ProcessId;
        event.TimeStamp = r->Time;
        event.ProviderId = r->Provider;
        event.Id = r->Id;
        event.Version = r->Version;
        event.Channel = r->Channel;
        event.Level = r->Level;
        event.Opcode = r->Opcode;
        event.Task = r->Task;
        event.Keyword = r->Keyword;
        event.ActivityId = r->Activity;
        event.LoggerId = (USHORT)c->Session;
        if (r->Reserved == ETWKM_RECORD_RELATED) {
            event.Flags = 0x41; /* EVENT_HEADER_FLAG_64_BIT_HEADER | EVENT_HEADER_FLAG_EXTENDED_INFO */
            event.ExtendedDataCount = 1;
            event.ExtendedData = &related;
        }
        event.UserDataLength = (USHORT)r->PayloadSize;
        event.UserData = (PVOID)payload;
        event.UserContext = c->Context;
        ((void(WINAPI *)(EVENT_RECORD_ *))c->RecordCallback)(&event);
    } else if (c->EventCallback) {
        EVENT_TRACE_ event = {};
        event.Header.Size = sizeof(event);
        event.Header.Type = r->Opcode;
        event.Header.Level = r->Level;
        event.Header.Version = r->Version;
        event.Header.ThreadId = r->ThreadId;
        event.Header.ProcessId = r->ProcessId;
        event.Header.TimeStamp = r->Time;
        event.Header.Guid = r->Provider;
        event.MofData = (PVOID)payload;
        event.MofLength = r->PayloadSize;
        event.ClientContext = (ULONG)(ULONG_PTR)c->Context;
        ((void(WINAPI *)(EVENT_TRACE_ *))c->EventCallback)(&event);
    }
}

ADVAPI ULONG WINAPI ProcessTrace(PULONGLONG handles, ULONG count, LPFILETIME start, LPFILETIME end)
{
    if (!handles || !count || count > MAX_CONSUMERS) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    CONSUMER *list[MAX_CONSUMERS];
    AcquireSRWLockExclusive(&g_consumer_lock);
    ULONG error = ERROR_SUCCESS;
    for (ULONG i = 0; i < count && !error; i++) {
        list[i] = consumer_of(handles[i]);
        if (!list[i])
            error = ERROR_INVALID_HANDLE;
        else if (list[i]->Processing || (!list[i]->RecordCallback && !list[i]->EventCallback))
            error = ERROR_INVALID_PARAMETER;
    }
    for (ULONG i = 0; i < count && !error; i++)
        list[i]->Processing = TRUE, list[i]->Done = FALSE;
    ReleaseSRWLockExclusive(&g_consumer_lock);
    if (error) {
        SetLastError(error);
        return error;
    }
    BYTE *buffer = nullptr;
    ULONG capacity = 0;
    BOOL cancelled = FALSE;
    for (;;) {
        BOOL any = FALSE, active = FALSE;
        for (ULONG i = 0; i < count; i++) {
            CONSUMER *c = list[i];
            if (c->Done)
                continue;
            if (c->Closed) {
                c->Done = cancelled = TRUE;
                continue;
            }
            BOOL finished;
            while (next_event(c, &buffer, &capacity, &finished)) {
                any = TRUE;
                const ETWS_RECORD *r = (const ETWS_RECORD *)buffer;
                FILETIME time = {(DWORD)r->Time, (DWORD)(r->Time >> 32)};
                if ((start && CompareFileTime(&time, start) < 0) || (end && CompareFileTime(&time, end) > 0))
                    continue;
                deliver_event(c, r);
                if (c->Closed)
                    break;
            }
            if (finished)
                c->Done = TRUE;
            else
                active = TRUE;
        }
        if (!active)
            break;
        if (!any) {
            LARGE_INTEGER interval;
            interval.QuadPart = -100000;
            NtDelayExecution(FALSE, &interval);
        }
    }
    AdvFree(buffer);
    AcquireSRWLockExclusive(&g_consumer_lock);
    for (ULONG i = 0; i < count; i++) {
        list[i]->Processing = FALSE;
        if (list[i]->Closed) {
            if (list[i]->FileHandle != INVALID_HANDLE_VALUE && list[i]->FileHandle)
                CloseHandle(list[i]->FileHandle);
            AdvFree(list[i]->FileBlockBuf);
            list[i]->FileBlockBuf = nullptr;
            list[i]->Used = FALSE;
            cancelled = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&g_consumer_lock);
    return cancelled ? ERROR_CANCELLED_ : ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI CloseTrace(ULONGLONG handle)
{
    AcquireSRWLockExclusive(&g_consumer_lock);
    CONSUMER *c = consumer_of(handle);
    ULONG error = ERROR_SUCCESS;
    if (!c) {
        error = ERROR_INVALID_HANDLE;
    } else if (c->Processing) {
        c->Closed = TRUE;
        error = ERROR_CTX_CLOSE_PENDING_;
    } else {
        if (c->FileHandle != INVALID_HANDLE_VALUE && c->FileHandle)
            CloseHandle(c->FileHandle);
        AdvFree(c->FileBlockBuf);
        c->FileBlockBuf = nullptr;
        c->Used = FALSE;
    }
    ReleaseSRWLockExclusive(&g_consumer_lock);
    if (error)
        SetLastError(error);
    return error;
}

/* the partition a consumer reads from: the default one, which has no parent. */
ADVAPI ULONG WINAPI QueryTraceProcessingHandle(ULONGLONG handle, ULONG klass, PVOID in, ULONG in_size, PVOID out, ULONG out_size,
                                               PULONG returned)
{
    ULONG error = ERROR_SUCCESS;
    (void)in;
    (void)in_size;
    AcquireSRWLockShared(&g_consumer_lock);
    BOOL valid = consumer_of(handle) != nullptr;
    ReleaseSRWLockShared(&g_consumer_lock);
    if (!valid)
        error = ERROR_INVALID_HANDLE;
    else if (klass != 1 || !returned)
        error = ERROR_INVALID_PARAMETER;
    else {
        *returned = 48;
        if (out_size < 48 || !out)
            error = ERROR_INSUFFICIENT_BUFFER;
        else
            memset(out, 0, 48);
    }
    if (error)
        SetLastError(error);
    return error;
}

/* the callbacks of the guids of old style events. */
static struct {
    GUID Guid;
    PVOID Callback;
} g_callbacks[16];

ADVAPI ULONG WINAPI SetTraceCallback(const GUID *guid, PVOID callback)
{
    if (!guid || !callback) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    ULONG slot = RTL_NUMBER_OF(g_callbacks);
    AcquireSRWLockExclusive(&g_consumer_lock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_callbacks); i++) {
        if (g_callbacks[i].Callback && !memcmp(&g_callbacks[i].Guid, guid, sizeof(GUID))) {
            slot = i;
            break;
        }
        if (!g_callbacks[i].Callback && slot == RTL_NUMBER_OF(g_callbacks))
            slot = i;
    }
    if (slot < RTL_NUMBER_OF(g_callbacks)) {
        g_callbacks[slot].Guid = *guid;
        g_callbacks[slot].Callback = callback;
    }
    ReleaseSRWLockExclusive(&g_consumer_lock);
    if (slot == RTL_NUMBER_OF(g_callbacks)) {
        SetLastError(ERROR_NO_SYSTEM_RESOURCES);
        return ERROR_NO_SYSTEM_RESOURCES;
    }
    return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI RemoveTraceCallback(const GUID *guid)
{
    if (!guid) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }
    ULONG error = ERROR_WMI_INSTANCE_NOT_FOUND_;
    AcquireSRWLockExclusive(&g_consumer_lock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_callbacks); i++)
        if (g_callbacks[i].Callback && !memcmp(&g_callbacks[i].Guid, guid, sizeof(GUID))) {
            g_callbacks[i].Callback = nullptr;
            error = ERROR_SUCCESS;
        }
    ReleaseSRWLockExclusive(&g_consumer_lock);
    if (error)
        SetLastError(error);
    return error;
}

/* the buffers of a consumer that reads buffers it is given are the buffers of windows' logs. */
ADVAPI ULONG WINAPI ProcessTraceAddBufferToBufferStream(PVOID a, PVOID b, ULONG c, PVOID d, ULONG e)
{
    (void)b;
    (void)c;
    (void)d;
    (void)e;
    SetLastError(a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

ADVAPI ULONG WINAPI ProcessTraceBufferIncrementReference(PVOID a, PVOID b)
{
    (void)b;
    SetLastError(a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

ADVAPI ULONG WINAPI ProcessTraceBufferDecrementReference(PVOID a)
{
    SetLastError(a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return a ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}
