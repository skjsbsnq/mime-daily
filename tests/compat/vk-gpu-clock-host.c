/* Host-side checks of the timestamp math, independent of a Vulkan driver. */
#include <assert.h>
#include <stdio.h>
#include <mime/vk_gpu_clock.h>

int main(void)
{
    uint64_t ns = 0;
    assert(!mime_vk_timestamp_supported(0, 1.));
    assert(!mime_vk_timestamp_supported(65, 1.));
    assert(!mime_vk_timestamp_supported(64, 0.));
    assert(!mime_vk_timestamp_supported(64, -1.));
    assert(mime_vk_timestamp_delta((MimeVkTimestamp){4, 1}, (MimeVkTimestamp){9, 1}, 64, 2., 100., &ns));
    assert(ns == 10);
    assert(mime_vk_timestamp_delta((MimeVkTimestamp){254, 1}, (MimeVkTimestamp){2, 1}, 8, 2., 16., &ns));
    assert(ns == 8);
    assert(mime_vk_timestamp_delta((MimeVkTimestamp){UINT64_MAX, 1}, (MimeVkTimestamp){1, 1}, 64, .5, 3., &ns));
    assert(ns == 1);
    assert(!mime_vk_timestamp_delta((MimeVkTimestamp){254, 1}, (MimeVkTimestamp){2, 1}, 8, 2., 512., &ns));
    assert(!mime_vk_timestamp_delta((MimeVkTimestamp){254, 1}, (MimeVkTimestamp){2, 1}, 8, 2., 4., &ns));
    assert(!mime_vk_timestamp_delta((MimeVkTimestamp){4, 1}, (MimeVkTimestamp){9, 0}, 64, 2., 100., &ns));
    assert(!mime_vk_timestamp_delta((MimeVkTimestamp){4, 0}, (MimeVkTimestamp){9, 1}, 64, 2., 100., &ns));
    puts("vk-gpu-clock-host: PASS");
}
