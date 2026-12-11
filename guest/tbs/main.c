/* TBS uses the configured fixed-property hardware transport or the independent software TPM. */
#define TBSAPI
#include <mime/win32/tbs.h>
#include <mime/ntapi.h>
#include <mime/tpm.h>

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

/* response codes of tpm 2.0, and the tags of its messages. */
#define TPM_ST_NO_SESSIONS 0x8001
#define TPM_ST_SESSIONS 0x8002
#define TPM_RC_SUCCESS 0x000
#define TPM_RC_BAD_TAG 0x01E
#define TPM_RC_COMMAND_CODE 0x143
#define TPM_RC_VALUE 0x080
#define TPM_RC_INITIALIZE 0x100

#define TPM_CC_SELFTEST 0x143
#define TPM_CC_STARTUP 0x144
#define TPM_CC_GET_CAPABILITY 0x17A
#define TPM_CC_GET_RANDOM 0x17B
#define TPM_CC_PCR_READ 0x17E

#define TPM_CAP_ALGS 0x00000000
#define TPM_CAP_HANDLES 0x00000001
#define TPM_CAP_COMMANDS 0x00000002
#define TPM_CAP_PCRS 0x00000005
#define TPM_CAP_TPM_PROPERTIES 0x00000006

#define TPM_PT_FAMILY_INDICATOR 0x100
#define TPM_PT_MANUFACTURER 0x105
#define TPM_PT_VENDOR_STRING_1 0x106
#define TPM_PT_PCR_COUNT 0x112
#define TPM_PT_PCR_SELECT_MIN 0x113
#define TPM_PT_MAX_COMMAND_SIZE 0x11e
#define TPM_PT_MAX_RESPONSE_SIZE 0x11f
#define TPM_PT_MAX_DIGEST 0x120
#define TPM_PT_TOTAL_COMMANDS 0x129
#define TPM_PT_LIBRARY_COMMANDS 0x12a
#define TPM_PT_VENDOR_COMMANDS 0x12b
#define TPM_ALG_SHA256 0x000b

#define PCR_COUNT 24
#define PCR_DIGEST 32

typedef struct TBS_CONTEXT_STATE {
    struct TBS_CONTEXT_STATE *Next;
    ULONG_PTR Id;
    BOOL Hardware;
} TBS_CONTEXT_STATE, *PTBS_CONTEXT_STATE;

typedef struct TBS_REQUEST {
    struct TBS_REQUEST *Next;
    TBS_HCONTEXT Context;
    ULONG64 Id;
    BOOL Hardware, Cancelled;
} TBS_REQUEST;

static TBS_REQUEST *g_requests;
static ULONG64 g_last_request;
static SRWLOCK g_context_lock = SRWLOCK_INIT;
static SRWLOCK g_software_lock = SRWLOCK_INIT;
static PTBS_CONTEXT_STATE g_contexts;
static ULONG_PTR g_last_id;
static BOOLEAN g_started;
static BYTE g_pcr[PCR_COUNT][PCR_DIGEST];

typedef struct TBS_WRITER {
    PBYTE Buffer;
    UINT32 Capacity;
    UINT32 Size;
    BOOLEAN Overflow;
} TBS_WRITER;

static void put8(TBS_WRITER *w, BYTE v)
{
    if (w->Size < w->Capacity)
        w->Buffer[w->Size] = v;
    else
        w->Overflow = TRUE;
    w->Size++;
}

static void put16(TBS_WRITER *w, USHORT v)
{
    put8(w, (BYTE)(v >> 8));
    put8(w, (BYTE)v);
}

static void put32(TBS_WRITER *w, ULONG v)
{
    put16(w, (USHORT)(v >> 16));
    put16(w, (USHORT)v);
}

static void put_bytes(TBS_WRITER *w, const void *data, UINT32 length)
{
    for (UINT32 i = 0; i < length; i++)
        put8(w, ((const BYTE *)data)[i]);
}

