/* Exercise the Linux UI handlers with compositor events, without a display or VM.
 * clang -std=gnu23 -D_GNU_SOURCE -O2 -Ihost -Iinclude -Ithird_party/khronos \
 *   -ffunction-sections -fdata-sections tests/wayland-pointer-reentry-host.c \
 *   -Wl,--gc-sections -lm -o /tmp/mime-pointer-reentry-host
 * Use -DMIME_TEST_PRE_RESTORE_SOURCE only for the prior daily source that lacked the restore hooks.
 */
#include "linux/ui.c"

struct MimeWlWindow {
    uint32_t id;
    bool locked, focused, minimized;
    double x, y;
};

static MimeInputEvent events[16];
static size_t count;
static unsigned failures;

void *mime_wl_window_user(const MimeWlWindow *w) { return (void *)(uintptr_t)w->id; }
uint32_t mime_wl_mods(void) { return 0; }
bool mime_wl_pointer_locked(const MimeWlWindow *w) { return w->locked; }
void mime_ime_flush(void) {}

bool mime_wl_pointer_position(const MimeWlWindow *w, double *x, double *y)
{
    if (!w || !w->focused || w->minimized || w->locked)
        return false;
    *x = w->x;
    *y = w->y;
    return true;
}

static void enter(MimeWlWindow *w, double x, double y)
{
    w->x = x;
    w->y = y;
    w->focused = true;
#ifdef MIME_TEST_PRE_RESTORE_SOURCE
    on_motion(w, x, y, 0, 0);
#else
    on_pointer_enter(w, x, y);
#endif
}

static void geometry(UiWindow *w, uint32_t flags, MimeRect rect)
{
#ifndef MIME_TEST_PRE_RESTORE_SOURCE
    note_pointer_config(w, flags);
#endif
    w->config.flags = flags;
    w->config.rect = rect;
#ifndef MIME_TEST_PRE_RESTORE_SOURCE
    refresh_restored_pointer(w);
#endif
}

static void collect(void *ctx, const MimeInputEvent *ev)
{
    if (count >= MIME_ARRAY_COUNT(events))
        abort();
    events[count++] = *ev;
}

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

int main(void)
{
    const MimeRect normal = {20, 30, 320, 255}, icon = {-32000, -32000, -31840, -31972};
    MimeWlWindow surface = {.id = 42};
    UiWindow window = {.id = surface.id, .used = true, .configured = true, .shown = true, .window = &surface,
                       .logical_width = 200, .logical_height = 150,
                       .config = {.flags = MIME_WIN_VISIBLE, .rect = normal, .dpi = 144}};
    g_windows[0] = &window;
    g_sink = collect;

    enter(&surface, 20, 40);
    on_motion(&surface, 20, 40, 0, 0);
    expect(count == 1 && events[0].type == MIME_INPUT_MOUSE_MOVE && events[0].x == 50 && events[0].y == 90,
           "initial enter maps the scaled coordinate; duplicate motion is suppressed");
    on_leave(&surface);
    enter(&surface, 20, 40);
    on_motion(&surface, 20, 40, 0, 0);
    expect(count == 3 && events[1].type == MIME_INPUT_MOUSE_LEAVE && events[2].type == MIME_INPUT_MOUSE_MOVE &&
               events[2].window_id == surface.id && events[2].x == 50 && events[2].y == 90,
           "leave and re-entry at the same pixel must emit leave then motion before any click");

    count = 0;
    on_leave(&surface);
    enter(&surface, 30, 40);
    on_button(&surface, 30, 40, BTN_LEFT, true);
    on_button(&surface, 30, 40, BTN_LEFT, false);
    expect(count == 4 && events[0].type == MIME_INPUT_MOUSE_LEAVE && events[1].type == MIME_INPUT_MOUSE_MOVE &&
               events[1].x == 65 && events[2].type == MIME_INPUT_MOUSE_DOWN && events[3].type == MIME_INPUT_MOUSE_UP &&
               events[2].button == MIME_MOUSE_LEFT && events[3].button == MIME_MOUSE_LEFT,
           "changed-pixel re-entry emits motion then a single down/up pair");

    count = 0;
    enter(&surface, 30, 40);
    expect(count == 1, "a new enter must not rely on having seen the old surface's leave");

    count = 0;
    surface.minimized = true;
    geometry(&window, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED, icon);
    surface.minimized = false;
    enter(&surface, 30, 40); /* compositor focus returns before guest geometry */
    expect(count == 0, "early enter must not map against the minimized icon rectangle");
    count = 0;
    geometry(&window, MIME_WIN_VISIBLE, normal);
    expect(count == 1 && events[0].type == MIME_INPUT_MOUSE_MOVE && events[0].x == 65 && events[0].y == 90,
           "the restored focused window refreshes hover once without requiring another move");
    on_motion(&surface, 30, 40, 0, 0);
    expect(count == 1, "deduplication resumes after the restore refresh");
    on_button(&surface, 30, 40, BTN_LEFT, true);
    on_button(&surface, 30, 40, BTN_LEFT, false);
    expect(count == 3 && events[1].type == MIME_INPUT_MOUSE_DOWN && events[2].type == MIME_INPUT_MOUSE_UP &&
               events[1].x == 65 && events[2].y == 90, "first restored click keeps the live coordinates and full pair");

    count = 0;
    surface.focused = false;
    geometry(&window, MIME_WIN_VISIBLE | MIME_WIN_MINIMIZED, icon);
    geometry(&window, MIME_WIN_VISIBLE, normal);
    expect(count == 0, "restoring another window does not steal the pointer");
    enter(&surface, 30, 40);
    expect(count == 1 && events[0].window_id == surface.id, "a later real enter completes the restore");

    count = 0;
    surface.locked = true;
    on_motion(&surface, 30, 40, 0, 0);
    on_motion(&surface, 30, 40, 2, -1);
    expect(count == 1 && events[0].type == MIME_INPUT_MOUSE_MOVE && (events[0].flags & 4) &&
               events[0].dx == 2 && events[0].dy == -1,
           "locked pointer keeps relative motion and suppresses zero deltas");
    if (!failures)
        puts("PASS: pointer re-entry, minimize/restore ordering, first button pair, unfocused restore and lock");
    return failures != 0;
}
