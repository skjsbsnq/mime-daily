/*
 * shared Linux display interfaces. ui.c owns windows and the main loop; the other files handle clipboard,
 * drag and drop, text input and tray integration.
 */
#ifndef MIME_LINUX_UI_INTERNAL_H
#define MIME_LINUX_UI_INTERNAL_H

#include "../ui/ui.h"

#include <pthread.h>

/* queues an input event for the guest, stamped with the time. any thread. */
void mime_ui_emit(MimeInputEvent *ev);
/* runs fn on the main thread, at once when already there. false and nothing run without a display. */
bool mime_ui_call_main(void (*fn)(void *), void *arg);
bool mime_ui_has_video(void);

/* the modifier keys held, as MIME_MOD_* bits. */
uint32_t mime_ui_modifiers(void);
/*
 * maps a host surface point to a guest window and guest screen position. returns false unless the surface
 * belongs to a visible window.
 */
bool mime_ui_surface_point(void *wl_surface, double x, double y, uint32_t *window, int32_t *gx, int32_t *gy);
/* Maps an SNI host's logical desktop point to the corresponding guest display's physical pixels. */
bool mime_ui_desktop_point(int32_t x, int32_t y, int32_t *gx, int32_t *gy);
/* maps a host desktop logical point to guest screen pixels. returns false if it lies on no output. */
bool mime_ui_screen_to_guest(int32_t hx, int32_t hy, int32_t *gx, int32_t *gy);
void mime_ui_tray_click(bool context, int x, int y, int gx, int gy);
/* notes a host tray click so a newly opened unowned menu stays a layer surface instead of attaching to keyboard focus. */
void mime_ui_tray_clicked(void);
/* the host surface of a guest window, null when it has none. */
void *mime_ui_window_surface(uint32_t window);

/*
 * any thread: requests data through MIME_INPUT_CLIP_REQUEST or MIME_INPUT_DND_REQUEST and waits for chunks,
 * allowing timeout_ms after the last chunk. returns malloc-owned bytes, or null if the guest has none.
 */
uint8_t *mime_ui_request_guest(uint32_t event, uint32_t kind, int timeout_ms, size_t *size);

/* launcher.c: the identity of a window and the launcher entry of an application, a MimeShellWindow. */
uint64_t mime_ui_shell_window(const void *command);
/* dialog.c: a MimeShellDialog, shown by a helper of the desktop in a process of its own so no thread of mime waits. */
uint64_t mime_ui_dialog(const MimeShellDialog *dialog);
int mime_ui_ask(const char *title, const char *instruction, const char *content, const char *allow_label,
                const char *deny_label);
void mime_ui_show_error(const char *title, const char *instruction, const char *content);
uint32_t mime_ui_progress_open(const char *title, const char *instruction, const char *content, int32_t permille);
void mime_ui_progress_update(uint32_t id, const char *instruction, const char *content, int32_t permille);
void mime_ui_progress_close(uint32_t id);
/* folder.c: the folder in the file manager of the desktop. */
uint64_t mime_ui_folder(const MimeShellFolder *folder);
/* url.c: a web address in the browser of the desktop, and the protocols of the guest it can open in return. */
uint64_t mime_ui_web_command(const void *command, uint32_t op, uint32_t pid, size_t size, uint64_t *value);
uint64_t mime_ui_web_result(const MimeShellResult *request, uint64_t *value);
/* shell.c: a progress view of plasma's job server for MIME_DIALOG_PROGRESS, UPDATE and END, false without one. */
bool mime_shell_job(const MimeShellDialog *dialog, const char *text);
/* application id and launcher entry name: "mime." plus the user model id, or "mime" when absent. */
void mime_app_id_for(const char *aumid, char *out, size_t size);
/* launcher notifications for window configuration, window destruction and process exit. */
void mime_launcher_window_seen(uint32_t id, uint32_t process_id, const uint16_t *image, uint32_t chars);
bool mime_launcher_window_app_id(uint32_t id, char *out, size_t size);
void mime_launcher_window_gone(uint32_t id);
void mime_launcher_process_gone(uint32_t process_id);
/* presence.c: the host processes Discord detects guest programs by, one for each guest process with windows. */
void mime_presence_window(uint32_t id, uint32_t process_id, const uint16_t *image, uint32_t chars);
void mime_presence_window_gone(uint32_t id);
void mime_presence_process_gone(uint32_t process_id);
void mime_presence_shutdown(void);
/* sets a toplevel application id or flashes it: 0 stops, 1 briefly, 2 until raised. */
void mime_ui_window_app_id(uint32_t window, const char *app_id);
void mime_ui_window_flash(uint32_t window, uint32_t mode);