static ULONG get32(const BYTE *b)
{
    return (ULONG)b[0] << 24 | (ULONG)b[1] << 16 | (ULONG)b[2] << 8 | b[3];
}

static USHORT get16(const BYTE *b)
{
    return (USHORT)(b[0] << 8 | b[1]);
}

static TBS_RESULT device_control(ULONG code, void *input, ULONG input_size, void *output, ULONG bytes)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Device\\MimeTpm");
    OBJECT_ATTRIBUTES attrs;
    InitializeObjectAttributes(&attrs, &path, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK io = {};
    HANDLE file;
    NTSTATUS status = NtOpenFile(&file, FILE_READ_DATA | SYNCHRONIZE, &attrs, &io,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(status)) {
        status = NtDeviceIoControlFile(file, nullptr, nullptr, nullptr, &io, code, input,
                                       input_size, output, bytes);
        NtClose(file);
        if (NT_SUCCESS(status) && io.Information != bytes)
            return TBS_E_INTERNAL_ERROR;
    }
    if (status == STATUS_CANCELLED)
        return TBS_E_COMMAND_CANCELED;
    if (status == STATUS_NO_SUCH_DEVICE)
        return TBS_E_TPM_NOT_FOUND;
    if (status == STATUS_ACCESS_DENIED)
        return 0x80284012u; /* TBS_E_ACCESS_DENIED */
    return NT_SUCCESS(status) ? TBS_SUCCESS : HRESULT_FROM_WIN32(RtlNtStatusToDosError(status));
}

static BOOL lookup_context(TBS_HCONTEXT context, BOOL *hardware)
{
    AcquireSRWLockShared(&g_context_lock);
    PTBS_CONTEXT_STATE state = g_contexts;
    while (state && state->Id != (ULONG_PTR)context)
        state = state->Next;
    BOOL found = state != nullptr;
    if (found && hardware)
        *hardware = state->Hardware;
    ReleaseSRWLockShared(&g_context_lock);
    return found;
}

BOOL tbs_context_valid(TBS_HCONTEXT context)
{
    return lookup_context(context, nullptr);
}

static TBS_RESULT device_info(TPM_DEVICE_INFO *info, BOOL *hardware)
{
    ULONG query = 0;
    ULONG64 value;
    TBS_RESULT status = device_control(IOCTL_MIME_TPM_PROPERTY, &query, sizeof(query), &value, sizeof(value));
    if (status)
        return status;
    *hardware = value != 0;
    ULONG revision = 0;
    if (*hardware) {
        query = 0x102; /* TPM_PT_REVISION */
        status = device_control(IOCTL_MIME_TPM_PROPERTY, &query, sizeof(query), &value, sizeof(value));
        if (status)
            return status;
        if (value & MIME_TPM_REJECTED)
            return TBS_E_INTERNAL_ERROR;
        if ((value & MIME_TPM_EMPTY) || MIME_TPM_PROPERTY_ID(value) != query)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        revision = (ULONG)value;
    }
    *info = (TPM_DEVICE_INFO){1, 2, *hardware ? 0 : 4, revision};
    return TBS_SUCCESS;
}

TBS_RESULT WINAPI Tbsi_GetDeviceInfo(UINT32 size, PVOID info)
{
    BOOL hardware;
    if (!info || size < sizeof(TPM_DEVICE_INFO))
        return TBS_E_BAD_PARAMETER;
    return device_info(info, &hardware);
}

BOOL WINAPI Tbsi_Is_Tpm_Present(void)
{
    BOOL hardware;
    TPM_DEVICE_INFO info;
    return device_info(&info, &hardware) == TBS_SUCCESS;
}

