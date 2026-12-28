"""Exercise Linux transient visibility, real buffer opacity and hidden WSI presentation.

Run directly with Python 3 and Clang. Pass --sanitize for ASan and UBSan.
The harnesses compile the production functions against in-memory display and GPU stubs.
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path


def functions(source, names):
    """Extract complete file-scope definitions, skipping forward declarations."""
    result = []
    for name in names.split():
        match = re.search(r'^static [^(\n]*\b' + name + r'\([^;{]*\)\n\{', source, re.M)
        if not match:
            raise ValueError(f"missing function {name}")
        end = source.index('\n}', match.end()) + 2
        result.append(source[match.start():end])
    return '\n'.join(result) + '\n'


def compile_and_run(directory, name, source):
    c = directory / (name + '.c')
    exe = directory / name
    c.write_text(source)
    flags = ['-std=gnu23', '-O1', '-g', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
             '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-parameter',
             '-Wno-missing-field-initializers', '-pthread']
    if args.sanitize:
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']
    for inc in ['include', 'gen', 'gen/vulkan', 'guest/lib', 'third_party/khronos', 'host/' + name]:
        flags += ['-I', str(root / inc)]
    subprocess.run(['clang', *flags, str(c), '-lm', '-o', str(exe)], check=True)
    subprocess.run([exe], check=True, timeout=15)


def ui_harness(ui):
    # Keep real window state, geometry, role selection and pixel processing.
    return (ui[:ui.index('void mime_ui_emit(')] + UI_STUBS +
            functions(ui, 'window_slot find_window') +
            ui[ui.index('static bool rect_empty('):ui.index('static bool point_outside(')] +
            functions(ui, 'note_pointer_config reset_placeholder show_host destroy_host_window popup_place '
                          'on_any_monitor transient_off_monitor is_layer popup_owner is_panel '
                          'create_host_window mark_dirty') +
            ui[ui.index('typedef struct Blit {'):ui.index('static void present_main(void *arg)\n{')] +
            functions(ui, 'can_size limit_of hide_host refresh_confinement apply_config displays_changed') + UI_CASES)


UI_STUBS = r'''
#include <assert.h>
struct MimeWlWindow { MimeWlKind kind; bool configured; };
static struct MimeWlWindow native, owner_native;
static unsigned creates, prepares, hides, shows, positions, suspended, resumed;
static unsigned outputs;
static _Atomic uint64_t g_tray_click_ms;
static bool viewport, opaque, attached;
static unsigned region_updates;
static uint32_t buffer;

static void update_display(void)
{
    g_monitor_count = outputs;
    g_monitors[0].info.rect = (MimeRect){0, 0, 1920, 1080};
    g_monitors[1].info.rect = (MimeRect){-1920, -1080, 0, 0};
}

#define take_tray_click(...) false
#define mime_wl_has_layer_shell() true
#define mime_wl_has_placement_anchor() false
#define mime_wl_pointer_focus() nullptr
void mime_wl_pointer_confine(MimeWlWindow *w, const MimeRect *rect)
{
    // None of these windows requested confinement.
    assert(false);
}
#define mime_wl_keyboard_focus() nullptr
#define popup_anchor(...) nullptr
#define mime_wl_subcompositor() ((struct wl_subcompositor *)&native)
#define host_surface(w) ((struct wl_surface *)(w)->window)
#define wl_subcompositor_get_subsurface(...) ((struct wl_subsurface *)&native)
#define wl_subsurface_set_desync(...) ((void)0)
#define wl_subsurface_destroy(...) ((void)0)
static MimeWlWindow *create_window(MimeWlKind kind, void *user)
{
    MimeWlWindow *window = (uintptr_t)user == 1 ? &owner_native : &native;
    window->kind = kind;
    creates++;
    return window;
}
#define mime_wl_window_create(k, parent, x, y, width, height, user) create_window(k, user)
#define mime_wl_window_destroy(...) (attached = false)
#define mime_wl_window_show(...) (shows++)
#define mime_wl_window_prepare(...) (prepares++)
#define mime_wl_window_hide(...) (hides++, attached = false)
#define mime_wl_window_configured(w) ((w)->configured)
#define mime_wl_window_minimized(...) false
#define mime_wl_window_position(...) (positions++)
#define mime_wl_window_size(...) (positions++)
#define place_overlay(...) (positions++)
#define place_panel(...) (positions++)
#define layer_shown_scale(...) 1.0
#define mime_wl_window_scale(...) 1.0
#define mime_wl_window_output(...) 1
#define mime_vk_window_hidden(...) (suspended++)
#define mime_vk_window_shown(...) (resumed++)
#define mime_vk_window_lost(...) ((void)0)
#define mime_vk_window_minimized(...) ((void)0)
#define mime_gpu_teardown_enter() ((void)0)
#define mime_gpu_teardown_leave() ((void)0)
#define destroy_layers(...) ((void)0)
#define update_pixel_size(...) ((void)0)
#undef mime_warn
#define mime_warn(...) abort()
#define mime_utf16_to_utf8(...) ((void)0)
#define mime_wl_window_title(...) ((void)0)
#define mime_wl_window_parent(...) ((void)0)
#define mime_wl_window_resize_center(...) ((void)0)
#define mime_wl_window_maximize(...) ((void)0)
#define mime_wl_window_minimize(...) ((void)0)
#define mime_wl_window_fullscreen(...) ((void)0)
#define mime_wl_window_limits(...) ((void)0)
#define mime_wl_tray_anchor(...) ((void)0)
#define mime_wl_timer(...) ((void)0)
#define set_geometry(...) ((void)0)
#define set_maximized(...) ((void)0)
#define apply_app_id(...) ((void)0)
#define unminimize(...) ((void)0)
#define raise_window(...) abort()
#define refresh_restored_pointer(...) ((void)0)
#define report_window_display(...) ((void)0)
#define display_of_rect(...) 1
#define sane_limit() 8192
#define MAX_HOLES 4
#define settle_layers(...) 0
#define layers_drawn(...) ((void)0)
#define mime_vk_window_reshow(...) ((void)0)
#define mime_gamma_table(...) false
#define mime_wl_window_attached(...) attached
#define mime_wl_window_stale(...) ((void)0)
#define mime_wl_window_commit_state(...) ((void)0)
#define mime_wl_window_commit(...) (attached = true)
#define mime_wl_window_commit_clear(...) (opaque = false, attached = true)
#define mime_wl_window_commit_solid(...) (viewport && (opaque = attached = true))
#define mime_wl_window_opaque(w, frame, region, ...) (region_updates++, opaque = (region) != nullptr)

bool mime_wl_window_frame(MimeWlWindow *w, const MimeRect *damage, MimeWlFrame *frame)
{
    *frame = (MimeWlFrame){(uint8_t *)&buffer, 1, 1, 4, {0, 0, 1, 1}};
    return true;
}
'''

UI_CASES = r'''
static MimeRect at(int x, int y) { return (MimeRect){x, y, x + 1320, y + 1000}; }

static void transient(MimeWlKind kind)
{
    UiWindow w = {.id = 2, .used = true, .lock = PTHREAD_MUTEX_INITIALIZER};
    g_windows[1] = &w;
    outputs = 1;
    update_display();
    native.configured = true;
    creates = prepares = hides = shows = positions = suspended = resumed = 0;
    uint32_t style = kind == MIME_WL_BARE ? MIME_WIN_BARE : MIME_WIN_TOOL;
    if (kind == MIME_WL_TOOLTIP) style |= MIME_WIN_NOINPUT;
    MimeWinConfig c = {.owner_id = kind == MIME_WL_LAYER ? 0 : 1, .flags = style | MIME_WIN_PREPARE};
    MimeRect outside[] = {at(-20,-1070), at(-20000,-20000), at(0,-1000), at(1920,0), at(-1320,0), at(0,1080)};
    for (unsigned i = 0; i < sizeof(outside)/sizeof(*outside); ++i) {
        c.rect = outside[i];
        c.flags = style | MIME_WIN_PREPARE;
        apply_config(&w, &c, false);
        assert(w.off_monitor && !w.window && !prepares && w.config.flags == c.flags);
        c.flags |= MIME_WIN_VISIBLE;
        apply_config(&w, &c, false);
        assert(w.off_monitor && !w.window && !creates && !shows && w.config.flags == c.flags);
    }

    // A monitor above and left of the primary restores a previously uncreated host.
    c.rect = at(-20,-1070);
    c.flags |= MIME_WIN_ACTIVATE;
    apply_config(&w, &c, false);
    w.vk_pending = true;
    outputs = 2;
    displays_changed(nullptr);
    assert(w.shown && !w.off_monitor && native.kind == kind && shows == 1);
    assert(!w.vk_pending && resumed == 1);
    w.vk = true;
    outputs = 1;
    displays_changed(nullptr);
    assert(w.off_monitor && !w.shown && hides == 1 && suspended == 1);
    outputs = 2;
    displays_changed(nullptr);
    assert(w.shown && shows == 2 && resumed == 2);

    c.flags = style | MIME_WIN_VISIBLE;
    c.rect = at(-20,-20);
    apply_config(&w, &c, false);
    outputs = 1;
    displays_changed(nullptr);
    assert(w.shown && !w.off_monitor);
    unsigned before = positions;
    c.rect = at(-20000,-20000);
    apply_config(&w, &c, false);
    assert(!w.shown && w.off_monitor && positions == before && suspended == 2 && hides == 2);
    c.rect = at(-1319,0); // One column overlaps.
    apply_config(&w, &c, false);
    assert(w.shown && resumed == 3 && positions > before);
    c.rect = at(-20000,-20000);
    outputs = 0;
    update_display();
    apply_config(&w, &c, false);
    assert(w.shown && !w.off_monitor);
    outputs = 1;
    displays_changed(nullptr);
    assert(!w.shown && w.off_monitor);

    // Explicit guest hide cancels any restoration on the next topology change.
    c.flags = style;
    apply_config(&w, &c, false);
    outputs = 0;
    displays_changed(nullptr);
    assert(!w.shown && !w.off_monitor && shows == 3);
    destroy_host_window(&w);
    pthread_mutex_destroy(&w.lock);
    g_windows[1] = nullptr;
}

static void child_before_owner(uint32_t style)
{
    UiWindow child = {.id = 2, .used = true, .lock = PTHREAD_MUTEX_INITIALIZER};
    UiWindow owner = {.id = 1, .used = true, .lock = PTHREAD_MUTEX_INITIALIZER};
    g_windows[0] = &child;
    g_windows[1] = &owner;
    native.configured = owner_native.configured = true;
    outputs = 2;
    update_display();
    creates = shows = hides = 0;
    MimeWinConfig layer = {.rect = at(-20,-1070), .flags = MIME_WIN_TOOL | MIME_WIN_VISIBLE};
    MimeWinConfig owned = {.rect = layer.rect, .owner_id = owner.id, .flags = style | MIME_WIN_VISIBLE};
    apply_config(&owner, &layer, false);
    apply_config(&child, &owned, false);
    assert(owner.shown && owner.layer && child.shown && child.popup && creates == 2);
    outputs = 1;
    displays_changed(nullptr);
    assert(owner.off_monitor && child.off_monitor && !owner.shown && !child.shown && hides == 2);
    outputs = 2;
    displays_changed(nullptr);
    assert(owner.shown && !owner.off_monitor && owner.layer && owner.window->kind == MIME_WL_LAYER);
    assert(child.shown && !child.off_monitor && child.popup && !child.layer && child.owner == owner.id);
    assert((child.panel != nullptr) == (style == MIME_WIN_BARE));
    assert(child.window->kind == (style == MIME_WIN_BARE ? MIME_WL_BARE : MIME_WL_POPUP));
    assert(creates == 2 && shows == 4);
    destroy_host_window(&child);
    destroy_host_window(&owner);
    pthread_mutex_destroy(&child.lock);
    pthread_mutex_destroy(&owner.lock);
    g_windows[0] = g_windows[1] = nullptr;
}
static void prepared_popup(void)
{
    UiWindow w = {.id = 2, .used = true, .lock = PTHREAD_MUTEX_INITIALIZER};
    g_windows[1] = &w;
    MimeWinConfig c = {.owner_id = 1, .flags = MIME_WIN_TOOL | MIME_WIN_PREPARE, .rect = at(-20,-1070)};
    outputs = 2;
    update_display();
    hides = prepares = 0;
    apply_config(&w, &c, false);
    assert(prepares == 1 && !w.shown);
    outputs = 1;
    displays_changed(nullptr);
    assert(hides == 1 && w.off_monitor && prepares == 1);
    outputs = 2;
    displays_changed(nullptr);
    assert(!w.off_monitor && prepares == 2 && !w.shown);
    destroy_host_window(&w);
    pthread_mutex_destroy(&w.lock);
    g_windows[1] = nullptr;
}

static void ordinary_and_minimized(void)
{
    UiWindow w = {.id = 3, .lock = PTHREAD_MUTEX_INITIALIZER};
    MimeWinConfig c = {.rect = at(-20000,-20000), .flags = MIME_WIN_VISIBLE};
    apply_config(&w, &c, false);
    assert(w.shown && !w.off_monitor && native.kind == MIME_WL_TOPLEVEL);
    c.owner_id = 1;
    c.flags |= MIME_WIN_MINIMIZED | MIME_WIN_TOOL;
    apply_config(&w, &c, false);
    assert(w.shown && !w.off_monitor && native.kind == MIME_WL_POPUP);
    destroy_host_window(&w);
    pthread_mutex_destroy(&w.lock);
}

static void opacity(bool use_viewport, bool opaque_first)
{
    UiWindow w = {.id = 3, .lock = PTHREAD_MUTEX_INITIALIZER, .width = 1, .height = 1,
                  .pixel_width = 1, .pixel_height = 1, .logical_width = 1, .logical_height = 1,
                  .config = {.rect = {0, 0, 1, 1}}};
    uint32_t pixel = opaque_first ? 0xff000000u : 0;
    viewport = use_viewport;
    opaque = attached = false;
    assert(create_host_window(&w, &w.config, nullptr, false, false));
    draw(&w);
    assert(opaque && attached && w.placeholder_solid);
    region_updates = 0;
    w.pixels = (uint8_t *)&pixel;
    mark_dirty(&w);
    draw(&w);
    assert(region_updates == 1 && opaque == opaque_first && buffer == pixel);
    if (opaque_first) {
        pixel = 0;
        mark_dirty(&w);
        draw(&w);
        assert(region_updates == 2 && !opaque && w.clear_drawn);
    }
    assert(!w.opaque_key);
    destroy_host_window(&w);
    assert(w.opaque_key == OPAQUE_INVALID);
    w.opaque_key = 0;
    assert(create_host_window(&w, &w.config, nullptr, false, false));
    region_updates = 0;
    draw(&w);
    assert(region_updates == 1 && !opaque);
    destroy_host_window(&w);
    pthread_mutex_destroy(&w.lock);
}

int main(void)
{
    child_before_owner(MIME_WIN_BARE);
    child_before_owner(MIME_WIN_TOOL);
    UiWindow owner = {.id = 1, .used = true, .window = &owner_native, .shown = true};
    g_windows[0] = &owner;
    transient(MIME_WL_POPUP);
    transient(MIME_WL_TOOLTIP);
    transient(MIME_WL_LAYER);
    transient(MIME_WL_BARE);
    prepared_popup();
    ordinary_and_minimized();
    outputs = 1;
    update_display();
    MimeWinConfig c = {.rect = at(-1320,0), .input = {0,0,1321,1}};
    assert(on_any_monitor(&c));
    c = (MimeWinConfig){.rect = {INT32_MAX-1,0,INT32_MAX,1}, .visible = {1,0,100,1}};
    assert(!on_any_monitor(&c));
    for (int i = 0; i < 4; ++i) opacity(i & 1, i & 2);
    puts("PASS transient visibility, topology recovery, pending attach and opaque regions");
}
'''

def wsi_harness(wsi):
    # Drive the actual hidden branch without setting up a visible swapchain.
    present = functions(wsi, 'present_one')
    hidden = present[present.index('    if (!shown && !MvkReleaseFailed'):]
    return (wsi[:wsi.index('static MvkWsi *wsi_of(')] +
            wsi[wsi.index('typedef struct Box {'):wsi.index('} Box;') + len('} Box;')] + '\n' +
            wsi[wsi.index('typedef struct Waits {'):wsi.index('} Waits;') + len('} Waits;')] +
            WSI_STUBS + functions(wsi, 'clear_shown accept_release release_only keep_hidden') +
            WSI_ENTRY + hidden + WSI_CASES)


WSI_STUBS = r'''
#include <assert.h>
#include <stdio.h>

static unsigned copies, releases, notifications, failures;
static VkResult release_result = VK_SUCCESS;
static Presenter presenter = {.lock = PTHREAD_MUTEX_INITIALIZER, .info_lock = PTHREAD_MUTEX_INITIALIZER};
static MvkConnection connection;
static MvkWsi state;
static Swapchain chain = {.extent = {16, 16}, .guest_rendered = true};
static bool frames_ok = true, copy_ok = true;
static VkResult record(const VkSubmitInfo *submit)
{
    if (!submit->signalSemaphoreCount) return VK_SUCCESS; // Empty fence recovery.
    assert(submit->signalSemaphoreCount == 1 && submit->waitSemaphoreCount == 1);
    assert(*submit->pSignalSemaphores == chain.released[0]);
    if (submit->commandBufferCount) {
        if (!copy_ok) return VK_ERROR_OUT_OF_HOST_MEMORY;
        copies++;
    } else {
        releases++;
        return release_result;
    }
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL wait_fences(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all, uint64_t ns)
{ return VK_SUCCESS; }
static VkResult VKAPI_CALL reset_fences(VkDevice dev, uint32_t n, const VkFence *f) { return VK_SUCCESS; }
static VkResult VKAPI_CALL begin_cmd(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info) { return VK_SUCCESS; }
static VkResult VKAPI_CALL end_cmd(VkCommandBuffer cmd) { return VK_SUCCESS; }

void mime_ui_vk_reshow_if_ready(uint32_t id)
{
    assert(id == 9 && pthread_mutex_trylock(&presenter.lock) == 0);
    assert(chain.pending[0] && presenter.needs_reshow && presenter.shown_from == &chain);
    assert(presenter.info_valid && presenter.info_serial == presenter.last_serial);
    assert(presenter.last_target.window == id && presenter.last_source == 7);
    notifications++;
    pthread_mutex_unlock(&presenter.lock);
}

#define submit_locked(c, queue, submit, fence) record(submit)
#define mime_now_ns() 100u
#define family_graphics(...) true
#define make_frames(...) frames_ok
#define is_srgb(...) false
#define make_last(...) true
#define convert_target(...) false
#define tone_of(...) ((Tone){})
#define convert_drop(...) ((void)0)
#define wait_frames(...) ((void)0)
#define convert_draw(...) ((void)0)
#define barrier(...) ((void)0)
static void blit(MvkConnection *c, VkCommandBuffer cmd, VkImage src, VkImageLayout layout,
                 Box s, uint32_t sw, uint32_t sh, VkImage dst, Box d, uint32_t dw, uint32_t dh, bool flip)
{
    assert(src == chain.images[0] && sw == 16 && sh == 16 && !flip);
}
#define release_source(...) ((void)0)
#define drop_last(...) ((void)0)
static void report_direct_present_failure(MvkConnection *c, VkResult result)
{
    assert(c == &connection && result == VK_ERROR_DEVICE_LOST);
    failures++;
}
#define early_acquire_failed(...) abort()
'''

WSI_ENTRY = r'''
static void present_hidden(VkResult *strict)
{
    MvkConnection *c = &connection;
    MvkWsi *w = &state;
    Presenter *p = &presenter;
    Swapchain *s = &chain;
    VkQueue queue = (VkQueue)&connection;
    uint32_t family = 0, index = 0;
    Waits ready = {.count = 1};
    const Waits *waits = &ready;
    const PresentJob *job = nullptr;
    MvkTarget target = {.window = 9, .source = 7, .client = {0,0,16,16}};
    const MvkTarget *t = &target;
    bool shown = false;
    s->pending[index] = false;
'''

WSI_CASES = r'''
int main(void)
{
    connection.wsi = &state;
    connection.fn.vkWaitForFences = wait_fences;
    connection.fn.vkResetFences = reset_fences;
    connection.fn.vkBeginCommandBuffer = begin_cmd;
    connection.fn.vkEndCommandBuffer = end_cmd;

    // Invalid extent and failed frame setup must still release but never publish.
    chain.extent.width = 0;
    present_hidden(nullptr);
    chain.extent.width = 16;
    frames_ok = false;
    present_hidden(nullptr);
    assert(releases == 2 && !copies && !notifications && !presenter.needs_reshow && !chain.shown_refs[0]);
    frames_ok = true;
    presenter.want_last_until = 100; // Exactly expired.
    for (unsigned i = 1; i <= 256; ++i) {
        present_hidden(nullptr);
        assert(releases == i + 2 && notifications == i && !copies && presenter.last_serial == i);
        assert(chain.shown_refs[0] == 1);
    }
    presenter.want_last_until = 101;
    present_hidden(nullptr);
    assert(copies == 1 && notifications == 257 && releases == 258 && presenter.last_valid);
    // Failed capture submission still publishes a usable source.
    copy_ok = false;
    present_hidden(nullptr);
    assert(copies == 1 && notifications == 258 && releases == 259 && !presenter.last_valid);
    assert(chain.shown_refs[0] == 1);
    // A retained frame cannot be reshown if its unticketed release failed.
    assert(!failures);
    presenter.want_last_until = 0;
    presenter.needs_reshow = false;
    notifications = 0;
    release_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult strict = VK_SUCCESS;
    uint64_t serial = presenter.last_serial;
    present_hidden(&strict);
    assert(presenter.last_serial == serial + 1 && presenter.needs_reshow);
    assert(releases == 260 && !chain.pending[0] && failures == 1);
    assert(strict == VK_ERROR_DEVICE_LOST && notifications == 0);
    clear_shown(&presenter);
    assert(!chain.shown_refs[0]);
    pthread_mutex_destroy(&presenter.info_lock);
    pthread_mutex_destroy(&presenter.lock);
    puts("PASS hidden publication, capture submission, release, wakeups and reference balance");
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='mime-presentation-') as tmp:
        compile_and_run(Path(tmp), 'linux', ui_harness((root / 'host/linux/ui.c').read_text()))
        compile_and_run(Path(tmp), 'vulkan', wsi_harness((root / 'host/vulkan/vkwsi.c').read_text()))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path, nargs='?', default=Path(__file__).resolve().parents[1])
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    root = args.root
    main()
