"""Exercise the Mewgenics fullscreen pointer correction without a guest.

Run with Python 3 and clang. The production helpers are read from host/linux/ui.c
so the test fails if the pointer transform and image-name matching drift.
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
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MIME_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define MIME_WIN_FULLSCREEN (1u << 9)
typedef struct { int32_t left, top, right, bottom; } MimeRect;
typedef struct {
    uint32_t flags;
    uint32_t image_chars;
    uint16_t image_path[512];
    MimeRect rect;
    MimeRect visible;
} MimeWinConfig;
typedef struct { MimeWinConfig config; } UiWindow;
'''
body = r'''
static unsigned failures;

static void check(int actual, int expected, const char *label)
{
    bool ok = actual == expected;
    printf("%s: %s (%d vs %d)\n", ok ? "PASS" : "FAIL", label, actual, expected);
    if (!ok)
        ++failures;
}

static void image(MimeWinConfig *c, const char *path)
{
    c->image_chars = (uint32_t)strlen(path);
    for (uint32_t i = 0; i < c->image_chars; i++)
        c->image_path[i] = (uint16_t)(unsigned char)path[i];
}

int main(void)
{
    UiWindow w = {0};
    MimeWinConfig *c = &w.config;
    c->flags = MIME_WIN_FULLSCREEN;
    c->rect = (MimeRect){0, 0, 2560, 1600};
    c->visible = c->rect;
    image(c, "Z:\\Program Files (x86)\\Steam\\steamapps\\common\\Mewgenics\\Mewgenics.exe");

    check(mewgenics_point_y(&w, 0), 80, "top row maps to the game's centered 16:9 top");
    check(mewgenics_point_y(&w, 800), 800, "center stays fixed");
    check(mewgenics_point_y(&w, 1600), 1520, "bottom row maps to the game's centered 16:9 bottom");

    c->flags = 0;
    check(mewgenics_point_y(&w, 123), 123, "windowed Mewgenics keeps ordinary coordinates");
    c->flags = MIME_WIN_FULLSCREEN;

    image(c, "Z:\\Games\\Other.exe");
    check(mewgenics_point_y(&w, 123), 123, "another program keeps ordinary coordinates");

    image(c, "Z:\\Games\\Mewgenics.exe");
    c->rect = (MimeRect){0, 0, 1920, 1080};
    c->visible = c->rect;
    check(mewgenics_point_y(&w, 123), 123, "16:9 fullscreen has no vertical overflow");

    c->rect = (MimeRect){0, 0, 3440, 1440};
    c->visible = c->rect;
    check(mewgenics_point_y(&w, 123), 123, "ultrawide horizontal overflow is left untouched");

    c->rect = (MimeRect){100, 200, 1700, 1400};
    c->visible = (MimeRect){0, 0, 1600, 1200};
    check(mewgenics_point_y(&w, 200), 350, "offset monitor top row uses the centered vertical offset");
    check(mewgenics_point_y(&w, 800), 800, "offset monitor center stays fixed");
    check(mewgenics_point_y(&w, 1400), 1250, "offset monitor bottom row uses the centered span");

    if (failures)
        printf("mewgenics letterbox host regression FAILED\n");
    return failures != 0;
}
'''

source = prefix + '\n'.join(function(name) for name in
                            ('visible_part', 'image_is', 'is_mewgenics_image', 'mewgenics_point_y')) + body
with tempfile.TemporaryDirectory(prefix='mime-mewgenics-letterbox-') as tmp:
    c_file = Path(tmp) / 'letterbox.c'
    exe = Path(tmp) / 'letterbox'
    c_file.write_text(source)
    subprocess.run(['clang', '-std=gnu23', '-O2', '-Wall', '-Wextra', '-Werror', str(c_file), '-lm', '-o', str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True)
