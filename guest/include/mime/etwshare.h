/*
 * the table of event tracing sessions that the processes of the machine share. windows keeps sessions in the kernel,
 * with loggers that fill buffers and provider registrations that the kernel enables. mime keeps them in a named
 * section: advapi32 starts, controls and reads sessions, ntdll registers providers, watches for enable updates, and
 * writes events to every session that enables them (filtering by PID, executable name, package, level, keywords, and
 * event ID). real-time sessions batch by 2*FlushTimer when FlushTimer > 0, and file sessions write fixed BufferSize
 * blocks with append, circular wrap, and %d rollover support.
 */
#ifndef MIME_ETWSHARE_H
#define MIME_ETWSHARE_H

#include <mime/ntapi.h>

#include <mime/etwlayout.h>

static ETWS_TABLE *g_etws_table;

/* maps the table, creating the section when this is the first process to ask and the caller wants one.
 * SYSTEM creates EtwSessionsV3 first (e.g. services.exe UBPM), so grant Everyone map-read/map-write/query
 * while retaining full control for SYSTEM; trace control rights remain enforced by may_control() in advapi32. */
static inline ETWS_TABLE *etws_table(BOOLEAN create)
{
    if (g_etws_table)
        return g_etws_table;
    static const UCHAR etws_sd[92] = {
        /* SECURITY_DESCRIPTOR_RELATIVE: Revision=1, Control=SE_SELF_RELATIVE|SE_DACL_PRESENT (0x8004), Dacl=20 */
        0x01, 0x00, 0x04, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x14, 0x00, 0x00, 0x00,
        /* ACL: Revision=2, Size=72 (8 + 20 + 24 + 20), AceCount=3 */
        0x02, 0x00, 0x48, 0x00, 0x03, 0x00, 0x00, 0x00,
        /* ACE 0: ALLOW, Size=20, Mask=SECTION_ALL_ACCESS (0x000F001F), SID=S-1-5-18 (SYSTEM) */
        0x00, 0x00, 0x14, 0x00, 0x1F, 0x00, 0x0F, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
        0x12, 0x00, 0x00, 0x00,
        /* ACE 1: ALLOW, Size=24, Mask=SECTION_ALL_ACCESS (0x000F001F), SID=S-1-5-32-544 (Administrators) */
        0x00, 0x00, 0x18, 0x00, 0x1F, 0x00, 0x0F, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
        0x20, 0x00, 0x00, 0x00, 0x20, 0x02, 0x00, 0x00,
        /* ACE 2: ALLOW, Size=20, Mask=SECTION_QUERY|MAP_WRITE|MAP_READ (0x00000007), SID=S-1-1-0 (Everyone) */
        0x00, 0x00, 0x14, 0x00, 0x07, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x00,
    };
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    RtlInitUnicodeString(&name, L"\\BaseNamedObjects\\EtwSessionsV3");
    InitializeObjectAttributes(&attributes, &name, OBJ_OPENIF, nullptr, create ? (PVOID)etws_sd : nullptr);
    LARGE_INTEGER size;
    size.QuadPart = sizeof(ETWS_TABLE);
    HANDLE section;
    if (create ? !NT_SUCCESS(NtCreateSection(&section, 0x0007 /* SECTION_QUERY | SECTION_MAP_WRITE | SECTION_MAP_READ */,
                                             &attributes, &size, PAGE_READWRITE, SEC_COMMIT, nullptr))
               : !NT_SUCCESS(NtOpenSection(&section, 0x0007 /* SECTION_QUERY | SECTION_MAP_WRITE | SECTION_MAP_READ */,
                                           &attributes)))
        return nullptr;
    PVOID base = nullptr;
    SIZE_T view = 0;
    NTSTATUS status = NtMapViewOfSection(section, NtCurrentProcess(), &base, 0, 0, nullptr, &view, ViewShare, 0, PAGE_READWRITE);
    NtClose(section);
    if (!NT_SUCCESS(status))
        return nullptr;
    ETWS_TABLE *table = base;
    if (view < sizeof(*table)) {
        NtUnmapViewOfSection(NtCurrentProcess(), base);
        return nullptr;
    }
    LONG magic = __sync_val_compare_and_swap((volatile LONG *)&table->Magic, 0, ETWS_MAGIC);
    if (magic && magic != ETWS_MAGIC) {
        NtUnmapViewOfSection(NtCurrentProcess(), base);
        return nullptr;
    }
    PVOID previous = __sync_val_compare_and_swap((PVOID volatile *)&g_etws_table, (PVOID)nullptr, (PVOID)table);
    if (previous) {
        NtUnmapViewOfSection(NtCurrentProcess(), base);
        return previous;
    }
    return table;
}

