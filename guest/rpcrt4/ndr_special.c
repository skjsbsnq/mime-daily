/* types marshaled by other code: user marshaled types, transmit_as types and ranges. */
#include "ndr.h"


static void range(NDRC *c, uchar **pm, PFORMAT_STRING f, ULONG flags)
{
    uchar base = f[1] & 0x0F;
    NdrpAllocObject(c, pm, NdrSimpleMem[base], flags);
    NdrpSimple(c, *pm, base);
    if (c->Pass != NDR_UNMARSHAL)
        return;
    LONG low = *(const LONG *)(f + 2), high = *(const LONG *)(f + 6);
    uchar *p = *pm;
    LONGLONG value;
    switch (base) {
    case FC_BYTE:
    case FC_CHAR:
    case FC_USMALL:
        value = *p;
        break;
    case FC_SMALL:
        value = *(signed char *)p;
        break;
    case FC_SHORT:
        value = *(short *)p;
        break;
    case FC_USHORT:
    case FC_WCHAR:
    case FC_ENUM16:
        value = *(USHORT *)p;
        break;
    case FC_LONG:
        value = *(LONG *)p;
        break;
    case FC_ULONG:
    case FC_ENUM32:
    case FC_ERROR_STATUS_T:
        value = *(ULONG *)p;
        if (value < (ULONG)low || value > (ULONG)high)
            NDR_RAISE(RPC_S_INVALID_BOUND);
        return;
    default:
        NDR_RAISE(RPC_S_INTERNAL_ERROR);
        return;
    }
    if (value < low || value > high)
        NDR_RAISE(RPC_S_INVALID_BOUND);
}


static void user_flags(NDRC *c, USER_MARSHAL_CB *cb, PFORMAT_STRING f, USER_MARSHAL_CB_TYPE type)
{
    PMIDL_STUB_MESSAGE m = c->M;
    ULONG flags = m->dwDestContext & 0xFF;
    if (m->pAsyncMsg)
        flags |= USER_CALL_IS_ASYNC;
    if (m->CorrDespIncrement == 2)
        flags |= USER_CALL_NEW_CORRELATION_DESC;
    if (NDR_WIRE_READ(c->Pass))
        flags |= (m->RpcMsg ? m->RpcMsg->DataRepresentation : NDR_LOCAL_DATA_REPRESENTATION) << 16;
    cb->Flags = flags;
    cb->pStubMsg = m;
    cb->pReserve = (f[1] & USER_MARSHAL_IID) ? f + 10 : nullptr;
    cb->Signature = USER_MARSHAL_CB_SIGNATURE;
    cb->CBType = type;
    cb->pFormat = f;
    cb->pTypeFormat = f + 8 + *(const short *)(f + 8);
}

/* picked by the routine index in the format. */
static const USER_MARSHAL_ROUTINE_QUADRUPLE *user_routines(NDRC *c, PFORMAT_STRING f)
{
    return &c->M->StubDesc->aUserMarshalQuadruple[*(const USHORT *)(f + 2)];
}

/* User and transmit routines own the resources inside their presented value. Save the original value for their
 * destructor. Its storage and any ordinary NDR pointees have separate allocation records. */
static void save_presented_value(NDR_INPUT_FREE *entry, uchar *snapshot, uchar *memory, SIZE_T size)
{
    if (entry) {
        if (snapshot)
            memcpy(snapshot, memory, size);
        entry->Memory = snapshot ? snapshot : memory;
    }
}

