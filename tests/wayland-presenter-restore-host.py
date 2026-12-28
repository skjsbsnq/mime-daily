"""Check Linux UI presenter lifecycle without a running compositor or guest.

Run with Python 3 and clang. An optional source path tests another checkout.
This is a state regression, not a pixel or WSI integration test.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

# Compile the relevant production branches with stubs so the test doesn't copy
# the visibility predicate it is checking, or link a full Wayland/Vulkan stack.
root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
ui = (root / 'host/linux/ui.c').read_text()
config_at = ui.index('static void apply_config(')
start = ui.index('    note_pointer_config(w, cfg->flags);', config_at)
prior = re.search(r'    (?:const )?bool guest_was_minimized = [^;]+;\n$', ui[config_at:start])
if prior:
    start = config_at + prior.start()
stop = ui.index('    w->configured = true;', start) + len('    w->configured = true;')
hide_start = ui.index('static void hide_host(UiWindow *w)\n{')
hide_host = ui[hide_start:ui.index('\n}', hide_start) + 2] + '\n'
pre_update = ui[start:stop] + '\n'
a = ui.index('    if (cfg->flags & MIME_WIN_MINIMIZED) {\n        if (cfg->flags & MIME_WIN_VISIBLE) {', stop)
b = ui.index('    bool fullscreen = ', a)

prefix = r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define MIME_WIN_VISIBLE 1u
#define MIME_WIN_MINIMIZED 2u
#define MIME_WIN_MAXIMIZED 4u
#define MIME_WIN_FULLSCREEN 8u
#define MIME_WIN_ACTIVATE 16u
#define MIME_WIN_NOACTIVATE (1u << 16)

typedef struct { uint32_t flags; } MimeWinConfig;
typedef struct { bool minimized; } MockWayland;
typedef struct {
    pthread_mutex_t lock;
    MimeWinConfig config;
    MockWayland *window;
    uint32_t id;
    bool vk, shown, configured, popup, layer, maximized, says_maximized;
    uint64_t shown_ms;
    int geometry_w, geometry_h;
} UiWindow;
static bool presenter_hidden, presenter_keep_images;
static unsigned hidden_calls, minimized_calls, shown_calls, native_unminimize_calls, failures;
static void note_pointer_config(UiWindow *w, uint32_t flags) {}
static void mark_dirty(UiWindow *w) {}
static void set_geometry(UiWindow *w) {}
static void reset_placeholder(UiWindow *w) {}
static uint64_t now_ms(void) { return 10; }
static void show_host(UiWindow *w) {}
static void raise_window(UiWindow *w) {}
static void mime_wl_window_show(MockWayland *w) {}
static void mime_wl_window_hide(MockWayland *w) {}
static void mime_wl_window_prepare(MockWayland *w) {}
static void mime_wl_window_maximize(MockWayland *w, bool v) {}
static void mime_wl_window_minimize(MockWayland *w) { w->minimized = true; }
static bool mime_wl_window_minimized(const MockWayland *w) { return w->minimized; }
static void unminimize(UiWindow *w, bool active) { ++native_unminimize_calls; w->window->minimized = false; }
static void mime_vk_window_hidden(uint32_t id) { assert(id == 17); presenter_hidden = true; presenter_keep_images = false; ++hidden_calls; }
static void mime_vk_window_minimized(uint32_t id) { assert(id == 17); presenter_hidden = true; presenter_keep_images = true; ++minimized_calls; }
static void mime_vk_window_shown(uint32_t id) { assert(id == 17); presenter_hidden = false; presenter_keep_images = false; ++shown_calls; }
''' + hide_host + r'''
static void configure(UiWindow *w, uint32_t flags)
{
    const MimeWinConfig cfg_value = {.flags = flags}, *cfg = &cfg_value;
    bool prepare_popup = false;
'''
body = r'''
}
static void check(bool ok, const char *name)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}
static void reset(UiWindow *w, MockWayland *native, bool vk)
{
    presenter_hidden = false;
    presenter_keep_images = false;
    hidden_calls = minimized_calls = shown_calls = native_unminimize_calls = 0;
    native->minimized = false;
    w->vk = vk;
    w->shown = w->configured = true;
    w->config.flags = MIME_WIN_VISIBLE;
}
int main(void)
{
    MockWayland native = {};
    UiWindow w = {.window = &native, .id = 17, .lock = PTHREAD_MUTEX_INITIALIZER};
    reset(&w, &native, true);
    configure(&w, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED);
    check(presenter_hidden && presenter_keep_images && minimized_calls == 1 && !hidden_calls && w.shown,
          "visible minimize suspends presenter while keeping swapchain buffer");
    native.minimized = false; /* xdg_configure consumed ACTIVATED first; no resize. */
    configure(&w, MIME_WIN_VISIBLE | MIME_WIN_ACTIVATE);
    check(!presenter_hidden && !presenter_keep_images && shown_calls == 1 && !native_unminimize_calls,
          "compositor-first restore resumes presenter without remapping");
    configure(&w, MIME_WIN_VISIBLE);
    check(shown_calls <= 1, "ordinary config does not repeatedly reshow the window");

    reset(&w, &native, true);
    configure(&w, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED);
    configure(&w, MIME_WIN_VISIBLE);
    check(!presenter_hidden && shown_calls == 1 && native_unminimize_calls == 1,
          "guest-first restore still performs native unminimize");

    reset(&w, &native, true);
    configure(&w, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED);
    native.minimized = false;
    configure(&w, 0);
    check(presenter_hidden && !presenter_keep_images && hidden_calls == 1 && !w.shown && !shown_calls,
          "explicitly hidden window releases images and stays suspended");
    configure(&w, MIME_WIN_VISIBLE);
    check(!presenter_hidden && shown_calls == 1, "normal show still resumes a hidden presenter");

    reset(&w, &native, true);
    configure(&w, MIME_WIN_MINIMIZED);
    check(presenter_hidden && !presenter_keep_images && hidden_calls == 1 && !minimized_calls && !w.shown,
          "hidden minimized window uses hidden path to release images");

    reset(&w, &native, false);
    configure(&w, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED);
    native.minimized = false;
    configure(&w, MIME_WIN_VISIBLE);
    check(!shown_calls && !hidden_calls && !minimized_calls, "software-only window does not receive GPU callbacks");
    pthread_mutex_destroy(&w.lock);
    return failures != 0;
}
'''

with tempfile.TemporaryDirectory(prefix='mime-presenter-restore-') as tmp:
    source = Path(tmp) / 'presenter-restore.c'
    exe = Path(tmp) / 'presenter-restore'
    source.write_text(prefix + pre_update + ui[a:b] + body)
    subprocess.run(['clang', '-std=gnu23', '-pthread', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(source), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([exe], timeout=10).returncode)