static inline void etws_lock(ETWS_TABLE *table)
{
    while (__sync_val_compare_and_swap(&table->Lock, 0, 1))
        NtYieldExecution();
}

static inline void etws_unlock(ETWS_TABLE *table)
{
    __sync_lock_release(&table->Lock);
}

static inline void etws_changed(ETWS_TABLE *table)
{
    __sync_fetch_and_add(&table->Generation, 1);
}

static inline void etws_current_image(WCHAR out[ETWS_IMAGE_CHARS])
{
    out[0] = 0;
    PEB *peb = NtCurrentPeb();
    if (!peb || !peb->ProcessParameters || !peb->ProcessParameters->ImagePathName.Buffer)
        return;
    const WCHAR *buf = peb->ProcessParameters->ImagePathName.Buffer;
    ULONG chars = peb->ProcessParameters->ImagePathName.Length / sizeof(WCHAR);
    ULONG start = chars;
    while (start && buf[start - 1] != '\\' && buf[start - 1] != '/')
        start--;
    ULONG n = 0;
    while (start + n < chars && n + 1 < ETWS_IMAGE_CHARS) {
        out[n] = buf[start + n];
        n++;
    }
    out[n] = 0;
}

static inline BOOLEAN etws_provider_covers(const ETWS_SESSION *session, const ETWS_PROVIDER *provider,
                                           ULONG pid, const WCHAR *image)
{
    if ((session->LogFileMode & ETWS_MODE_PRIVATE_LOGGER) && session->ProcessId != pid)
        return FALSE;
    if (provider->HasPackageFilter)
        return FALSE;
    if (provider->Executables[0] && !etws_names_hold(provider->Executables, image))
        return FALSE;
    if (provider->PidCount) {
        for (ULONG i = 0; i < provider->PidCount && i < ETWS_MAX_PIDS; i++)
            if (provider->Pids[i] == pid)
                return TRUE;
        return FALSE;
    }
    return TRUE;
}

/* what the running sessions ask of a provider for this process: enabled, level, keywords, capture seq. */
static inline BOOLEAN etws_provider_state_ex(ETWS_TABLE *table, const GUID *guid, ULONG pid, const WCHAR *image,
                                             UCHAR *level, ULONGLONG *any, ULONGLONG *all, ULONG *capture_seq)
{
    BOOLEAN enabled = FALSE;
    *level = 0;
    *any = 0;
    *all = 0;
    if (capture_seq)
        *capture_seq = 0;
    etws_lock(table);
    for (ULONG s = 0; s < ETWS_MAX_SESSIONS; s++) {
        ETWS_SESSION *session = &table->Sessions[s];
        if (!session->Used)
            continue;
        for (ULONG p = 0; p < ETWS_MAX_PROVIDERS; p++) {
            ETWS_PROVIDER *provider = &session->Providers[p];
            if (!provider->Used || memcmp(&provider->Guid, guid, sizeof(GUID)))
                continue;
            if (!etws_provider_covers(session, provider, pid, image))
                continue;
            if (!enabled)
                *level = provider->Level;
            else if (!*level || !provider->Level)
                *level = 0;
            else if (provider->Level > *level)
                *level = provider->Level;
            *any |= provider->MatchAny;
            *all = enabled ? (*all & provider->MatchAll) : provider->MatchAll;
            if (capture_seq)
                *capture_seq += provider->CaptureSeq;
            enabled = TRUE;
        }
    }
    etws_unlock(table);
    return enabled;
}

