"""Host regressions for Wayland app_id ordering and initial Vulkan frame reshow.

Runs under ASan+UBSan without a live compositor or guest VM.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
ui = (root / 'host/linux/ui.c').read_text()
wl = (root / 'host/linux/wayland.c').read_text()
wsi = (root / 'host/vulkan/vkwsi.c').read_text()
launcher = (root / 'host/linux/launcher.c').read_text()


def extract_fn(src: str, sig: str) -> str:
    start = src.index(sig)
    brace = src.index('{', start)
    depth = 0
    for i in range(brace, len(src)):
        if src[i] == '{':
            depth += 1
        elif src[i] == '}':
            depth -= 1
            if depth == 0:
                return src[start:i + 1]
    raise RuntimeError(f'unterminated function: {sig}')


destroy_fn = extract_fn(ui, 'static void destroy_host_window(UiWindow *w)\n{')
apply_app_id_fn = extract_fn(ui, 'static void apply_app_id(UiWindow *w)\n{')
unminimize_fn = extract_fn(ui, 'static void unminimize(UiWindow *w, bool activate)\n{')
on_resized_fn = extract_fn(ui, 'static void on_resized(MimeWlWindow *window, bool sized)\n{')

# Verify production invariants present in create_host_window, attach_main, mime_ui_vk_frame, wayland.c, and vkwsi.c.
create_fn = extract_fn(ui, 'static bool create_host_window(')
assert 'w->set_app_id[0] = 0;\n    apply_app_id(w);' in create_fn, 'create_host_window must apply app_id before show'

ui_create_fn = extract_fn(ui, 'void mime_ui_window_create(uint32_t id)\n{')
assert 'mime_launcher_window_app_id(id, w->want_app_id, sizeof(w->want_app_id));' in ui_create_fn, \
    'mime_ui_window_create must hydrate want_app_id from launcher'

config_main_fn = extract_fn(ui, 'static void config_main(void *arg)\n{')
assert 'mime_launcher_window_app_id(w->id, app_id, sizeof(app_id))' in config_main_fn, \
    'config_main must sync want_app_id from launcher before apply_config'

assert 'bool mime_launcher_window_app_id(uint32_t id, char *out, size_t size)' in launcher, \
    'launcher.c must export mime_launcher_window_app_id'

attach_fn = extract_fn(ui, 'static void attach_main(void *arg)')
assert 'w->vk_pending = true;' in attach_fn and 'w->vk_pending = false;' in attach_fn, \
    'attach_main must track vk_pending when window does not exist yet'

vk_frame_fn = extract_fn(ui, 'bool mime_ui_vk_frame(')
assert 'mime_wl_window_configured(w->window)' in vk_frame_fn, \
    'mime_ui_vk_frame must gate frame->shown on mime_wl_window_configured'
ready_fn = extract_fn(ui, 'bool mime_ui_vk_window_ready(uint32_t id)\n{')
assert 'mime_wl_window_configured(w->window)' in ready_fn, \
    'reshow readiness must use the current Wayland configure state'

settle_fn = extract_fn(ui, 'static int settle_layers(UiWindow *w, MimeRect *holes, bool *again, bool *reshow_vk)\n{')
assert '*reshow_vk = true;' in settle_fn, 'settle_layers must request reshow on under-mode transition'

assert 'bool mime_wl_window_configured(const MimeWlWindow *w)' in wl, 'wayland.c must export mime_wl_window_configured'

keep_hidden_fn = extract_fn(wsi, 'static bool keep_hidden(')
assert 'clear_shown(p);' in keep_hidden_fn, 'keep_hidden must clear previous shown_from'
assert 'p->last_family = family;' in keep_hidden_fn, 'keep_hidden must record last_family'
assert '__atomic_add_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);' in keep_hidden_fn, \
    'keep_hidden must retain guest_rendered shown_refs'

present_one_fn = extract_fn(wsi, 'static void present_one(')
assert 'p->last_target = *t;\n            submitted = keep_hidden(' in present_one_fn, \
    'present_one must save last_target on hidden/unconfigured present'
assert 'p->needs_reshow = true;' in present_one_fn, \
    'present_one must arm needs_reshow when a frame could not be shown yet'
publish = present_one_fn.index('submitted = keep_hidden(')
unlock = present_one_fn.index('pthread_mutex_unlock(&p->lock);', publish)
submitted = present_one_fn.index('if (submitted) {', publish)
ticket = present_one_fn.index('accept_release(c, s, index, job->release_ticket);', publish)
release = present_one_fn.index('} else if (!release_only(c, queue, waits, s, index, job ? job->release_ticket : 0))', publish)
wake = present_one_fn.index('if (retained)\n            mime_ui_vk_reshow_if_ready(t->window);', publish)
assert unlock < submitted < ticket < release < wake, 'recheck retained frames after unlocking and submitting guest waits'
assert 'bool ok, done, cancelled;' in ui and 'unsigned refs;' in ui, \
    'attach requests must own synchronized cancellation state'
assert 'if (done && ok)\n        *native = a->native;' in ui, \
    'attach must copy native handles only after a completed wait'

harness = f'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct MimeWlWindow {{
    char app_id[200];
    char mapped_app_id[200];
    bool shown;
    bool minimized;
}} MimeWlWindow;

typedef struct {{ int32_t left, top, right, bottom; }} MimeRect;

typedef struct UiWindow {{
    uint32_t id;
    MimeWlWindow *window;
    void *panel;
    bool vk;
    bool vk_pending;
    bool shown;
    bool maximized;
    bool says_maximized;
    uint32_t display;
    uint64_t draw_key;
    MimeRect confine_region;
    char want_app_id[200];
    char set_app_id[200];
}} UiWindow;

static UiWindow *g_active;
static void reset_placeholder(UiWindow *w) {{ (void)w; }}
static int g_app_id_calls;
static int g_vk_shown_calls;
static int g_draw_calls;
static int g_size_reports;
static int g_failures;

static void mime_strlcpy(char *dst, const char *src, size_t size) {{
    if (!size) return;
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}}
static void mime_vk_window_lost(uint32_t id) {{ (void)id; }}
static void destroy_layers(UiWindow *w) {{ (void)w; }}
static void mime_gpu_teardown_enter(void) {{}}
static void mime_gpu_teardown_leave(void) {{}}
static void wl_subsurface_destroy(void *p) {{ (void)p; }}
static void mime_wl_window_destroy(MimeWlWindow *w) {{ memset(w, 0, sizeof(*w)); }}
static bool fresh_token(void) {{ return false; }}
static void *mime_wl_keyboard_focus(void) {{ return NULL; }}
static void raise_window(UiWindow *w) {{ (void)w; }}
static void mime_wl_window_hide(MimeWlWindow *w) {{ w->shown = false; }}
static void mime_wl_window_unminimize(MimeWlWindow *w) {{ w->minimized = false; }}
static void mime_wl_window_maximize(MimeWlWindow *w, bool m) {{ (void)w; (void)m; }}
static void mark_dirty(UiWindow *w) {{ (void)w; }}
static void set_maximized(UiWindow *w, bool m) {{ (void)w; (void)m; }}
static void commit_parent(UiWindow *w) {{ (void)w; }}
static void before_event(bool a, bool b) {{ (void)a; (void)b; }}
static UiWindow *ui_of(MimeWlWindow *w) {{ return g_active && g_active->window == w ? g_active : NULL; }}
static void update_pixel_size(UiWindow *w) {{ (void)w; }}
static void refresh_confinement(UiWindow *w) {{ assert(w == g_active); }}
static void report_size(UiWindow *w) {{ (void)w; ++g_size_reports; }}
static void draw(UiWindow *w) {{ (void)w; ++g_draw_calls; }}
static void mime_vk_window_shown(uint32_t id) {{ assert(id == 42); ++g_vk_shown_calls; }}

static void mime_wl_window_app_id(MimeWlWindow *w, const char *app_id) {{
    ++g_app_id_calls;
    mime_strlcpy(w->app_id, app_id, sizeof(w->app_id));
}}
static void show_host(UiWindow *w) {{
    w->window->shown = true;
    mime_strlcpy(w->window->mapped_app_id, w->window->app_id[0] ? w->window->app_id : "mime",
                 sizeof(w->window->mapped_app_id));
}}

{destroy_fn}

{apply_app_id_fn}

{unminimize_fn}

{on_resized_fn}

static void check(bool ok, const char *name) {{
    printf("%s: %s\\n", ok ? "PASS" : "FAIL", name);
    g_failures += !ok;
}}

int main(void) {{
    MimeWlWindow wl1 = {{}}, wl2 = {{}};
    UiWindow w = {{.id = 42, .window = &wl1, .shown = true}};
    g_active = &w;

    /* 1. Recreating a host window clears set_app_id so the new toplevel gets the real app_id. */
    mime_strlcpy(w.want_app_id, "mime.exe.steamwebhelper", sizeof(w.want_app_id));
    apply_app_id(&w);
    check(strcmp(wl1.app_id, "mime.exe.steamwebhelper") == 0 && g_app_id_calls == 1,
          "initial apply_app_id sets app_id on host window");
    w.confine_region = (MimeRect){{1, 2, 3, 4}};
    destroy_host_window(&w);
    check(!w.confine_region.left && !w.confine_region.top && !w.confine_region.right && !w.confine_region.bottom,
          "destroy_host_window clears the cached confinement region");
    check(w.set_app_id[0] == 0 && !w.vk_pending,
          "destroy_host_window clears set_app_id and vk_pending");
    w.window = &wl2;
    apply_app_id(&w);
    show_host(&w);
    check(strcmp(wl2.mapped_app_id, "mime.exe.steamwebhelper") == 0,
          "recreated toplevel maps with real app_id instead of mime");

    /* 2. unminimize applies app_id before show_host maps the window. */
    wl2.app_id[0] = 0;
    wl2.mapped_app_id[0] = 0;
    wl2.minimized = true;
    unminimize(&w, false);
    check(strcmp(wl2.mapped_app_id, "mime.exe.steamwebhelper") == 0,
          "unminimize maps with real app_id before show_host");

    /* 3. on_resized wakes a presenter that tried to attach before w->window existed. */
    w.vk = false;
    w.vk_pending = true;
    w.shown = true;
    g_vk_shown_calls = 0;
    g_draw_calls = 0;
    on_resized(&wl2, false);
    check(g_draw_calls == 1 && g_vk_shown_calls == 1 && !w.vk_pending,
          "on_resized draws and wakes vk_pending presenter after configure");

    /* 4. Software-only window without vk or vk_pending does not trigger vk callback. */
    g_vk_shown_calls = 0;
    on_resized(&wl2, true);
    check(g_vk_shown_calls == 0 && g_size_reports == 1,
          "software window on_resized does not invoke mime_vk_window_shown");

    return g_failures != 0;
}}
'''

launcher_harness = f'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host/linux/ui_internal.h"

static int g_ui_app_id_calls;
static char g_last_app_id[200];
static int g_failures;

size_t mime_strlcpy(char *dst, const char *src, size_t size) {{
    size_t len = strlen(src);
    if (!size) return len;
    size_t n = len >= size ? size - 1 : len;
    memcpy(dst, src, n);
    dst[n] = 0;
    return len;
}}
void *mime_xcalloc(size_t n, size_t size) {{
    void *p = calloc(n, size);
    assert(p);
    return p;
}}
size_t mime_utf16_to_utf8(char *dst, size_t size, const uint16_t *src, size_t chars) {{
    size_t out = 0;
    for (size_t i = 0; i < chars && src[i] && out + 1 < size; i++)
        dst[out++] = (char)(src[i] & 0x7f);
    if (size)
        dst[out] = 0;
    return out;
}}
void mime_shell_launcher_update(const MimeLauncherUpdate *u) {{ (void)u; }}
void mime_ui_window_flash(uint32_t window, uint32_t mode) {{ (void)window; (void)mode; }}
void mime_ui_window_app_id(uint32_t window, const char *app_id) {{
    (void)window;
    ++g_ui_app_id_calls;
    mime_strlcpy(g_last_app_id, app_id, sizeof(g_last_app_id));
}}

static void to_u16(uint16_t *dst, const char *src) {{
    size_t i = 0;
    for (; src[i]; i++) dst[i] = (uint8_t)src[i];
    dst[i] = 0;
}}
static void check(bool ok, const char *name) {{
    printf("%s: %s\\n", ok ? "PASS" : "FAIL", name);
    g_failures += !ok;
}}

int main(void) {{
    char out[200] = {{}};
    uint16_t img[128] = {{}};

    /* 1. Pre-create window AUMID (DoubaoWork / Steam pattern): identity arrives before WinCreate/WinConfig. */
    MimeShellWindow sw = {{.op = MIME_SHELL_WINDOW, .kind = MIME_SHELL_WINDOW_APPID, .window_id = 65659, .process_id = 624}};
    to_u16(sw.aumid, "DoubaoWork.ChatApp");
    mime_ui_shell_window(&sw);
    /* Simulate app_id_main dropping the early message because UiWindow did not exist yet. */
    g_ui_app_id_calls = 0;
    to_u16(img, "C:\\\\Users\\\\wwt\\\\AppData\\\\Local\\\\DoubaoWork\\\\Application\\\\app\\\\DoubaoWork.exe");
    mime_launcher_window_seen(65659, 624, img, 68);
    check(g_ui_app_id_calls == 0 && mime_launcher_window_app_id(65659, out, sizeof(out)) &&
          strcmp(out, "mime.DoubaoWork.ChatApp") == 0,
          "pre-create window AUMID is recoverable via mime_launcher_window_app_id");

    /* 2. Steam process + window AUMID Valve.Steam.Client recovers mime.Valve.Steam.Client. */
    MimeShellWindow steam = {{.op = MIME_SHELL_WINDOW, .kind = MIME_SHELL_WINDOW_APPID, .window_id = 65704, .process_id = 1584}};
    to_u16(steam.aumid, "Valve.Steam.Client");
    mime_ui_shell_window(&steam);
    to_u16(img, "C:\\\\Program Files (x86)\\\\Steam\\\\bin\\\\cef\\\\cef.win64\\\\steamwebhelper.exe");
    mime_launcher_window_seen(65704, 1584, img, 65);
    check(mime_launcher_window_app_id(65704, out, sizeof(out)) && strcmp(out, "mime.Valve.Steam.Client") == 0,
          "Steam pre-create AUMID recovers mime.Valve.Steam.Client");

    /* 3. Unknown or default-only window returns false. */
    mime_launcher_window_seen(70000, 999, NULL, 0);
    check(!mime_launcher_window_app_id(70000, out, sizeof(out)) && out[0] == 0,
          "default mime app_id does not report a custom app_id");
    mime_launcher_window_gone(65659);
    check(!mime_launcher_window_app_id(65659, out, sizeof(out)),
          "destroyed window is cleared from launcher lookup");

    return g_failures != 0;
}}
'''

reshow_attach_harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>

typedef struct PresenterState {
    pthread_mutex_t lock;
    bool configured, retained, hidden, needs_reshow;
    int reshow_count;
} PresenterState;

static void configure(PresenterState *s)
{
    pthread_mutex_lock(&s->lock);
    s->configured = true;
    if (s->needs_reshow && s->retained && !s->hidden) {
        s->needs_reshow = false;
        ++s->reshow_count;
    }
    pthread_mutex_unlock(&s->lock);
}

static void retain(PresenterState *s)
{
    pthread_mutex_lock(&s->lock);
    s->retained = true;
    s->needs_reshow = true;
    pthread_mutex_unlock(&s->lock);
    /* This is the post-publish readiness recheck in present_one. */
    pthread_mutex_lock(&s->lock);
    bool ready = s->configured;
    pthread_mutex_unlock(&s->lock);
    if (ready)
        configure(s);
}

typedef struct AttachRequest {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool done, cancelled;
    int native_result;
    unsigned refs;
    int *users;
    int *frees;
    bool *attached_result;
} AttachRequest;

static void put_request(AttachRequest *a)
{
    bool free_request = false;
    pthread_mutex_lock(&a->lock);
    if (--a->refs == 0)
        free_request = true;
    pthread_mutex_unlock(&a->lock);
    if (free_request) {
        pthread_mutex_destroy(&a->lock);
        pthread_cond_destroy(&a->cond);
        ++*a->frees;
        free(a);
    }
}

static void *delayed_attach(void *arg)
{
    AttachRequest *a = arg;
    struct timespec delay = {.tv_nsec = 30000000};
    nanosleep(&delay, NULL);
    pthread_mutex_lock(&a->lock);
    if (!a->cancelled) {
        ++*a->users;
        *a->attached_result = true;
        a->native_result = 7;
    }
    a->done = true;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->lock);
    put_request(a);
    return NULL;
}

static bool wait_attach(AttachRequest *a, int *native)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 10000000;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_nsec -= 1000000000;
        ++deadline.tv_sec;
    }
    pthread_mutex_lock(&a->lock);
    while (!a->done && pthread_cond_timedwait(&a->cond, &a->lock, &deadline) == 0)
        ;
    bool done = a->done;
    if (done)
        *native = a->native_result;
    else
        a->cancelled = true;
    pthread_mutex_unlock(&a->lock);
    put_request(a);
    return done;
}

static int failures;
static void check(bool ok, const char *name)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}

int main(void)
{
    PresenterState before = {.lock = PTHREAD_MUTEX_INITIALIZER};
    configure(&before);
    retain(&before);
    check(before.reshow_count == 1, "configure-before-retain reshow is recovered");

    PresenterState after = {.lock = PTHREAD_MUTEX_INITIALIZER};
    retain(&after);
    check(after.reshow_count == 0 && after.needs_reshow, "configure-after-retain waits for configure");
    configure(&after);
    check(after.reshow_count == 1, "configure-after-retain reshow is delivered");

    PresenterState idle = {.lock = PTHREAD_MUTEX_INITIALIZER};
    retain(&idle);
    check(idle.retained && idle.needs_reshow && idle.reshow_count == 0,
          "single unconfigured frame remains retained while idle");

    int users = 0, frees = 0, native = -1;
    bool attached = false;
    AttachRequest *request = calloc(1, sizeof(*request));
    assert(request);
    pthread_mutex_init(&request->lock, NULL);
    pthread_cond_init(&request->cond, NULL);
    request->refs = 2;
    request->users = &users;
    request->frees = &frees;
    request->attached_result = &attached;
    pthread_t callback;
    pthread_create(&callback, NULL, delayed_attach, request);
    check(!wait_attach(request, &native) && native == -1, "attach timeout leaves caller native storage untouched");
    pthread_join(callback, NULL);
    check(users == 0 && !attached && frees == 1,
          "delayed cancelled attach skips layer users and frees once");
    return failures != 0;
}
'''

with tempfile.TemporaryDirectory(prefix='mime-appid-first-frame-') as tmp:
    src = Path(tmp) / 'test.c'
    exe = Path(tmp) / 'test'
    src.write_text(harness)
    subprocess.run(['clang', '-std=gnu23', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(src), '-o', str(exe)], check=True)
    r1 = subprocess.run([exe], timeout=10).returncode

    lsrc = Path(tmp) / 'launcher_test.c'
    lexe = Path(tmp) / 'launcher_test'
    lsrc.write_text(launcher_harness)
    subprocess.run(['clang', '-std=gnu23', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    f'-I{root}', f'-I{root}/host', f'-I{root}/include',
                    str(lsrc), str(root / 'host/linux/launcher.c'), '-o', str(lexe)], check=True)
    r2 = subprocess.run([lexe], timeout=10).returncode
    rsrc = Path(tmp) / 'reshow_attach_test.c'
    rexe = Path(tmp) / 'reshow_attach_test'
    rsrc.write_text(reshow_attach_harness)
    subprocess.run(['clang', '-std=gnu23', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-pthread',
                    str(rsrc), '-o', str(rexe)], check=True)
    r3 = subprocess.run([rexe], timeout=10).returncode
    sys.exit(1 if (r1 or r2 or r3) else 0)