static void user_object(NDRC *c, uchar *memory, PFORMAT_STRING f, ULONG flags)
{
    PMIDL_STUB_MESSAGE m = c->M;
    const USER_MARSHAL_ROUTINE_QUADRUPLE *q = user_routines(c, f);
    ULONG wire_size = *(const USHORT *)(f + 6);
    USER_MARSHAL_CB cb;
    ULONG align_mask = f[1] & 0x0F;
    (void)flags;

    NdrpAlign(c, align_mask);
    switch (c->Pass) {
    case NDR_SIZE:
        if (wire_size) {
            NdrpTake(c, wire_size);
        } else {
            user_flags(c, &cb, f, USER_MARSHAL_CB_BUFFER_SIZE);
            m->BufferLength = q->pfnBufferSize(&cb.Flags, m->BufferLength, memory);
        }
        break;
    case NDR_MARSHAL:
        user_flags(c, &cb, f, USER_MARSHAL_CB_MARSHALL);
        m->Buffer = q->pfnMarshall(&cb.Flags, m->Buffer, memory);
        break;
    case NDR_UNMARSHAL: {
        USHORT memory_size = *(const USHORT *)(f + 4);
        NDR_INPUT_CLEANUP *cleanup = c->Q->InputCleanup;
        NDR_INPUT_FREE *entry = NdrpReserveInput(cleanup, f);
        uchar *snapshot = NdrpReserveSnapshot(cleanup, memory_size);
        user_flags(c, &cb, f, USER_MARSHAL_CB_UNMARSHALL);
        /* The user routine's own resources are released by its free routine. */
        c->Q->InputCleanup = nullptr;
        __try {
            m->Buffer = q->pfnUnmarshall(&cb.Flags, m->Buffer, memory);
        } __finally {
            c->Q->InputCleanup = cleanup;
        }
        save_presented_value(entry, snapshot, memory, memory_size);
        break;
    }
    case NDR_MEMSIZE:
        if (!wire_size)
            NDR_RAISE(RPC_X_WRONG_STUB_VERSION);
        NdrpTake(c, wire_size);
        break;
    case NDR_FREE:
        user_flags(c, &cb, f, USER_MARSHAL_CB_FREE);
        q->pfnFree(&cb.Flags, memory);
        break;
    }
}

/*
 * when a user type's wire form is a pointer, the stub writes the pointer's referent in place of the object and the
 * routines write the pointee, which for an embedded object follows it like other embedded pointees. the memory form is
 * the same either way.
 */
void NdrpUserPointee(NDRC *c, uchar *object, PFORMAT_STRING f)
{
    user_object(c, object, f, 0);
}

static void user_marshal(NDRC *c, uchar **pm, PFORMAT_STRING f, ULONG flags)
{
    ULONG kind = f[1] & USER_MARSHAL_POINTER;
    ULONG memory_size = *(const USHORT *)(f + 4);
    PMIDL_STUB_MESSAGE m = c->M;
    /* the object itself is the user type, and unmarshaling needs its memory. */
    NdrpAllocObject(c, pm, memory_size, flags);
    if (!kind) {
        user_object(c, *pm, f, flags);
        return;
    }
    NdrpAlign(c, 3);
    switch (c->Pass) {
    case NDR_SIZE:
        NdrpTake(c, 4);
        break;
    case NDR_MARSHAL:
        NdrpU32(c, 0x20000 + 4 * m->UniquePtrCount++);
        break;
    case NDR_UNMARSHAL:
    case NDR_MEMSIZE:
        /* the referent is meaningless: the object is always there. */
        NdrpU32(c, 0);
        break;
    default:
        break;
    }
    if ((flags & NDRF_EMBEDDED) && c->Pass != NDR_FREE && (c->Q->Regions || c->Q->Draining || c->Q->Depth > 64))
        NdrpQueueUser(c, *pm, f);
    else
        user_object(c, *pm, f, flags);
}

/*
 * transmit_as: the stub's routines turn the presented type into the transmitted one on the way out, and back on the way
 * in. the transmitted object is walked by itself, pointees included, since the routines free it right after.
 */
static void walk_isolated(PMIDL_STUB_MESSAGE m, NDR_PASS pass, uchar **memory, PFORMAT_STRING f, ULONG flags,
                          NDR_INPUT_CLEANUP *cleanup)
{
    NDR_QUEUE *saved = m->pPointerQueueState;
    m->pPointerQueueState = nullptr;
    __try {
        NdrpWalkWithInput(m, pass, memory, f, flags, cleanup);
    }
    __finally {
        m->pPointerQueueState = saved;
    }
}