/* the context asks for the kind of tpm there is: version one is for a 1.2 chip and version two names the families. */
static TBS_RESULT context_create(PCTBS_CONTEXT_PARAMS params, PTBS_HCONTEXT context)
{
    if (!params)
        return TBS_E_BAD_PARAMETER;
    if (!context)
        return TBS_E_INVALID_OUTPUT_POINTER;
    *context = nullptr;
    TPM_DEVICE_INFO info;
    BOOL hardware;
    TBS_RESULT result = device_info(&info, &hardware);
    if (result)
        return result;
    if (params->version == TBS_CONTEXT_VERSION_ONE) {
        if (info.tpmVersion != 1)
            return TBS_E_TPM_NOT_FOUND;
    } else if (params->version == TBS_CONTEXT_VERSION_TWO) {
        ULONG flags = ((const ULONG *)params)[1];
        if (!((info.tpmVersion != 1 || (flags & 2)) && (info.tpmVersion != 2 || (flags & 4))))
            return TBS_E_TPM_NOT_FOUND;
    } else {
        return TBS_E_INVALID_CONTEXT_PARAM;
    }
    PTBS_CONTEXT_STATE state = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state)
        return TBS_E_INTERNAL_ERROR;
    state->Hardware = hardware;
    AcquireSRWLockExclusive(&g_context_lock);
    if (g_last_id == ~(ULONG_PTR)0) {
        ReleaseSRWLockExclusive(&g_context_lock);
        HeapFree(GetProcessHeap(), 0, state);
        return TBS_E_INTERNAL_ERROR;
    }
    state->Id = ++g_last_id;
    state->Next = g_contexts;
    g_contexts = state;
    *context = (TBS_HCONTEXT)state->Id;
    ReleaseSRWLockExclusive(&g_context_lock);
    return TBS_SUCCESS;
}

TBS_RESULT WINAPI Tbsi_Context_Create(PCTBS_CONTEXT_PARAMS params, PTBS_HCONTEXT context)
{
    return context_create(params, context);
}

