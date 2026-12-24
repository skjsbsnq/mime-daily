#include <mime/ddk.h>
#include "rtl.h"
#define RPCRTAPI
#include <mime/win32/rpcndr.h>

#define MES_POOL_TAG 'McpR'
#define MES_SIGNATURE 0x5C5B5351

#define RPC_NT_UNSUPPORTED_TRANS_SYN ((NTSTATUS)0xC002001FL)
#define RPC_NT_INVALID_BOUND ((NTSTATUS)0xC0020023L)
#define RPC_NT_UNSUPPORTED_TYPE ((NTSTATUS)0xC0020041L)
#define RPC_NT_INTERNAL_ERROR ((NTSTATUS)0xC0020043L)
#define RPC_NT_NULL_REF_POINTER ((NTSTATUS)0xC0030009L)
#define RPC_NT_BAD_STUB_DATA ((NTSTATUS)0xC003000CL)

/* the newest stub version the runtime of 26300 walks. */
#define NDR_VERSION_NEWEST 0xA000C

typedef enum { MES_ENCODE, MES_DECODE, MES_ENCODE_NDR64, MES_DECODE_NDR64 } MIDL_ES_CODE;
typedef enum { MES_INCREMENTAL_HANDLE, MES_FIXED_BUFFER_HANDLE, MES_DYNAMIC_BUFFER_HANDLE } MIDL_ES_HANDLE_STYLE;

typedef void(__RPC_USER *MIDL_ES_ALLOC)(void *state, char **buffer, unsigned int *size);
typedef void(__RPC_USER *MIDL_ES_WRITE)(void *state, char *buffer, unsigned int size);
typedef void(__RPC_USER *MIDL_ES_READ)(void *state, char **buffer, unsigned int *size);

/* HandleFlags: the common header went through the buffer, and its size was counted. */
#define MES_HEADER_DONE 0x4
#define MES_HEADER_SIZED 0x8

/* the handle of the serialization services, MIDL_ES_MESSAGE_EX of Windows: 632 bytes there too. */
typedef struct MES_HANDLE {
    MIDL_STUB_MESSAGE StubMsg;
    MIDL_ES_CODE Operation;
    void *UserState;
    UCHAR MesVersion;
    UCHAR HandleStyle;
    UCHAR HandleFlags;
    UCHAR Failed;
    MIDL_ES_ALLOC Alloc;
    MIDL_ES_WRITE Write;
    MIDL_ES_READ Read;
    unsigned char *Buffer;
    ULONG BufferSize;
    unsigned char **DynBuffer;
    ULONG *EncodedSize;
    RPC_SYNTAX_IDENTIFIER InterfaceId;
    ULONG ProcNumber;
    ULONG AlienDataRep;
    ULONG IncrDataSize;
    ULONG ByteCount;
    ULONG Pad;
    ULONG Signature;
    RPC_MESSAGE RpcMsg;
    ULONG_PTR Reserved[3];
} MES_HANDLE;
MIME_FIELD_AT(MES_HANDLE, Operation, 400);
MIME_FIELD_AT(MES_HANDLE, MesVersion, 416);
MIME_FIELD_AT(MES_HANDLE, Alloc, 424);
MIME_FIELD_AT(MES_HANDLE, Buffer, 448);
MIME_FIELD_AT(MES_HANDLE, AlienDataRep, 504);
MIME_FIELD_AT(MES_HANDLE, Signature, 520);
MIME_FIELD_AT(MES_HANDLE, RpcMsg, 528);
MIME_STATIC_ASSERT(sizeof(MES_HANDLE) == 632, "MES_HANDLE");