static inline BOOLEAN etws_provider_state(ETWS_TABLE *table, const GUID *guid, UCHAR *level, ULONGLONG *any, ULONGLONG *all)
{
    WCHAR image[ETWS_IMAGE_CHARS];
    etws_current_image(image);
    return etws_provider_state_ex(table, guid, (ULONG)(ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess, image,
                                  level, any, all, nullptr);
}

/* ------------------------------------------------------------------ shared ETL file helpers (NT syscalls) */

static inline void etws_expand_file_name(ETWS_SESSION *s)
{
    ULONG n = 0;
    for (ULONG i = 0; s->File[i] && n + 14 < RTL_NUMBER_OF(s->CurrentFile); i++) {
        if ((s->LogFileMode & ETWS_MODE_NEWFILE) && s->File[i] == '%' && s->File[i + 1] == 'd') {
            WCHAR digits[12];
            int k = 0;
            for (ULONG v = s->FileCounter ? s->FileCounter : 1; v || !k; v /= 10)
                digits[k++] = (WCHAR)('0' + v % 10);
            while (k)
                s->CurrentFile[n++] = digits[--k];
            i++;
            continue;
        }
        s->CurrentFile[n++] = s->File[i];
    }
    s->CurrentFile[n] = 0;
}

static inline NTSTATUS etws_write_file_header_handle_nt(const ETWS_SESSION *s, HANDLE file, ULONG buffer_size,
                                                         LONGLONG end_time)
{
    if (buffer_size < 4 || buffer_size > 1024)
        return STATUS_INVALID_PARAMETER;
    ULONG buf_bytes = buffer_size * 1024;
    BYTE *page = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, HEAP_ZERO_MEMORY, buf_bytes);
    if (!page)
        return STATUS_NO_MEMORY;
    ETWS_ETL_HEADER *h = (ETWS_ETL_HEADER *)page;
    memcpy(h->Magic, "MIMEETL2", 8);
    h->BufferSize = buffer_size;
    h->LogFileMode = s->Appended ? s->HeaderMode : s->LogFileMode;
    h->MaximumFileSize = s->Appended ? s->HeaderMax : s->MaximumFileSize;
    h->ClockType = s->Appended ? s->HeaderClock : s->ClockType;
    h->FileBuffers = s->FileBuffers ? s->FileBuffers : 1;
    h->StartTime = s->Appended ? s->HeaderStart : s->StartTime;
    h->EndTime = end_time;
    h->Guid = s->Guid;
    for (ULONG i = 0; i + 1 < 128 && s->Name[i]; i++)
        h->Name[i] = s->Name[i];

    IO_STATUS_BLOCK io;
    LARGE_INTEGER at = {};
    NTSTATUS status = NtWriteFile(file, nullptr, nullptr, nullptr, &io, page, buf_bytes, &at, nullptr);
    RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, page);
    return NT_SUCCESS(status) && io.Information != buf_bytes ? STATUS_UNSUCCESSFUL : status;
}

static inline NTSTATUS etws_write_file_header_nt(const ETWS_SESSION *s, BOOLEAN create_new, LONGLONG end_time)
{
    if (!s->CurrentFile[0])
        return STATUS_SUCCESS;
    UNICODE_STRING nt;
    if (!RtlDosPathNameToNtPathName_U(s->CurrentFile, &nt, nullptr, nullptr))
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &nt, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK io;
    HANDLE file = nullptr;
    NTSTATUS status = NtCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   create_new ? FILE_OVERWRITE_IF : FILE_OPEN_IF,
                                   FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, nullptr, 0);
    if (NT_SUCCESS(status)) {
        status = etws_write_file_header_handle_nt(s, file, s->BufferSize ? s->BufferSize : 4, end_time);
        NtClose(file);
    }
    RtlFreeUnicodeString(&nt);
    return status;
}