TBS_RESULT WINAPI Tbsi_Tpm_Vendor_Maintenance_Mode(PCTBS_CONTEXT_PARAMS params, PTBS_HCONTEXT context)
{
    if (!params || !context)
        return TBS_E_BAD_PARAMETER;
    *context = nullptr;
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

TBS_RESULT WINAPI Tbsip_Context_Close(TBS_HCONTEXT context)
{
    AcquireSRWLockExclusive(&g_context_lock);
    PTBS_CONTEXT_STATE *link = &g_contexts;
    while (*link && (*link)->Id != (ULONG_PTR)context)
        link = &(*link)->Next;
    PTBS_CONTEXT_STATE state = *link;
    if (state)
        *link = state->Next;
    ReleaseSRWLockExclusive(&g_context_lock);
    if (!state)
        return TBS_E_INVALID_CONTEXT;
    HeapFree(GetProcessHeap(), 0, state);
    return TBS_SUCCESS;
}

TBS_RESULT WINAPI Tbsip_Cancel_Commands(TBS_HCONTEXT context)
{
    AcquireSRWLockExclusive(&g_context_lock);
    TBS_CONTEXT_STATE *state = g_contexts;
    while (state && state->Id != (ULONG_PTR)context)
        state = state->Next;
    TBS_RESULT status = state ? TBS_SUCCESS : TBS_E_INVALID_CONTEXT;
    if (state) {
        for (TBS_REQUEST *request = g_requests; request; request = request->Next) {
            if (request->Context != context || request->Cancelled)
                continue;
            if (request->Hardware) {
                TBS_RESULT cancel = device_control(IOCTL_MIME_TPM_CANCEL, &request->Id,
                                                   sizeof(request->Id), nullptr, 0);
                /* A request can still be entering the transport or already have
                 * a reply. In either case discard its result before copying out. */
                if (cancel && cancel != (TBS_RESULT)HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                    status = cancel;
                    continue;
                }
            }
            request->Cancelled = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&g_context_lock);
    return status;
}

static TBS_RESULT begin_request(TBS_HCONTEXT context, TBS_REQUEST *request)
{
    AcquireSRWLockExclusive(&g_context_lock);
    TBS_CONTEXT_STATE *state = g_contexts;
    while (state && state->Id != (ULONG_PTR)context)
        state = state->Next;
    TBS_RESULT status = TBS_E_INVALID_CONTEXT;
    if (state) {
        status = TBS_E_INTERNAL_ERROR;
        if (g_last_request != ~(ULONG64)0) {
            *request = (TBS_REQUEST){.Next = g_requests, .Context = context, .Id = ++g_last_request,
                                     .Hardware = state->Hardware};
            g_requests = request;
            status = TBS_SUCCESS;
        }
    }
    ReleaseSRWLockExclusive(&g_context_lock);
    return status;
}

static BOOL end_request(TBS_REQUEST *request)
{
    if (!request->Id)
        return FALSE;
    AcquireSRWLockExclusive(&g_context_lock);
    TBS_REQUEST **link = &g_requests;
    while (*link != request)
        link = &(*link)->Next;
    *link = request->Next;
    request->Id = 0;
    BOOL cancelled = request->Cancelled;
    ReleaseSRWLockExclusive(&g_context_lock);
    return cancelled;
}

static void cleanup_request(TBS_REQUEST *request)
{
    end_request(request);
}

/* the properties of the fixed group, the ones a probe of the device asks about. */
static const struct {
    ULONG Property;
    ULONG Value;
} g_properties[] = {
    {TPM_PT_FAMILY_INDICATOR, 0x322e3000}, /* "2.0" */
    {0x102, 138}, /* specification revision used by the software model */
    {TPM_PT_MANUFACTURER, 0x4d494d45}, /* "MIME" */
    {TPM_PT_VENDOR_STRING_1, 0x4d696d65}, /* "Mime" */
    {TPM_PT_PCR_COUNT, PCR_COUNT},
    {TPM_PT_PCR_SELECT_MIN, 3},
    {TPM_PT_MAX_COMMAND_SIZE, 22},
    {TPM_PT_MAX_RESPONSE_SIZE, 30 + PCR_COUNT * (2 + PCR_DIGEST)},
    {TPM_PT_MAX_DIGEST, PCR_DIGEST},
    {TPM_PT_TOTAL_COMMANDS, 5},
    {TPM_PT_LIBRARY_COMMANDS, 5},
    {TPM_PT_VENDOR_COMMANDS, 0},
};

/* TPMA_CC values for the commands handled by the software model, in ascending order. */
static const struct {
    ULONG Command;
    ULONG Attributes;
} g_commands[] = {
    {TPM_CC_SELFTEST, 0},
    {TPM_CC_STARTUP, 0},
    {TPM_CC_GET_CAPABILITY, 0},
    {TPM_CC_GET_RANDOM, 0},
    {TPM_CC_PCR_READ, 0},
};

static ULONG tpm_capability(TBS_WRITER *w, ULONG capability, ULONG property, ULONG count)
{
    switch (capability) {
    case TPM_CAP_TPM_PROPERTIES: {
        ULONG first = 0;
        while (first < RTL_NUMBER_OF(g_properties) && g_properties[first].Property < property)
            first++;
        ULONG available = (ULONG)RTL_NUMBER_OF(g_properties) - first;
        ULONG wanted = count < available ? count : available;
        put8(w, wanted < available);
        put32(w, capability);
        put32(w, wanted);
        for (ULONG i = 0; i < wanted; i++) {
            put32(w, g_properties[first + i].Property);
            put32(w, g_properties[first + i].Value);
        }
        return TPM_RC_SUCCESS;
    }
    case TPM_CAP_ALGS: {
        BOOL present = property <= TPM_ALG_SHA256;
        put8(w, present && !count);
        put32(w, capability);
        put32(w, present && count);
        if (present && count) {
            put16(w, TPM_ALG_SHA256);
            put32(w, 4); /* TPMA_ALGORITHM_HASH */
        }
        return TPM_RC_SUCCESS;
    }
    case TPM_CAP_COMMANDS: {
        ULONG first = 0;
        while (first < RTL_NUMBER_OF(g_commands) && g_commands[first].Command < property)
            first++;
        ULONG available = (ULONG)RTL_NUMBER_OF(g_commands) - first;
        ULONG wanted = count < available ? count : available;
        put8(w, wanted < available);
        put32(w, capability);
        put32(w, wanted);
        for (ULONG i = 0; i < wanted; i++) {
            put32(w, g_commands[first + i].Command | g_commands[first + i].Attributes);
        }
        return TPM_RC_SUCCESS;
    }
    case TPM_CAP_PCRS: {
        put8(w, 0);
        put32(w, capability);
        put32(w, 1);
        put16(w, TPM_ALG_SHA256);
        put8(w, 3);
        put8(w, 0xFF);
        put8(w, 0xFF);
        put8(w, 0xFF);
        return TPM_RC_SUCCESS;
    }
    case TPM_CAP_HANDLES:
        put8(w, 0);
        put32(w, capability);
        put32(w, 0); /* This software model has no persistent keys. */
        return TPM_RC_SUCCESS;
    default:
        return TPM_RC_VALUE;
    }
}

/* the answer of the tpm, built from the command and the state. */
static ULONG tpm_execute(const BYTE *command, UINT32 size, TBS_WRITER *w)
{
    if (size < 10)
        return TPM_RC_COMMAND_CODE;
    USHORT tag = get16(command);
    ULONG length = get32(command + 2);
    ULONG code = get32(command + 6);
    if (tag != TPM_ST_NO_SESSIONS)
        return TPM_RC_BAD_TAG;
    if (length != size)
        return TPM_RC_COMMAND_CODE;

    switch (code) {
    case TPM_CC_STARTUP: {
        if (size != 12)
            return TPM_RC_COMMAND_CODE;
        USHORT type = get16(command + 10);
        if (type > 1)
            return TPM_RC_VALUE;
        if (type == 0) /* TPM_SU_CLEAR */
            for (ULONG i = 0; i < PCR_COUNT; i++)
                memset(g_pcr[i], 0, PCR_DIGEST);
        g_started = TRUE;
        return TPM_RC_SUCCESS;
    }
    case TPM_CC_SELFTEST: {
        if (size != 11 || command[10] > 1)
            return TPM_RC_VALUE;
        static const BYTE expected[] = {
            0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
            0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
        };
        BYTE input[] = {'a', 'b', 'c'}, digest[sizeof(expected)];
        ULONG got = 0;
        ULONG status = Tbsi_ShaHash(L"SHA256", nullptr, 0, input, sizeof(input), digest, sizeof(digest), &got);
        return !status && got == sizeof(expected) && !memcmp(digest, expected, sizeof(expected)) ?
               TPM_RC_SUCCESS : 0x101; /* TPM_RC_FAILURE */
    }
    case TPM_CC_GET_CAPABILITY: {
        if (size != 22)
            return TPM_RC_COMMAND_CODE;
        return tpm_capability(w, get32(command + 10), get32(command + 14), get32(command + 18));
    }
    case TPM_CC_GET_RANDOM: {
        if (size != 12)
            return TPM_RC_COMMAND_CODE;
        UINT32 wanted = get16(command + 10);
        if (wanted > 64)
            wanted = 64;
        BYTE bytes[64];
        if (wanted && device_control(IOCTL_MIME_TPM_RANDOM, nullptr, 0, bytes, wanted))
            return 0x101; /* TPM_RC_FAILURE */
        put16(w, (USHORT)wanted);
        put_bytes(w, bytes, wanted);
        return TPM_RC_SUCCESS;
    }
    case TPM_CC_PCR_READ: {
        if (!g_started)
            return TPM_RC_INITIALIZE;
        if (size != 20)
            return TPM_RC_COMMAND_CODE;
        ULONG selections = get32(command + 10);
        if (!selections || selections > 1)
            return TPM_RC_VALUE;
        UINT32 at = 14;
        USHORT algorithm = get16(command + at);
        at += 2;
        UINT32 digest = command[at++];
        if (algorithm != TPM_ALG_SHA256 || digest != 3)
            return TPM_RC_VALUE;
        BYTE bitmap[3] = {command[at], command[at + 1], command[at + 2]};
        put32(w, 0); /* No PCR extend command is implemented. */
        put32(w, 1);
        put16(w, algorithm);
        put8(w, 3);
        put8(w, bitmap[0]);
        put8(w, bitmap[1]);
        put8(w, bitmap[2]);
        ULONG selected = 0;
        for (ULONG pcr = 0; pcr < PCR_COUNT; pcr++)
            if (bitmap[pcr / 8] & (1 << (pcr % 8)))
                selected++;
        put32(w, selected);
        for (ULONG pcr = 0; pcr < PCR_COUNT; pcr++) {
            if (!(bitmap[pcr / 8] & (1 << (pcr % 8))))
                continue;
            put16(w, PCR_DIGEST);
            put_bytes(w, g_pcr[pcr], PCR_DIGEST);
        }
        return TPM_RC_SUCCESS;
    }
    default:
        return TPM_RC_COMMAND_CODE;
    }
}

/* only locality zero, and the buffers are checked before the context. */
static TBS_RESULT submit(TBS_HCONTEXT context, TBS_COMMAND_LOCALITY locality, TBS_COMMAND_PRIORITY priority,
                         const BYTE *command, UINT32 size, PBYTE result, PUINT32 result_size)
{
    if (locality || priority > 0x80000000u)
        return TBS_E_BAD_PARAMETER;
    if (!result || !result_size)
        return TBS_E_INVALID_OUTPUT_POINTER;
    if (*result_size < 10) {
        *result_size = 10;
        return TBS_E_INSUFFICIENT_BUFFER;
    }
    if (!command || !size)
        return TBS_E_BAD_PARAMETER;
    TBS_REQUEST request __attribute__((cleanup(cleanup_request))) = {};
    TBS_RESULT status = begin_request(context, &request);
    if (status)
        return status;
    if (request.Hardware) {
        if (size != 22 || get16(command) != TPM_ST_NO_SESSIONS || get32(command + 2) != size ||
            get32(command + 6) != TPM_CC_GET_CAPABILITY || get32(command + 10) != TPM_CAP_TPM_PROPERTIES ||
            get32(command + 18) != 1)
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        ULONG property = get32(command + 14);
        if (property < 0x100 || property >= 0x200)
            return TBS_E_BAD_PARAMETER;
        MimeTpmQuery query = {.request = request.Id, .property = property};
        ULONG64 data;
        status = device_control(IOCTL_MIME_TPM_PROPERTY, &query, sizeof(query), &data, sizeof(data));
        if (end_request(&request))
            return TBS_E_COMMAND_CANCELED;
        if (status)
            return status;
        ULONG rc = data & MIME_TPM_REJECTED ? (ULONG)data : 0;
        BOOL empty = (data & MIME_TPM_EMPTY) != 0;
        ULONG needed = rc ? 10 : empty ? 19 : 27;
        if (*result_size < needed) {
            *result_size = needed;
            return TBS_E_INSUFFICIENT_BUFFER;
        }
        TBS_WRITER w = {result, *result_size, 0, FALSE};
        put16(&w, TPM_ST_NO_SESSIONS);
        put32(&w, needed);
        put32(&w, rc);
        if (!rc) {
            put8(&w, (data & MIME_TPM_MORE) != 0);
            put32(&w, TPM_CAP_TPM_PROPERTIES);
            put32(&w, empty ? 0 : 1);
            if (!empty) {
                put32(&w, MIME_TPM_PROPERTY_ID(data));
                put32(&w, (ULONG)data);
            }
        }
        *result_size = needed;
        return TBS_SUCCESS;
    }

    BYTE payload[32 + PCR_COUNT * (2 + PCR_DIGEST)];
    TBS_WRITER w = {payload, sizeof(payload), 0, FALSE};
    AcquireSRWLockExclusive(&g_software_lock);
    if (end_request(&request)) {
        ReleaseSRWLockExclusive(&g_software_lock);
        return TBS_E_COMMAND_CANCELED;
    }
    ULONG code = tpm_execute(command, size, &w);
    ReleaseSRWLockExclusive(&g_software_lock);
    if (code)
        w.Size = 0;
    USHORT tag = TPM_ST_NO_SESSIONS;
    UINT32 total = 10 + w.Size;
    if (w.Overflow || total > *result_size) {
        *result_size = total;
        return TBS_E_INSUFFICIENT_BUFFER;
    }
    TBS_WRITER header = {result, 10, 0, FALSE};
    put16(&header, tag);
    put32(&header, total);
    put32(&header, code);
    memcpy(result + 10, payload, w.Size);
    *result_size = total;
    return TBS_SUCCESS;
}

TBS_RESULT WINAPI Tbsip_Submit_Command(TBS_HCONTEXT context, TBS_COMMAND_LOCALITY locality,
                                       TBS_COMMAND_PRIORITY priority, const BYTE *command, UINT32 size, PBYTE result,
                                       PUINT32 result_size)
{
    return submit(context, locality, priority, command, size, result, result_size);
}

TBS_RESULT WINAPI Tbsip_Submit_Command_NonBlocking(TBS_HCONTEXT context, TBS_COMMAND_LOCALITY locality,
                                                   TBS_COMMAND_PRIORITY priority, const BYTE *command, UINT32 size,
                                                   PBYTE result, PUINT32 result_size)
{
    return tbs_context_valid(context) ? HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) : TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsi_Physical_Presence_Command(TBS_HCONTEXT context, const BYTE *input, UINT32 input_size,
                                                 PBYTE output, PUINT32 output_size)
{
    if (!input)
        return TBS_E_BAD_PARAMETER;
    if (!output || !output_size)
        return TBS_E_INVALID_OUTPUT_POINTER;
    if (input_size > 0x40000 || *output_size > 0x40000)
        return TBS_E_BUFFER_TOO_LARGE;
    return tbs_context_valid(context) ? HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) : TBS_E_INVALID_CONTEXT;
}

/* windows keeps the measured boot log in the registry. */
TBS_RESULT WINAPI Tbsi_Get_TCG_Log(TBS_HCONTEXT context, PBYTE log, PUINT32 size)
{
    if (!size)
        return TBS_E_INVALID_OUTPUT_POINTER;
    UINT32 capacity = *size;
    *size = 0;
    HKEY key;
    LONG error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Control\\IntegrityServices", 0,
                               KEY_QUERY_VALUE, &key);
    /* windows always has the key, so a missing key means a missing log. */
    if (error)
        return error == ERROR_FILE_NOT_FOUND ? TBS_E_NO_EVENT_LOG : HRESULT_FROM_WIN32((ULONG)error);
    DWORD bytes = 0;
    error = RegQueryValueExW(key, L"WBCL", nullptr, nullptr, nullptr, &bytes);
    if (error) {
        RegCloseKey(key);
        return error == ERROR_FILE_NOT_FOUND ? TBS_E_NO_EVENT_LOG : HRESULT_FROM_WIN32((ULONG)error);
    }
    if (!log || capacity < bytes) {
        RegCloseKey(key);
        *size = bytes;
        return log ? TBS_E_INSUFFICIENT_BUFFER : TBS_SUCCESS;
    }
    error = RegQueryValueExW(key, L"WBCL", nullptr, nullptr, log, &bytes);
    RegCloseKey(key);
    if (error)
        return HRESULT_FROM_WIN32((ULONG)error);
    *size = bytes;
    return TBS_SUCCESS;
}

TBS_RESULT WINAPI Tbsi_Get_TCG_Log_Ex(UINT32 type, PBYTE log, PUINT32 size)
{
    if (!size)
        return TBS_E_BAD_PARAMETER;
    return Tbsi_Get_TCG_Log(nullptr, log, size);
}

TBS_RESULT WINAPI Tbsi_Revoke_Attestation(void)
{
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

/* the two keys windows keeps in the tpm. */
TBS_RESULT WINAPI Tbsi_Create_Windows_Key(UINT32 key)
{
    if (key != 0x81000001u && key != 0x81010001u)
        return TBS_E_BAD_PARAMETER;
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}