static const ULONG g_fatal[] = {
    0xC0000005, /* access violation. */
    0xC0000194, /* possible deadlock. */
    0xC00000AA, /* instruction misalignment. */
    0x80000002, /* datatype misalignment. */
    0xC0000096, /* privileged instruction. */
    0xC000001D, /* illegal instruction. */
    0x80000003, /* breakpoint. */
    0xC00000FD, /* stack overflow. */
    0xC0000235, /* handle not closable. */
    0xC0000006, /* in page error. */
    0xC0000420, /* assertion failure. */
    0xC0000409, /* stack buffer overrun. */
    0x80000001, /* guard page violation. */
    0xC00002C9, /* register nat consumption. */
};

/* an exception filter: 1 runs the handler, 0 lets the faults a handler must never swallow go on. */
int RPC_ENTRY RpcExceptionFilter(ULONG code)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_fatal); i++)
        if (g_fatal[i] == code)
            return 0;
    return 1;
}

/* The ABI-visible MES block is at offset zero. The short registry lock protects
 * acquisition/free; format walks and caller callbacks always run outside it. */
typedef struct MES_STATE {
    MES_HANDLE handle;
    struct MES_STATE *next;
    BOOLEAN busy;
} MES_STATE;

static KSPIN_LOCK handle_lock;
static MES_STATE *handles[32];

static MES_STATE **find_handle(handle_t handle)
{
    MES_STATE **link = &handles[((ULONG_PTR)handle >> 4) % RTL_NUMBER_OF(handles)];
    while (*link && &(*link)->handle != handle)
        link = &(*link)->next;
    return link;
}

static NTSTATUS begin_operation(handle_t handle, MES_HANDLE **out)
{
    if (KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&handle_lock);
    MES_STATE *state = *find_handle(handle);
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (state) {
        if (state->busy)
            status = STATUS_DEVICE_BUSY;
        else {
            state->busy = TRUE;
            *out = &state->handle;
            status = STATUS_SUCCESS;
        }
    }
    KeReleaseSpinLock(&handle_lock, irql);
    return status;
}

static void end_operation(MES_HANDLE *h)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&handle_lock);
    ((MES_STATE *)h)->busy = FALSE;
    KeReleaseSpinLock(&handle_lock, irql);
}

static void publish_handle(MES_HANDLE *h, handle_t *out)
{
    MES_STATE *state = (MES_STATE *)h;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&handle_lock);
    MES_STATE **link = find_handle(h);
    *link = state;
    KeReleaseSpinLock(&handle_lock, irql);
    *out = h;
}

static NTSTATUS handle_allocate(MES_HANDLE **out)
{
    if (KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    *out = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MES_STATE), MES_POOL_TAG);
    return *out ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

/* a handle starts over: the stub message and the message it points at, in the local data representation. */
static void handle_clear(MES_HANDLE *h, MIDL_ES_CODE operation)
{
    memset(&h->StubMsg, 0, sizeof(h->StubMsg));
    memset(&h->RpcMsg, 0, sizeof(h->RpcMsg));
    h->RpcMsg.DataRepresentation = NDR_LOCAL_DATA_REPRESENTATION;
    h->StubMsg.RpcMsg = &h->RpcMsg;
    h->StubMsg.IsClient = TRUE;
    h->Operation = operation;
    h->ByteCount = 0;
    h->HandleFlags = 0;
    h->Failed = FALSE;
}

RPC_STATUS RPC_ENTRY MesHandleFree(handle_t handle)
{
    if (KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&handle_lock);
    MES_STATE **link = find_handle(handle);
    MES_STATE *state = *link;
    NTSTATUS status = !state ? STATUS_INVALID_PARAMETER : state->busy ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
    if (status == STATUS_SUCCESS)
        *link = state->next;
    KeReleaseSpinLock(&handle_lock, irql);
    if (status == STATUS_SUCCESS)
        ExFreePoolWithTag(state, MES_POOL_TAG);
    return status;
}