static void free_transmitted(PMIDL_STUB_MESSAGE m, uchar *object, PFORMAT_STRING format)
{
    walk_isolated(m, NDR_FREE, &object, format, 0, nullptr);
    if (!NdrpInBuffer(m, object))
        NdrpFree(m, object);
}

static void transmit_as(NDRC *c, uchar **pm, PFORMAT_STRING f, ULONG flags)
{
    PMIDL_STUB_MESSAGE m = c->M;
    const XMIT_ROUTINE_QUINTUPLE *q = &m->StubDesc->aXmitQuintuple[*(const USHORT *)(f + 2)];
    USHORT presented_size = *(const USHORT *)(f + 4);
    PFORMAT_STRING xmit = f + 8 + *(const short *)(f + 8);
    uchar *saved_presented = m->pPresentedType;
    uchar *saved_transmit = m->pTransmitType;

    NdrpAlign(c, f[1] & 0x0F);
    switch (c->Pass) {
    case NDR_SIZE:
    case NDR_MARSHAL: {
        m->pPresentedType = *pm;
        m->pTransmitType = nullptr;
        q->pfnTranslateToXmit(m);
        uchar *object = m->pTransmitType;
        walk_isolated(m, c->Pass, &object, xmit, 0, nullptr);
        m->pTransmitType = object;
        q->pfnFreeXmit(m);
        break;
    }
    case NDR_UNMARSHAL: {
        uchar *object = nullptr;
        NDR_INPUT_CLEANUP transmitted;
        NdrpInitInputs(&transmitted, m->pfnFree);
        NDR_INPUT_CLEANUP *cleanup = c->Q->InputCleanup;
        __try {
            walk_isolated(m, NDR_UNMARSHAL, &object, xmit, NDRF_MUSTALLOC, &transmitted);
            uchar *presented = NdrpAllocObject(c, pm, presented_size, flags);
            NDR_INPUT_FREE *entry = NdrpReserveInput(cleanup, f);
            uchar *snapshot = NdrpReserveSnapshot(cleanup, presented_size);
            m->pPresentedType = presented;
            m->pTransmitType = object;
            c->Q->InputCleanup = nullptr;
            q->pfnTranslateFromXmit(m);
            save_presented_value(entry, snapshot, presented, presented_size);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ULONG fault = GetExceptionCode();
            c->Q->InputCleanup = cleanup;
            /* The representation may be incomplete, so release only allocations recorded during decoding. */
            NdrpReleaseInputs(&transmitted, m);
            m->pPresentedType = saved_presented;
            m->pTransmitType = saved_transmit;
            NDR_RAISE(fault);
        }
        c->Q->InputCleanup = cleanup;
        NdrpReleaseInputs(&transmitted, nullptr);
        /* the stub frees what the transmitted object holds, not the routines. */
        free_transmitted(m, object, xmit);
        break;
    }
    case NDR_MEMSIZE: {
        uchar *object = nullptr;
        walk_isolated(m, NDR_MEMSIZE, &object, xmit, NDRF_MUSTALLOC, nullptr);
        NdrpAllocObject(c, pm, presented_size, flags);
        break;
    }
    case NDR_FREE:
        m->pPresentedType = *pm;
        q->pfnFreeInst(m);
        break;
    }
    m->pPresentedType = saved_presented;
    m->pTransmitType = saved_transmit;
}


void NdrpSpecial(NDRC *c, uchar **pm, PFORMAT_STRING f, ULONG flags)
{
    switch (f[0]) {
    case FC_RANGE:
        range(c, pm, f, flags);
        break;
    case FC_USER_MARSHAL:
        user_marshal(c, pm, f, flags);
        break;
    case FC_TRANSMIT_AS:
    case FC_REPRESENT_AS:
        transmit_as(c, pm, f, flags);
        break;
    case FC_BIND_CONTEXT:
        NdrpContextHandle(c, pm, f);
        break;
    case FC_BLKHOLE:
        /* a hole before a string, the string follows. */
        NdrpWalk(c, pm, f + 2 + *(const short *)(f + 2), flags);
        break;
    default:
        NDR_RAISE(RPC_X_WRONG_STUB_VERSION);
    }
}
