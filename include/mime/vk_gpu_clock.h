/* Timestamp math shared by the two sides of the Vulkan presentation path. */
#ifndef MIME_VK_GPU_CLOCK_H
#define MIME_VK_GPU_CLOCK_H

#include <float.h>
#include <stdint.h>

/* Layout of a 64-bit query result with its availability word. */
typedef struct MimeVkTimestamp {
    uint64_t ticks, available;
} MimeVkTimestamp;

static inline bool mime_vk_timestamp_supported(uint32_t bits, double period)
{
    return bits && bits <= 64 && period > 0 && period <= FLT_MAX;
}

/* upper_ns bounds the GPU interval using elapsed CPU time on one CPU clock,
 * not a subtraction between CPU and GPU epochs. Reject ambiguity if the
 * interval might span a full wrap. period is nanoseconds per device tick. */
static inline bool mime_vk_timestamp_delta(MimeVkTimestamp first, MimeVkTimestamp last,
                                           uint32_t bits, double period, double upper_ns, uint64_t *ns)
{
    if (!first.available || !last.available || !mime_vk_timestamp_supported(bits, period))
        return false;
    uint64_t mask = UINT64_MAX >> (64 - bits);
    double wrap = ((double)mask + 1) * period;
    if (!(upper_ns >= 0 && upper_ns < wrap))
        return false;
    double delta = (double)((last.ticks - first.ticks) & mask) * period;
    /* One device tick of quantization; also keep the integer cast defined. */
    if (delta > upper_ns + period || delta >= 0x1p64)
        return false;
    *ns = (uint64_t)delta;
    return true;
}

#endif