RPC_STATUS RPC_ENTRY MesEncodeIncrementalHandleCreate(void *state, MIDL_ES_ALLOC alloc, MIDL_ES_WRITE write,
                                                      handle_t *handle)
{
    MES_HANDLE *h;
    if (!handle)
        return STATUS_INVALID_PARAMETER;
    *handle = nullptr;
    NTSTATUS status = handle_allocate(&h);
    if (!NT_SUCCESS(status))
        return status;
    h->HandleStyle = MES_INCREMENTAL_HANDLE;
    h->MesVersion = 1;
    h->Signature = MES_SIGNATURE;
    handle_clear(h, MES_ENCODE);
    h->UserState = state;
    h->Alloc = alloc;
    h->Write = write;
    if (!alloc || !write) {
        ExFreePoolWithTag(h, MES_POOL_TAG);
        *handle = nullptr;
        return STATUS_INVALID_PARAMETER;
    }
    publish_handle(h, handle);
    return STATUS_SUCCESS;
}

/* a null routine or state keeps the one the handle has. */
RPC_STATUS RPC_ENTRY MesIncrementalHandleReset(handle_t handle, void *state, MIDL_ES_ALLOC alloc, MIDL_ES_WRITE write,
                                               MIDL_ES_READ read, MIDL_ES_CODE operation)
{
    MES_HANDLE *h;
    NTSTATUS status = begin_operation(handle, &h);
    if (!NT_SUCCESS(status))
        return status;
    __try {
        if (h->HandleStyle != MES_INCREMENTAL_HANDLE || (ULONG)operation > MES_DECODE_NDR64)
            return STATUS_INVALID_PARAMETER;
        if (operation == MES_ENCODE_NDR64 || operation == MES_DECODE_NDR64)
            return RPC_NT_UNSUPPORTED_TRANS_SYN;
        if (operation == MES_ENCODE && (!(alloc || h->Alloc) || !(write || h->Write)))
            return STATUS_INVALID_PARAMETER;
        if (operation == MES_DECODE && !(read || h->Read))
            return STATUS_INVALID_PARAMETER;
        handle_clear(h, operation);
        if (state) h->UserState = state;
        if (alloc) h->Alloc = alloc;
        if (write) h->Write = write;
        if (read) h->Read = read;
        return STATUS_SUCCESS;
    } __finally {
        end_operation(h);
    }
}

/* B8 (from f59f602a): reset an existing fixed or incremental MES handle for a new operation. */
RPC_STATUS RPC_ENTRY MesBufferHandleReset(handle_t handle, ULONG handle_style, MIDL_ES_CODE operation,
                                         char **buffer, ULONG buffer_size, ULONG *encoded_size)
{
    MES_HANDLE *h = nullptr;
    NTSTATUS status = begin_operation(handle, &h);
    if (!NT_SUCCESS(status))
        return status;
    __try {
        if ((ULONG)operation > MES_DECODE_NDR64 || (ULONG)operation < 0)
            return STATUS_INVALID_PARAMETER;
        if (handle_style != MES_FIXED_BUFFER_HANDLE && handle_style != MES_INCREMENTAL_HANDLE)
            return STATUS_INVALID_PARAMETER;
        if (operation == MES_ENCODE_NDR64 || operation == MES_DECODE_NDR64)
            return RPC_NT_UNSUPPORTED_TRANS_SYN;
        if (handle_style == MES_FIXED_BUFFER_HANDLE) {
            if (!buffer || !*buffer || buffer_size < 16 ||
                (ULONG_PTR)*buffer > ~(ULONG_PTR)0 - buffer_size)
                return STATUS_INVALID_PARAMETER;
            if ((ULONG_PTR)(*buffer) & 7)
                return STATUS_INVALID_BUFFER_SIZE;
        }
        handle_clear(h, operation);
        h->HandleStyle = (UCHAR)handle_style;
        h->MesVersion = 1;
        if (handle_style == MES_FIXED_BUFFER_HANDLE) {
            h->Buffer = (unsigned char *)*buffer;
            h->BufferSize = buffer_size;
            h->DynBuffer = nullptr;
            h->EncodedSize = encoded_size;
            h->RpcMsg.Buffer = *buffer;
            h->RpcMsg.BufferLength = buffer_size;
            h->StubMsg.Buffer = (unsigned char *)*buffer;
            h->StubMsg.BufferStart = (unsigned char *)*buffer;
            h->StubMsg.BufferEnd = (unsigned char *)*buffer + buffer_size;
        }
        return STATUS_SUCCESS;
    } __finally {
        end_operation(h);
    }
}