static inline NTSTATUS etws_open_log_file_handle_nt(ETWS_SESSION *s, PCWSTR path, HANDLE *keep)
{
    etws_expand_file_name(s);
    if (!path)
        path = s->CurrentFile;
    if (!path[0])
        return STATUS_SUCCESS;
    BOOLEAN append = (s->LogFileMode & ETWS_MODE_APPEND) != 0;
    UNICODE_STRING nt;
    if (!RtlDosPathNameToNtPathName_U(path, &nt, nullptr, nullptr))
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &nt, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK io;
    HANDLE file = nullptr;
    NTSTATUS status = NtCreateFile(&file, GENERIC_WRITE | (append ? GENERIC_READ : 0) | SYNCHRONIZE, &oa, &io, nullptr,
                                   FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   append ? FILE_OPEN_IF : FILE_OVERWRITE_IF,
                                   FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, nullptr, 0);
    RtlFreeUnicodeString(&nt);
    if (!NT_SUCCESS(status))
        return status;
    if (append && io.Information == FILE_OPENED) {
        ETWS_ETL_HEADER hdr = {};
        LARGE_INTEGER at = {};
        status = NtReadFile(file, nullptr, nullptr, nullptr, &io, &hdr, sizeof(hdr), &at, nullptr);
        if (!NT_SUCCESS(status) || io.Information < sizeof(hdr) || memcmp(hdr.Magic, "MIMEETL2", 8) ||
            (hdr.LogFileMode & ETWS_MODE_CIRCULAR) || hdr.BufferSize < 4 || hdr.BufferSize > 1024) {
            NtClose(file);
            return STATUS_INVALID_PARAMETER;
        }
        s->BufferSize = hdr.BufferSize;
        s->FileBuffers = hdr.FileBuffers ? hdr.FileBuffers : 1;
        s->FileOffset = (ULONGLONG)s->FileBuffers * (ULONGLONG)s->BufferSize * 1024ULL;
        s->BuffersWritten = s->FileBuffers;
        s->Appended = 1;
        s->HeaderMode = hdr.LogFileMode;
        s->HeaderMax = hdr.MaximumFileSize;
        s->HeaderClock = hdr.ClockType;
        s->HeaderStart = hdr.StartTime;
        if (keep)
            *keep = file;
        else
            NtClose(file);
        return STATUS_SUCCESS;
    }
    s->Appended = 0;
    s->FileBuffers = 1;
    s->FileOffset = (ULONGLONG)(s->BufferSize ? s->BufferSize : 4) * 1024ULL;
    s->BuffersWritten = 1;
    if (keep) {
        status = etws_write_file_header_handle_nt(s, file, s->BufferSize ? s->BufferSize : 4, 0);
        if (NT_SUCCESS(status)) {
            *keep = file;
            return status;
        }
        NtClose(file);
        return status;
    }
    NtClose(file);
    return etws_write_file_header_nt(s, TRUE, 0);
}

static inline NTSTATUS etws_open_log_file_nt(ETWS_SESSION *s)
{
    return etws_open_log_file_handle_nt(s, nullptr, nullptr);
}

static inline NTSTATUS etws_switch_log_file_nt(ETWS_SESSION *s)
{
    LARGE_INTEGER now = {};
    NtQuerySystemTime(&now);
    etws_write_file_header_nt(s, FALSE, now.QuadPart);
    s->FileCounter++;
    s->SwitchPending = 0;
    return etws_open_log_file_nt(s);
}

