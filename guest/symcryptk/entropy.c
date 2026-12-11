#include <mime/ddk.h>
#include "rtl.h"

typedef void (*ENTROPY_CALLBACK)(const UCHAR *, SIZE_T, ULONG, ULONG64);

/* The caller owns 384 resident bytes per processor, including the DPC. */
typedef struct ENTROPY_ACCUMULATOR {
    ULONG64 Pool[32];
    KDPC Dpc;
    ULONG64 Samples, HealthFailures;
    ULONG64 *RawSamples;
    ULONG64 RawSampleLimit;
    ULONG Id, DroppedBatches;
    BOOLEAN DpcQueued;
    ULONG ProducerBusy, PublishedBank, ActiveBank;
    ULONG64 BatchEnd;
} ENTROPY_ACCUMULATOR;
MIME_FIELD_AT(ENTROPY_ACCUMULATOR, Samples, 320);
MIME_FIELD_AT(ENTROPY_ACCUMULATOR, DpcQueued, 360);
MIME_STATIC_ASSERT(sizeof(ENTROPY_ACCUMULATOR) <= 384, "kernel accumulator storage");

static ENTROPY_CALLBACK callback;
static ULONG next_processor;

BOOLEAN SymCryptEntropyAccumulatorGlobalSetCallbackProvideEntropyFn(ENTROPY_CALLBACK sink)
{
    ENTROPY_CALLBACK empty = nullptr;
    return sink && __atomic_compare_exchange_n(&callback, &empty, sink, FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static void NTAPI deliver_batch(PKDPC dpc, PVOID context, PVOID arg1, PVOID arg2)
{
    ENTROPY_ACCUMULATOR *state = context;
    ULONG bank = __atomic_load_n(&state->PublishedBank, __ATOMIC_ACQUIRE);
    if (!bank)
        return;
    ULONG64 *words = state->Pool + 16 * (bank - 1);
    ENTROPY_CALLBACK sink = __atomic_load_n(&callback, __ATOMIC_ACQUIRE);
    /* A virtual counter has no established min-entropy. Its samples can be mixed as additional input. */
    sink((const UCHAR *)words, 16 * sizeof(*words), 0, state->BatchEnd);
    memset(words, 0, 16 * sizeof(*words));
    __atomic_store_n(&state->PublishedBank, 0, __ATOMIC_RELEASE);
}

void SymCryptEntropyAccumulatorInit0(PVOID accumulator)
{
    ENTROPY_ACCUMULATOR *state = accumulator;
    memset(state, 0, 384);
    KeInitializeDpc(&state->Dpc, deliver_batch, state);
}

NTSTATUS SymCryptEntropyAccumulatorInit1(PVOID accumulator, ULONG64 raw_samples)
{
    if (!accumulator)
        return STATUS_INVALID_PARAMETER;
    if (raw_samples)
        return STATUS_NOT_SUPPORTED;
    ENTROPY_ACCUMULATOR *state = accumulator;
    state->Id = __atomic_fetch_add(&next_processor, 1, __ATOMIC_RELAXED);
    return STATUS_SUCCESS;
}

void SymCryptEntropyAccumulatorAccumulateSample(PVOID accumulator)
{
    ENTROPY_ACCUMULATOR *state = accumulator;
    if (!state || !__atomic_load_n(&callback, __ATOMIC_ACQUIRE))
        return;
    ULONG idle = 0;
    /* A nested interrupt must never spin waiting for the interrupted producer. */
    if (!__atomic_compare_exchange_n(&state->ProducerBusy, &idle, 1, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    ULONG position = (ULONG)(state->Samples & 1023);
    ULONG bank = state->ActiveBank;
    ULONG64 *word = &state->Pool[16 * bank + (position >> 6)];
    ULONG64 previous = (position & 63) ? *word : 0;
    *word = (ULONG64)KeQueryPerformanceCounter(nullptr).QuadPart ^ ((previous >> 19) | (previous << 45));
    state->Samples++;
    if (position == 1023) {
        if (__atomic_load_n(&state->PublishedBank, __ATOMIC_ACQUIRE)) {
            state->DroppedBatches++;
        } else {
            state->BatchEnd = state->Samples;
            state->ActiveBank ^= 1;
            __atomic_store_n(&state->PublishedBank, bank + 1, __ATOMIC_RELEASE);
            if (!KeInsertQueueDpc(&state->Dpc, nullptr, nullptr)) {
                state->DroppedBatches++;
                __atomic_store_n(&state->PublishedBank, 0, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&state->ProducerBusy, 0, __ATOMIC_RELEASE);
}