RPC_STATUS RPC_ENTRY MesDecodeBufferHandleCreate(char *buffer, ULONG size, handle_t *handle)
{
    if (!buffer || size < 16 || (ULONG_PTR)buffer > ~(ULONG_PTR)0 - size)
        return STATUS_INVALID_PARAMETER;
    if ((ULONG_PTR)buffer & 7)
        return STATUS_INVALID_BUFFER_SIZE;
    if (!handle)
        return STATUS_INVALID_PARAMETER;
    MES_HANDLE *h;
    *handle = nullptr;
    NTSTATUS status = handle_allocate(&h);
    if (!NT_SUCCESS(status))
        return status;
    h->HandleStyle = MES_FIXED_BUFFER_HANDLE;
    h->MesVersion = 1;
    h->Signature = MES_SIGNATURE;
    handle_clear(h, MES_DECODE);
    h->Buffer = (unsigned char *)buffer;
    h->BufferSize = size;
    h->RpcMsg.Buffer = buffer;
    h->RpcMsg.BufferLength = size;
    h->StubMsg.Buffer = (unsigned char *)buffer;
    h->StubMsg.BufferStart = (unsigned char *)buffer;
    h->StubMsg.BufferEnd = (unsigned char *)buffer + size;
    publish_handle(h, handle);
    return STATUS_SUCCESS;
}

/* The format and destination layout are supplied by the driver's compiled MIDL stub.
 * Only types with identical, pointer-free wire and memory representations pass this gate. */
static ULONG scalar_size(UCHAR fc)
{
    switch (fc) {
    case FC_BYTE: case FC_CHAR: case FC_SMALL: case FC_USMALL: return 1;
    case FC_SHORT: case FC_USHORT: case FC_WCHAR: return 2;
    case FC_LONG: case FC_ULONG: case FC_FLOAT: case FC_ERROR_STATUS_T: return 4;
    case FC_DOUBLE: case FC_HYPER: return 8;
    default: return 0;
    }
}

static ULONG fixed_size(const MIDL_STUBLESS_PROXY_INFO *proxy, const ULONG **offsets, ULONG index, ULONG *element_width)
{
    static const RPC_SYNTAX_IDENTIFIER ndr32 = {
        {0x8A885D04, 0x1CEB, 0x11C9, {0x9F,0xE8,0x08,0x00,0x2B,0x10,0x48,0x60}}, {2,0}
    };
    if (!proxy || !proxy->pStubDesc || !proxy->pSyntaxInfo || !offsets)
        ExRaiseStatus(STATUS_INVALID_PARAMETER);
    if (proxy->pStubDesc->Version > NDR_VERSION_NEWEST)
        ExRaiseStatus(RPC_X_WRONG_STUB_VERSION);
    for (ULONG_PTR i = 0; i < proxy->nCount; i++) {
        const MIDL_SYNTAX_INFO *syntax = &proxy->pSyntaxInfo[i];
        if (memcmp(&syntax->TransferSyntax, &ndr32, sizeof(ndr32)))
            continue;
        if (!syntax->TypeString || !offsets[i])
            ExRaiseStatus(STATUS_INVALID_PARAMETER);
        PFORMAT_STRING f = syntax->TypeString + offsets[i][index];
        ULONG bytes = scalar_size(f[0]);
        if (bytes) {
            *element_width = bytes;
            return bytes;
        }
        if (f[0] == FC_STRUCT) {
            USHORT total;
            memcpy(&total, f + 2, sizeof(total));
            ULONG width = scalar_size(f[4]);
            if (!width || !total || total % width || f[1] != width - 1)
                ExRaiseStatus(RPC_NT_UNSUPPORTED_TYPE);
            PFORMAT_STRING member = f + 4;
            for (ULONG at = 0; at < total; at += width, member++)
                if (scalar_size(*member) != width)
                    ExRaiseStatus(RPC_NT_UNSUPPORTED_TYPE);
            if (*member == FC_PAD)
                member++;
            if (*member != FC_END)
                ExRaiseStatus(RPC_NT_UNSUPPORTED_TYPE);
            *element_width = width;
            return total;
        }
        if (f[0] == FC_SMFARRAY || f[0] == FC_LGFARRAY) {
            USHORT short_size;
            BOOL small = f[0] == FC_SMFARRAY;
            ULONG element = scalar_size(f[small ? 4 : 6]);
            if (small) {
                memcpy(&short_size, f + 2, sizeof(short_size));
                bytes = short_size;
            } else
                memcpy(&bytes, f + 2, sizeof(bytes));
            if (element && f[1] == element - 1 && !(bytes % element) && bytes <= 0x10000000u) {
                *element_width = element;
                return bytes;
            }
        }
        ExRaiseStatus(RPC_NT_UNSUPPORTED_TYPE);
    }
    ExRaiseStatus(RPC_NT_UNSUPPORTED_TRANS_SYN);
}

