"""Exercise production Wayland work-area propagation and toplevel centering helpers without a guest.

Run with Python 3 and clang. Verifies:
- work_center_of_rect computes the work-area centre with non-zero work_x/work_y and falls back to output bounds.
- release_resize_center_main restores TOP_LEFT resize anchor and unsets placement anchor (unless tray_anchored).
- output_info preserves Cutefish work_area origin/size when work_have is set, validates bounds, and keeps
  maximized-configure work_w/work_h fallback when work_have is false.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
ui = (root / 'host/linux/ui.c').read_text()
wl = (root / 'host/linux/wayland.c').read_text()


def extract_function(src, name):
    match = re.search(rf'^static [^\n]+\b{name}\s*\([^)]*\)\s*\n?\{{', src, re.M)
    if not match:
        raise RuntimeError(f'cannot find production function {name}')
    start = match.start()
    opening = src.index('{', match.start())
    depth = 0
    for pos in range(opening, len(src)):
        if src[pos] == '{':
            depth += 1
        elif src[pos] == '}':
            depth -= 1
            if depth == 0:
                return src[start:pos + 1]
    raise RuntimeError(f'unclosed production function {name}')


prefix = r'''#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MIME_MAX_MONITORS 8
#define MIME_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define nullptr NULL

typedef struct { int32_t left, top, right, bottom; } MimeRect;
typedef struct {
    uint32_t id;
    void *output;
    int x, y, width, height;
    int work_x, work_y, work_width, work_height;
    int usable_w, usable_h;
    double scale;
    double refresh;
    char name[32];
} MimeWlOutput;

typedef struct UiWindow {
    uint32_t id;
    void *window;
    bool popup;
    bool tray_anchored;
    bool center_resize;
} UiWindow;

typedef struct Output {
    uint32_t id;
    void *output;
    int x, y, mode_w, mode_h, refresh, scale, transform;
    bool logical;
    int lx, ly, lw, lh;
    int work_x, work_y, work_w, work_h;
    int usable_w, usable_h;
    bool work_have;
    char name[32];
    bool listed;
} Output;

typedef struct WorkHint {
    char name[32];
    int x, y, w, h;
    bool used;
} WorkHint;

static struct {
    WorkHint work_hints[16];
    int probe_bounds_w, probe_bounds_h;
    Output *primary;
} g;

static void mime_strlcpy(char *dst, const char *src, size_t n)
{
    if (!n)
        return;
    size_t len = strlen(src);
    if (len >= n)
        len = n - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static Output *primary_output(void) { return g.primary; }

static MimeWlOutput mock_outputs[MIME_MAX_MONITORS];
static uint32_t mock_output_count;
static uint32_t mock_display_id;

static uint32_t display_of_rect(const MimeRect *r)
{
    (void)r;
    return mock_display_id;
}

static uint32_t mime_wl_outputs(MimeWlOutput *out, uint32_t cap)
{
    uint32_t n = mock_output_count < cap ? mock_output_count : cap;
    memcpy(out, mock_outputs, n * sizeof(*out));
    return n;
}

static UiWindow *mock_win;
static int resize_center_calls;
static bool last_resize_center;
static int center_anchor_calls;
static bool last_center_anchor;

static UiWindow *find_window(uint32_t id)
{
    return mock_win && mock_win->id == id ? mock_win : NULL;
}

static void mime_wl_window_resize_center(void *w, bool enable)
{
    (void)w;
    ++resize_center_calls;
    last_resize_center = enable;
}

static void mime_wl_window_center_anchor(void *w, bool enable, int x, int y)
{
    (void)w;
    (void)x;
    (void)y;
    ++center_anchor_calls;
    last_center_anchor = enable;
}
'''

body = r'''
static unsigned failures;

static void check(bool cond, const char *label)
{
    printf("%s: %s\n", cond ? "PASS" : "FAIL", label);
    if (!cond)
        ++failures;
}

int main(void)
{
    /* 1. work_center_of_rect uses work_x/work_y + work_width/work_height when valid. */
    mock_output_count = 1;
    mock_display_id = 1;
    mock_outputs[0] = (MimeWlOutput){
        .id = 1, .x = 0, .y = 0, .width = 1707, .height = 1067,
        .work_x = 0, .work_y = 32, .work_width = 1707, .work_height = 959,
    };
    MimeRect r = {0, 0, 1280, 800};
    int cx = 0, cy = 0;
    check(work_center_of_rect(&r, &cx, &cy) && cx == 853 && cy == 511,
          "work_center_of_rect centres inside Cutefish work area [0,32,1707,959]");

    /* 2. work_center_of_rect falls back to full output bounds when work size is unknown. */
    mock_outputs[0].work_width = 0;
    mock_outputs[0].work_height = 0;
    check(work_center_of_rect(&r, &cx, &cy) && cx == 853 && cy == 533,
          "work_center_of_rect falls back to output bounds when work area absent");

    /* 3. release_resize_center_main restores TOP_LEFT and unsets placement anchor for normal windows. */
    UiWindow normal = {.id = 7, .window = (void *)1, .popup = false, .tray_anchored = false, .center_resize = true};
    mock_win = &normal;
    resize_center_calls = center_anchor_calls = 0;
    last_resize_center = last_center_anchor = true;
    release_resize_center_main((void *)(uintptr_t)7);
    check(!normal.center_resize && resize_center_calls == 1 && !last_resize_center &&
          center_anchor_calls == 1 && !last_center_anchor,
          "release_resize_center_main clears resize center and placement anchor on normal toplevel");

    /* 4. release_resize_center_main preserves tray anchor if window became tray-anchored. */
    UiWindow tray = {.id = 8, .window = (void *)1, .popup = false, .tray_anchored = true, .center_resize = true};
    mock_win = &tray;
    resize_center_calls = center_anchor_calls = 0;
    release_resize_center_main((void *)(uintptr_t)8);
    check(!tray.center_resize && resize_center_calls == 1 && center_anchor_calls == 0,
          "release_resize_center_main keeps placement anchor when tray_anchored");

    /* 5. output_apply_work + output_info propagate Cutefish work_area origin and size. */
    memset(&g, 0, sizeof(g));
    g.work_hints[0] = (WorkHint){.x = 0, .y = 32, .w = 1707, .h = 959, .used = true};
    mime_strlcpy(g.work_hints[0].name, "eDP-1", sizeof(g.work_hints[0].name));
    Output o = {
        .id = 1, .mode_w = 2560, .mode_h = 1600, .refresh = 60000, .scale = 2,
        .logical = true, .lx = 0, .ly = 0, .lw = 1707, .lh = 1067,
    };
    mime_strlcpy(o.name, "eDP-1", sizeof(o.name));
    g.primary = &o;
    output_apply_work(&o);
    MimeWlOutput info;
    output_info(&o, &info);
    check(o.work_have && info.work_x == 0 && info.work_y == 32 &&
          info.work_width == 1707 && info.work_height == 959,
          "output_info propagates Cutefish work_area origin and size");

    /* 6. Non-Cutefish maximized-configure fallback still works when work_have is false. */
    Output o2 = {
        .id = 2, .mode_w = 1920, .mode_h = 1080, .refresh = 60000, .scale = 1,
        .logical = true, .lx = 100, .ly = 50, .lw = 1920, .lh = 1080,
        .work_w = 1920, .work_h = 1032, .work_have = false,
    };
    output_info(&o2, &info);
    check(info.work_x == 100 && info.work_y == 50 &&
          info.work_width == 1920 && info.work_height == 1032,
          "output_info keeps non-Cutefish maximized work_w/work_h fallback");

    /* 7. Out-of-bounds work_x/work_y from a stale hint does not underflow output origin. */
    o.work_x = -20;
    o.work_y = -10;
    output_info(&o, &info);
    check(info.work_x == 0 && info.work_y == 0 &&
          info.work_width == 1707 && info.work_height == 959,
          "output_info guards against out-of-bounds work origin");

    return failures != 0;
}
'''

source = (
    prefix
    + extract_function(ui, 'work_center_of_rect') + '\n'
    + extract_function(ui, 'release_resize_center_main') + '\n'
    + extract_function(wl, 'valid_work_size') + '\n'
    + extract_function(wl, 'output_apply_work') + '\n'
    + extract_function(wl, 'output_info') + '\n'
    + body
)

with tempfile.TemporaryDirectory(prefix='mime-window-center-') as tmp:
    c_file = Path(tmp) / 'window-center.c'
    exe = Path(tmp) / 'window-center'
    c_file.write_text(source)
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', str(c_file), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
