/* Production geometry predicate, with no driver/VM calls. The native OPAQUE
 * capability is independently required by make_swapchain. */
#include "../../host/vulkan/vkwsi.c"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    Swapchain s = {};
    MimeUiFrame f = {.shown = true, .subsurface = true, .pixel_width = 2400, .pixel_height = 1350,
        .area = {0, 0, 2400, 1350}, .opaque = {0, 0, 2400, 1350}, .client = {0, 0, 2400, 1350}};
    assert(full_opaque_frame(&s, &f));
#define REJECT(field, value) do { typeof(field) old = field; field = value; \
    assert(!full_opaque_frame(&s, &f)); field = old; } while (0)
    REJECT(s.premultiplied, true); REJECT(s.space, SPACE_SCRGB); REJECT(s.flip, true);
    REJECT(f.shown, false); REJECT(f.subsurface, false);
    REJECT(f.pixel_width, 0); REJECT(f.pixel_height, 0);
    REJECT(f.area.right, 0); REJECT(f.area.bottom, 0);
    REJECT(f.opaque.left, 1); REJECT(f.opaque.top, 1);
    REJECT(f.opaque.right, 2399); REJECT(f.opaque.bottom, 1349);
    REJECT(f.client.left, 1); REJECT(f.client.top, 1);
    REJECT(f.client.right, 2399); REJECT(f.client.bottom, 1349);
    f.opaque = (MimeRect){}; assert(full_opaque_frame(&s, &f));
    f.opaque = f.area;
    unsigned seed = 17;
    for (unsigned i = 0; i < 100000; i++) {
        seed = seed * 1664525u + 1013904223u;
        int x = (int)(seed % 4096) - 2048, y = (int)((seed >> 16) % 4096) - 2048;
        int w = 1 + seed % 8192, h = 1 + (seed >> 8) % 8192;
        f.area = (MimeRect){x, y, x + w, y + h};
        f.opaque = f.client = f.area;
        assert(full_opaque_frame(&s, &f));
        /* Every one-pixel gap must go back to the alpha mask, including the
         * exposed margin of a retained larger layer after a guest resize. */
        REJECT(f.opaque.right, x + w - 1); REJECT(f.client.bottom, y + h - 1);
        f.client = (MimeRect){x - 1, y - 1, x + w + 1, y + h + 1};
        f.opaque = f.client;
        assert(full_opaque_frame(&s, &f));
    }
    printf("PASS opaque coverage: 400019 production predicate checks; no GPU coverage claimed\n");
}