static SIZE_T available(const MES_HANDLE *h)
{
    return h->StubMsg.Buffer ? (SIZE_T)(h->StubMsg.BufferEnd - h->StubMsg.Buffer) : 0;
}

static void read_bytes(MES_HANDLE *h, UCHAR *out, ULONG size)
{
    MIDL_STUB_MESSAGE *m = &h->StubMsg;
    while (size) {
        SIZE_T left = available(h);
        if (!left) {
            if (h->HandleStyle != MES_INCREMENTAL_HANDLE || !h->Read)
                ExRaiseStatus(RPC_NT_BAD_STUB_DATA);
            unsigned int given = size;
            char *buffer = nullptr;
            h->Read(h->UserState, &buffer, &given);
            if (!buffer || !given || (ULONG_PTR)buffer > ~(ULONG_PTR)0 - given)
                ExRaiseStatus(RPC_NT_BAD_STUB_DATA);
            m->Buffer = (UCHAR *)buffer;
            m->BufferEnd = m->Buffer + given;
            left = given;
        }
        ULONG n = left < size ? (ULONG)left : size;
        memmove(out, m->Buffer, n);
        m->Buffer += n;
        out += n;
        size -= n;
    }
}

void RPC_ENTRY NdrMesTypeDecode3(handle_t handle, const MIDL_TYPE_PICKLING_INFO *info,
                                 const MIDL_STUBLESS_PROXY_INFO *proxy, const ULONG **offsets, ULONG index,
                                 void *object)
{
    MES_HANDLE *h;
    NTSTATUS status = begin_operation(handle, &h);
    if (!NT_SUCCESS(status))
        ExRaiseStatus(status);
    UCHAR *fragmented = nullptr;
    BOOLEAN complete = FALSE;
    __try {
        if (h->Failed || h->Operation != MES_DECODE || !info || !object)
            ExRaiseStatus(STATUS_INVALID_PARAMETER);
        ULONG element;
        ULONG size = fixed_size(proxy, offsets, index, &element);
        if (!(h->HandleFlags & MES_HEADER_DONE)) {
            UCHAR header[8];
            read_bytes(h, header, sizeof(header));
            if (header[0] != 1 || (header[1] != NDR_BIG_ENDIAN && header[1] != NDR_LOCAL_DATA_REPRESENTATION))
                ExRaiseStatus(RPC_NT_UNSUPPORTED_TRANS_SYN);
            h->AlienDataRep = header[1];
            if (header[h->AlienDataRep ? 2 : 3] != 8 || header[h->AlienDataRep ? 3 : 2])
                ExRaiseStatus(RPC_NT_BAD_STUB_DATA);
            h->HandleFlags |= MES_HEADER_DONE;
        }
        ULONG length;
        UCHAR private_header[8];
        read_bytes(h, private_header, sizeof(private_header));
        memcpy(&length, private_header, sizeof(length));
        if (h->AlienDataRep == NDR_BIG_ENDIAN)
            length = __builtin_bswap32(length);
        if (length != ((size + 7) & ~7u))
            ExRaiseStatus(RPC_NT_BAD_STUB_DATA);
        if (length <= available(h)) {
            memmove(object, h->StubMsg.Buffer, size);
            h->StubMsg.Buffer += length;
        } else {
            if (h->HandleStyle != MES_INCREMENTAL_HANDLE)
                ExRaiseStatus(RPC_NT_BAD_STUB_DATA);
            fragmented = ExAllocatePool2(POOL_FLAG_PAGED, length, MES_POOL_TAG);
            if (!fragmented)
                ExRaiseStatus(STATUS_NO_MEMORY);
            read_bytes(h, fragmented, length);
            memcpy(object, fragmented, size);
        }
        if (h->AlienDataRep == NDR_BIG_ENDIAN && element > 1) {
            UCHAR *bytes = object;
            for (ULONG at = 0; at < size; at += element) {
                for (ULONG i = 0; i < element / 2; i++) {
                    UCHAR tmp = bytes[at + i];
                    bytes[at + i] = bytes[at + element - i - 1];
                    bytes[at + element - i - 1] = tmp;
                }
            }
        }
        complete = TRUE;
    } __finally {
        h->Failed = !complete;
        if (fragmented)
            ExFreePoolWithTag(fragmented, MES_POOL_TAG);
        end_operation(h);
    }
}

