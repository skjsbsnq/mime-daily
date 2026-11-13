#include "compound.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void *alloc(size_t n) { return calloc(1, n); }
static uint32_t u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int visit(const uint8_t *dir, uint32_t id, uint32_t count, unsigned *seen, int red) {
    if (id == UINT32_MAX)
        return 1;
    if (id == 0 || id > count || seen[id]++)
        return -10000;
    const uint8_t *e = dir + (size_t)id * 128;
    int color = e[67];
    if (color > 1 || (red && !color))
        return -10000;
    int a = visit(dir, u32(e + 68), count, seen, !color), b = visit(dir, u32(e + 72), count, seen, !color);
    if (a < 0 || a != b)
        return -10000;
    return a + color;
}
int main(void) {
    const size_t lengths[] = {0, 1, 63, 64, 65, 4095, 4096, 9000};
    unsigned char data[9000];
    for (int i = 0; i < 9000; i++)
        data[i] = (unsigned char)(i * 17);
    for (unsigned n = 1; n <= 256; n++) {
        MIME_CFB_NODE *nodes = calloc(n, sizeof(*nodes));
        for (unsigned i = 0; i < n; i++) {
            char name[32];
            snprintf(name, sizeof(name), "Stream%04u", i);
            for (unsigned j = 0; name[j]; j++)
                nodes[i].Name[j] = name[j];
            nodes[i].Type = 2;
            nodes[i].Data = data;
            nodes[i].Size = lengths[i % 8];
            nodes[i].Next = i + 1 < n ? nodes + i + 1 : NULL;
        }
        uint8_t *out = NULL;
        size_t size = 0;
        if (!MimeCfbWrite(nodes, NULL, alloc, free, &out, &size))
            return 1;
        const uint8_t *dir = out + ((size_t)u32(out + 48) + 1) * 512;
        unsigned *seen = calloc(n + 1, sizeof(*seen));
        if (dir[67] != 1 || dir[(size_t)u32(dir + 76) * 128 + 67] != 1 || visit(dir, u32(dir + 76), n, seen, 0) < 0) {
            fprintf(stderr, "red-black violation count=%u\n", n);
            return 2;
        }
        for (unsigned i = 1; i <= n; i++)
            if (seen[i] != 1)
                return 3;
        MIME_CFB f = {0};
        if (!MimeCfbOpen(&f, out, size, alloc, free))
            return 4;
        for (unsigned i = 1; i <= n; i++) {
            MIME_CFB_ENTRY e;
            unsigned char readback[9000];
            if (!MimeCfbEntry(&f, i, &e) || !MimeCfbRead(&f, &e, readback, sizeof(readback)) ||
                memcmp(readback, data, e.Size))
                return 5;
        }
        MimeCfbClose(&f);
        free(seen);
        free(out);
        free(nodes);
    }
    puts("CFB RED-BLACK / SMALL-LARGE STREAM REGRESSION PASS (1..256 nodes)");
    return 0;
}
