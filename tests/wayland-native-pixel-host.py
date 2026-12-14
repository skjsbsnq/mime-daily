"""Exercise the production Wayland native-pixel eligibility predicate without a guest.

Run with Python 3 and clang. This verifies fractional-DPI correction and rejects
cases where scaling, clipping, overlays, or a non-native size make it unsafe.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
ui = (root / 'host/linux/ui.c').read_text()


def function(name):
    match = re.search(rf'^static [^\n]+\b{name}\s*\([^)]*\)\s*\{{', ui, re.M)
    if not match:
        raise RuntimeError(f'cannot find production function {name}')
    start = match.start()
    opening = ui.index('{', match.start())
    depth = 0
    for pos in range(opening, len(ui)):
        if ui[pos] == '{':
            depth += 1
        elif ui[pos] == '}':
            depth -= 1
            if depth == 0:
                return ui[start:pos + 1]
    raise RuntimeError(f'unclosed production function {name}')


prefix = r'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define MIME_WIN_FULLSCREEN 8u
typedef struct { int32_t left, top, right, bottom; } MimeRect;
typedef struct { uint32_t flags, dpi, surface_dpi; } MimeWinConfig;
typedef struct { MimeWinConfig config; bool popup; int32_t logical_width, logical_height; } UiWindow;
typedef struct { bool top; void *viewport; } VkLayer;
typedef struct {
    uint32_t pixel_width, pixel_height;
    MimeRect host, area, client, visible;
    bool shown;
} MimeUiFrame;
'''
body = r'''
static MimeRect rect(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
    return (MimeRect){left, top, right, bottom};
}

static unsigned failures;

static void check(bool condition, const char *label)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition)
        ++failures;
}

int main(void)
{
    UiWindow w = {.logical_width = 1707, .logical_height = 1067};
    VkLayer layer = {.top = true, .viewport = (void *)1};
    MimeUiFrame frame = {
        .pixel_width = 2561, .pixel_height = 1601,
        .host = {0, 0, 2560, 1600}, .area = {0, 0, 2560, 1600},
        .client = {0, 0, 2560, 1600}, .visible = {0, 0, 2560, 1600}, .shown = true,
    };
    MimeRect dest = {0, 0, 1707, 1067}, image = {0, 0, 2560, 1600};

    /* A borderless client with exact full-area geometry need not set WS_FULLSCREEN. */
    check(native_pixel_layer(&w, &layer, &frame, dest, image),
          "borderless full-client surface corrects 150% rounding");

    w.config.flags = MIME_WIN_FULLSCREEN;
    check(native_pixel_layer(&w, &layer, &frame, dest, image),
          "explicit fullscreen keeps fractional-DPI correction");

    frame.pixel_width = 2560;
    frame.pixel_height = 1600;
    check(native_pixel_layer(&w, &layer, &frame, dest, image), "exact native size remains eligible");

    frame.pixel_width = 2563;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "larger resolution mismatch is not corrected");
    frame.pixel_width = 2561;

    w.config.dpi = 144;
    w.config.surface_dpi = 96;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "intentional surface stretch remains filtered");
    w.config.dpi = 0;
    w.config.surface_dpi = 0;

    w.popup = true;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "popup is excluded");
    w.popup = false;
    layer.top = false;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "underlay is excluded");
    layer.top = true;
    layer.viewport = NULL;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "layer without viewport is excluded");
    layer.viewport = (void *)1;

    frame.visible.right = 2559;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "partially visible layer is excluded");
    frame.visible.right = 2560;
    dest.right = 1706;
    check(!native_pixel_layer(&w, &layer, &frame, dest, image), "non-full-client destination is excluded");

    return failures != 0;
}
'''

source = prefix + function('surface_stretch') + '\n' + function('native_pixel_layer') + body
with tempfile.TemporaryDirectory(prefix='mime-native-pixel-') as tmp:
    c_file = Path(tmp) / 'native-pixel.c'
    exe = Path(tmp) / 'native-pixel'
    c_file.write_text(source)
    subprocess.run(['clang', '-std=gnu23', '-g', '-O1', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', str(c_file), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([exe], timeout=10).returncode)