void RPC_ENTRY NdrMesTypeEncode3(handle_t handle, const MIDL_TYPE_PICKLING_INFO *info,
                                 const MIDL_STUBLESS_PROXY_INFO *proxy, const ULONG **offsets, ULONG index,
                                 void *object)
{
    MES_HANDLE *h;
    NTSTATUS status = begin_operation(handle, &h);
    if (!NT_SUCCESS(status))
        ExRaiseStatus(status);
    BOOLEAN complete = FALSE;
    __try {
        if (h->Failed || h->Operation != MES_ENCODE || !info || !object || !h->Alloc || !h->Write)
            ExRaiseStatus(STATUS_INVALID_PARAMETER);
        ULONG element;
        ULONG size = fixed_size(proxy, offsets, index, &element);
        ULONG payload = (size + 7) & ~7u;
        ULONG common = h->HandleFlags & MES_HEADER_DONE ? 0 : 8;
        unsigned int needed = common + 8 + payload, given = needed;
        char *buf = nullptr;
        h->Alloc(h->UserState, &buf, &given);
        if (!buf || given < needed)
            ExRaiseStatus(STATUS_NO_MEMORY);
        if ((ULONG_PTR)buf & 7)
            ExRaiseStatus(STATUS_INVALID_BUFFER_SIZE);
        if (common) {
            static const UCHAR header[] = {1, 0x10, 8, 0, 0xcc, 0xcc, 0xcc, 0xcc};
            memcpy(buf, header, sizeof(header));
        }
        memcpy(buf + common, &payload, 4);
        memset(buf + common + 4, 0, 4);
        memcpy(buf + common + 8, object, size);
        memset(buf + common + 8 + size, 0, payload - size);
        h->Write(h->UserState, buf, needed);
        h->HandleFlags |= MES_HEADER_DONE;
        complete = TRUE;
    } __finally {
        h->Failed = !complete;
        end_operation(h);
    }
}

NTSTATUS NTAPI DllInitialize(PUNICODE_STRING registry) { return STATUS_SUCCESS; }
NTSTATUS NTAPI DllUnload(void) { return STATUS_SUCCESS; }
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) { return STATUS_NOT_SUPPORTED; }