/* the properties a launcher entry shows, as the bus has them; sent by shell.c. */
typedef struct MimeLauncherUpdate {
    char uri[256];
    bool progress, progress_visible;
    double progress_value;
    bool count;
    int64_t count_value;
    bool urgent, urgent_value;
} MimeLauncherUpdate;
void mime_shell_launcher_update(const MimeLauncherUpdate *update);

/* main thread: requests attention or raises a surface using an activation token. */
struct wl_display;
struct wl_surface;
bool mime_activation_attention(struct wl_display *display, struct wl_surface *surface, const char *app_id);
bool mime_activation_activate(struct wl_display *display, struct wl_surface *surface, const char *token);
struct wl_seat;
bool mime_activation_raise(struct wl_display *display, struct wl_surface *surface, struct wl_seat *seat, uint32_t serial,
                           struct wl_surface *focus, const char *app_id);
/*
 * main thread: what the compositor tells of an output's colors, false when it tells nothing. changed runs on a
 * thread of its own when an answer is no longer the one given.
 */
struct wl_output;
bool mime_color_output(struct wl_display *display, struct wl_output *output, const char *name, bool *hdr,
                       MimeMonitorColor *color);
void mime_color_watch(void (*changed)(void));
void mime_color_forget(void);
void mime_color_stop(void);
/* last notification click token, for the window raised in response. */
void mime_ui_set_activation_token(const char *token);

/* publishes guest shortcuts in the applications menu on request. */
uint64_t mime_desktop_jump_list(const MimeShellJumpList *list);
/* a boolean of config.ini's [desktop] section, which the environment variable overrides. */
bool mime_desktop_setting(const MimePaths *paths, const char *key, const char *variable, bool fallback);
/* the data directory of the desktop, the mime that entries start, and an argument added to an Exec line. */
void mime_desktop_data(char *out, size_t size);
bool mime_desktop_exe(char *out, size_t size);
/* desktop.c: the schemes that go on the entries of the shortcuts, see there. */
bool mime_desktop_protocols(uint32_t count, const char (*scheme)[40], const char (*program)[MIME_PATH_MAX],
                            const char (*partial)[40], uint32_t seen_count, bool *taken);
void mime_desktop_argument(char *out, size_t size, const char *arg);

/* ime.c, called by the main loop. */
void mime_ime_editing(uint32_t window, const char *text, int start, int length);
bool mime_ime_commit(uint32_t window, const char *text);
void mime_ime_flush(void);
bool mime_ime_pending(void);
/* text entry rectangle for input method popups, in window-relative guest pixels. */
void mime_ui_set_text_area(uint32_t window, MimeRect area, int32_t cursor);
void mime_ui_clear_composition(uint32_t window);
/* ui.c: the integer scale of a surface the host shows, such as the icon of a drag. */
int mime_ui_buffer_scale(void);
/* dnd.c: whether the compositor has the text input protocol. */
bool mime_ui_has_text_input(void);

/* returns the wl_seat and last pointer press serial, or false before the first press. */
bool mime_ui_pointer_press(void **seat, uint32_t *serial);

/* dnd.c, called by the main loop once the display is up. */
void mime_dnd_init(void);

/* dnd.c: the data device of the seat, which the clipboard goes through as well. null without one. */
struct wl_data_device;
struct wl_data_device_manager;
struct wl_data_offer;
struct wl_data_device *mime_dnd_device(void);
struct wl_data_device_manager *mime_dnd_manager(void);

/* clipboard.c, called by the main loop. */
void mime_clipboard_init(void);
/* what another program copied, null when the clipboard is empty. the offer and the types are the clipboard's to free. */
void mime_clipboard_selection(struct wl_data_offer *offer, char **mimes, size_t count);

/* gamepad.c: reads the game controllers on a thread of its own. */
void mime_gamepad_start(void);

#endif