/* Flushes all buffered ring records in [s->FileWriteCursor, upto) into one or more fixed BufferSize blocks. */
static inline void etws_flush_file_blocks_nt(ETWS_SESSION *s, ULONGLONG upto, BOOLEAN stopping)
{
    if (!s->CurrentFile[0] || (s->LogFileMode & ETWS_MODE_BUFFERING))
        return;
    if (s->FileWriteCursor < s->Floor)
        s->FileWriteCursor = s->Floor;
    if (s->FileWriteCursor >= upto) {
        s->FilePendingBytes = 0;
        return;
    }
    ULONG buf_bytes = (s->BufferSize ? s->BufferSize : 4) * 1024;
    ULONGLONG limit = (s->LogFileMode & ETWS_MODE_KBYTES)
                          ? ((ULONGLONG)s->MaximumFileSize << 10)
                          : ((ULONGLONG)s->MaximumFileSize << 20);
    BYTE *block = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, 0, buf_bytes);
    if (!block) {
        s->FileWriteCursor = upto;
        s->FilePendingBytes = 0;
        return;
    }

    while (s->FileWriteCursor < upto) {
        ULONG used = sizeof(ETWS_BLOCK_HDR);
        ULONGLONG cursor = s->FileWriteCursor;
        ULONG recs = 0;
        while (cursor < upto) {
            const ETWS_RECORD *r = (const ETWS_RECORD *)&s->Ring[cursor % ETWS_RING];
            ULONG len = r->Length;
            ULONG rem = ETWS_RING - (ULONG)(cursor % ETWS_RING);
            if (len < 8 || (len & 7) || len > rem || len > upto - cursor) {
                cursor = upto;
                break;
            }
            if (r->Kind == 2) {
                cursor += len;
                continue;
            }
            if (recs > 0 && used + len > buf_bytes)
                break;
            if (used + len <= buf_bytes) {
                memcpy(block + used, r, len);
                used += len;
                recs++;
            } else {
                s->EventsLost++;
            }
            cursor += len;
        }
        s->FileWriteCursor = cursor;
        if (!recs)
            continue;

        if (s->SwitchPending) {
            if (!NT_SUCCESS(etws_switch_log_file_nt(s))) {
                s->EventsLost++;
                continue;
            }
        }
        if (limit && s->FileOffset >= limit) {
            if (s->LogFileMode & ETWS_MODE_CIRCULAR) {
                s->FileOffset = buf_bytes;
            } else if (s->LogFileMode & ETWS_MODE_NEWFILE) {
                s->SwitchPending = 1;
            } else {
                s->EventsLost++;
                continue;
            }
        }

        ETWS_BLOCK_HDR hdr = {ETWS_BLOCK_MAGIC, used};
        memcpy(block, &hdr, sizeof(hdr));
        if (used < buf_bytes)
            memset(block + used, 0xFF, buf_bytes - used);

        UNICODE_STRING nt;
        if (RtlDosPathNameToNtPathName_U(s->CurrentFile, &nt, nullptr, nullptr)) {
            OBJECT_ATTRIBUTES oa;
            InitializeObjectAttributes(&oa, &nt, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
            IO_STATUS_BLOCK io;
            HANDLE file = nullptr;
            if (NT_SUCCESS(NtCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_IF,
                                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, nullptr, 0))) {
                LARGE_INTEGER at = {.QuadPart = (LONGLONG)s->FileOffset};
                if (NT_SUCCESS(NtWriteFile(file, nullptr, nullptr, nullptr, &io, block, buf_bytes, &at, nullptr))) {
                    s->FileOffset += buf_bytes;
                    s->FileBuffers++;
                    s->BuffersWritten = s->FileBuffers;
                } else {
                    s->EventsLost++;
                }
                NtClose(file);
            } else {
                s->EventsLost++;
            }
            RtlFreeUnicodeString(&nt);
        } else {
            s->EventsLost++;
        }
    }
    s->FilePendingBytes = 0;
    RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, block);
}

#endif
