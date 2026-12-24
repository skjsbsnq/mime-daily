"""Check the guest GL producer with a synchronous mock of the host wake-up."""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
source = (root / 'guest/opengl32/channel.c').read_text()
ring = source[source.index('void gl_publish('):source.index('/* ---------------------------------------------------------------- fences */')]
threshold = next(l for l in source.splitlines() if l.startswith('#define PUBLISH_BYTES '))
prefix = r'''
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mime/gpu.h>

typedef int BOOL;
#define TRUE 1
#define FALSE 0
static MimeGpuHeader hdr;
static _Alignas(16) unsigned char ring[MIME_GPU_RING_SIZE];
static struct {
    bool open;
    uint64_t put, published, limit;
    MimeGpuHeader *hdr;
    unsigned char *ring;
    bool attachments_dirty;
    uint32_t image_write_serial;
} GlDev = {.open = true, .hdr = &hdr, .ring = ring};
static unsigned kicks, failures;
static uint64_t observed;
static void NtGdiMimeGpuKick(void)
{
    ++kicks;
    observed = __atomic_load_n(&hdr.put, __ATOMIC_ACQUIRE);
}
static void NtYieldExecution(void) { abort(); }
static void check(bool pass, const char *name)
{
    printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}
'''
emit = r'''
static inline void *gl_emit(uint32_t op, uint32_t size)
{
    if (!GlDev.open || GlDev.hdr->lost || size > MIME_GPU_MAX_RECORD)
        return gl_discard_record(size);
    size = (size + 7) & ~7u;
    if (GlDev.put + size > GlDev.limit && !gl_make_space(size))
        return gl_discard_record(size);
    if (op == MIME_GPU_TEXTURE_CREATE || op == MIME_GPU_TEXTURE_DESTROY ||
        op == MIME_GPU_TEXTURE_BUFFER || op == MIME_GPU_TEXTURE_VIEW ||
        op == MIME_GPU_SURFACE_CONFIG || op == MIME_GPU_SURFACE_DESTROY)
        GlDev.attachments_dirty = TRUE;
    if (op == MIME_GPU_COPY_IMAGE || op == MIME_GPU_DISPATCH ||
        op == MIME_GPU_DISPATCH_INDIRECT)
        GlDev.image_write_serial++;
    uint64_t pos = GlDev.put % MIME_GPU_RING_SIZE;
    MimeGpuCmd *cmd = (MimeGpuCmd *)(GlDev.ring + pos);
    if (op == MIME_GPU_SET_UNIFORMS && size >= sizeof(MimeGpuSetUniforms))
        ((MimeGpuSetUniforms *)cmd)->pad = 0;
    else
        __builtin_memset(cmd, 0, size);
    cmd->op = op;
    cmd->size = size;
    GlDev.put += size;
    return cmd;
}
'''
cases = r'''
int main(void)
{
    hdr.host_idle = 1;
    uint32_t size = (sizeof(MimeGpuSurfaceConfig) + 7) & ~7u;
    gl_emit(MIME_GPU_NOP, PUBLISH_BYTES - size);
    MimeGpuSurfaceConfig *sc = gl_emit(MIME_GPU_SURFACE_CONFIG, sizeof(*sc));
    check(GlDev.put == PUBLISH_BYTES && !hdr.put && !kicks,
          "threshold does not publish a surface command with unfilled payload");
    sc->id = 17;
    sc->width = 2560;
    sc->height = 1600;
    gl_emit(MIME_GPU_NOP, sizeof(MimeGpuCmd));
    check(hdr.put == PUBLISH_BYTES && observed == hdr.put && kicks == 1 &&
          sc->id == 17 && sc->width == 2560 && sc->height == 1600,
          "next reservation publishes the completed surface command only");
    gl_publish();
    check(hdr.put == GlDev.put && kicks == 2, "explicit flush still publishes the tail");

    uint64_t end = MIME_GPU_RING_SIZE - sizeof(MimeGpuCmd);
    hdr.get = hdr.put = GlDev.put = GlDev.published = end;
    sc = gl_emit(MIME_GPU_SURFACE_CONFIG, sizeof(*sc));
    MimeGpuCmd *pad = (MimeGpuCmd *)(ring + end);
    check((void *)sc == ring && pad->op == MIME_GPU_NOP && pad->size == sizeof(*pad) && hdr.put == end,
          "wrap leaves a complete padding record and keeps the new payload unpublished");
    sc->id = 19;
    gl_publish();
    check(hdr.put == MIME_GPU_RING_SIZE + size && sc->id == 19, "completed wrapped record is published");
    return failures != 0;
}
'''

with tempfile.TemporaryDirectory(prefix='mime-gl-ring-') as tmp:
    src = Path(tmp) / 'ring.c'
    exe = src.with_suffix('')
    src.write_text(prefix + threshold + '\n' + ring + emit + cases)
    subprocess.run(['clang', '-std=gnu23', '-I', str(root / 'include'), '-O1', '-g',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all', str(src), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([exe], timeout=8).returncode)
