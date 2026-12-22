#include "pipewire.h"

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw.h>
#include <spa/param/format.h>
#include <spa/param/param.h>
#include <spa/param/route.h>
#include <spa/pod/iter.h>

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define MAX_ROUTES 8

enum { KIND_NODE, KIND_DEVICE, KIND_METADATA };

typedef struct Route {
    uint32_t direction, device;
    char description[48];
    char type[24];
} Route;

typedef struct Object {
    struct Object *next;
    uint32_t id;
    int kind;
    struct pw_proxy *proxy;
    struct spa_hook listener;
    /* a node. */
    bool capture;
    bool is_virtual;
    char name[256];
    char description[sizeof(((MimeAudioDevice *)0)->name)];
    char media_class[48];
    char factory[64];
    char mixer[64];
    char bus[24];
    uint32_t device;       /* the id of the card's object. */
    uint32_t route_device; /* the number its routes know the node by. */
    uint32_t resolution;
    uint32_t rate, channels, bits, is_float, valid_bits, channel_mask;
    /* a card. */
    char adapter[sizeof(((MimeAudioDevice *)0)->adapter)];
    char form[24];
    char vendor[64];
    char product[64];
    uint32_t vendor_id;
    Route routes[MAX_ROUTES];
    uint32_t route_count;
} Object;

static struct {
    void (*init)(int *, char ***);
    struct pw_thread_loop *(*thread_loop_new)(const char *, const struct spa_dict *);
    int (*thread_loop_start)(struct pw_thread_loop *);
    void (*thread_loop_lock)(struct pw_thread_loop *);
    void (*thread_loop_unlock)(struct pw_thread_loop *);
    struct pw_loop *(*thread_loop_get_loop)(struct pw_thread_loop *);
    struct pw_context *(*context_new)(struct pw_loop *, struct pw_properties *, size_t);
    struct pw_core *(*context_connect)(struct pw_context *, struct pw_properties *, size_t);
    int (*core_disconnect)(struct pw_core *);
    void (*proxy_destroy)(struct pw_proxy *);
    struct pw_properties *(*properties_new)(const char *, ...);
    struct pw_stream *(*stream_new)(struct pw_core *, const char *, struct pw_properties *);
    void (*stream_add_listener)(struct pw_stream *, struct spa_hook *, const struct pw_stream_events *, void *);
    int (*stream_connect)(struct pw_stream *, enum pw_direction, uint32_t, enum pw_stream_flags,
                          const struct spa_pod **, uint32_t);
    struct pw_buffer *(*stream_dequeue_buffer)(struct pw_stream *);
    int (*stream_queue_buffer)(struct pw_stream *, struct pw_buffer *);
    int (*stream_set_active)(struct pw_stream *, bool);
    void (*stream_destroy)(struct pw_stream *);
} pw;

static struct pw_thread_loop *g_loop;
static struct pw_context *g_context;

/* the connection of a guest process that plays or records, under the loop's lock. */
typedef struct Client {
    struct Client *next;
    struct pw_core *core;
    uint32_t pid;
    uint32_t streams;
    char name[sizeof(((MimePwProgram *)0)->name)];
} Client;

static Client *g_clients;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_synced = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_changed = PTHREAD_COND_INITIALIZER;
static uint64_t g_change_seq = 1;
static Object *g_objects;
static char g_default[2][256];
static struct pw_core *g_core;
static struct pw_registry *g_registry;
static struct spa_hook g_core_listener, g_registry_listener;
static int g_sync_seq, g_sync_rounds;
static bool g_started, g_alive;

static void note_change_locked(void)
{
    g_change_seq++;
    pthread_cond_broadcast(&g_changed);
}

uint64_t mime_pipewire_wait_change(uint64_t seen)
{
    pthread_mutex_lock(&g_lock);
    while (g_change_seq == seen)
        pthread_cond_wait(&g_changed, &g_lock);
    uint64_t cur = g_change_seq;
    pthread_mutex_unlock(&g_lock);
    return cur;
}

static void copy(char *out, size_t size, const char *text)
{
    snprintf(out, size, "%s", text ? text : "");
}

static uint32_t number(const struct spa_dict *props, const char *key, uint32_t fallback)
{
    const char *text = spa_dict_lookup(props, key);
    return text && text[0] ? (uint32_t)strtoul(text, nullptr, 10) : fallback;
}

/* the first value of a property, which is the one the server prefers when it offers several. */
static const void *first_value(const struct spa_pod *object, uint32_t key, uint32_t type)
{
    const struct spa_pod_prop *prop = spa_pod_find_prop(object, nullptr, key);
    if (!prop)
        return nullptr;
    uint32_t count = 0, choice = 0;
    const struct spa_pod *values = spa_pod_get_values(&prop->value, &count, &choice);
    if (!count || !values || values->type != type || values->size < 4)
        return nullptr;
    return SPA_POD_BODY_CONST(values);
}

static uint32_t speaker_of(uint32_t position)
{
    switch (position) {
    case SPA_AUDIO_CHANNEL_FL: return 0x1;
    case SPA_AUDIO_CHANNEL_FR: return 0x2;
    case SPA_AUDIO_CHANNEL_MONO:
    case SPA_AUDIO_CHANNEL_FC: return 0x4;
    case SPA_AUDIO_CHANNEL_LFE: return 0x8;
    case SPA_AUDIO_CHANNEL_RL: return 0x10;
    case SPA_AUDIO_CHANNEL_RR: return 0x20;
    case SPA_AUDIO_CHANNEL_FLC: return 0x40;
    case SPA_AUDIO_CHANNEL_FRC: return 0x80;
    case SPA_AUDIO_CHANNEL_RC: return 0x100;
    case SPA_AUDIO_CHANNEL_SL: return 0x200;
    case SPA_AUDIO_CHANNEL_SR: return 0x400;
    case SPA_AUDIO_CHANNEL_TC: return 0x800;
    case SPA_AUDIO_CHANNEL_TFL: return 0x1000;
    case SPA_AUDIO_CHANNEL_TFC: return 0x2000;
    case SPA_AUDIO_CHANNEL_TFR: return 0x4000;
    case SPA_AUDIO_CHANNEL_TRL: return 0x8000;
    case SPA_AUDIO_CHANNEL_TRC: return 0x10000;
    case SPA_AUDIO_CHANNEL_TRR: return 0x20000;
    default: return 0;
    }
}

static void read_format(Object *o, const struct spa_pod *param)
{
    const uint32_t *type = first_value(param, SPA_FORMAT_mediaType, SPA_TYPE_Id);
    const uint32_t *subtype = first_value(param, SPA_FORMAT_mediaSubtype, SPA_TYPE_Id);
    const uint32_t *format = first_value(param, SPA_FORMAT_AUDIO_format, SPA_TYPE_Id);
    const int32_t *rate = first_value(param, SPA_FORMAT_AUDIO_rate, SPA_TYPE_Int);
    const int32_t *channels = first_value(param, SPA_FORMAT_AUDIO_channels, SPA_TYPE_Int);
    if (!type || *type != SPA_MEDIA_TYPE_audio || !subtype || *subtype != SPA_MEDIA_SUBTYPE_raw || !format)
        return;
    uint32_t bits = 0, valid = 0, is_float = 0;
    switch (*format) {
    case SPA_AUDIO_FORMAT_U8:
    case SPA_AUDIO_FORMAT_S8:
    case SPA_AUDIO_FORMAT_U8P:
    case SPA_AUDIO_FORMAT_S16:
    case SPA_AUDIO_FORMAT_S16P:
        bits = 16;
        break;
    case SPA_AUDIO_FORMAT_S24:
    case SPA_AUDIO_FORMAT_S24P:
        bits = 24;
        break;
    case SPA_AUDIO_FORMAT_S24_32:
    case SPA_AUDIO_FORMAT_S24_32P:
        bits = 32;
        valid = 24;
        break;
    case SPA_AUDIO_FORMAT_S32:
    case SPA_AUDIO_FORMAT_S32P:
        bits = 32;
        break;
    case SPA_AUDIO_FORMAT_F32:
    case SPA_AUDIO_FORMAT_F32P:
    case SPA_AUDIO_FORMAT_F64:
    case SPA_AUDIO_FORMAT_F64P:
        bits = 32;
        is_float = 1;
        break;
    default:
        return;
    }
    uint32_t mask = 0, positions = 0;
    const struct spa_pod_prop *prop = spa_pod_find_prop(param, nullptr, SPA_FORMAT_AUDIO_position);
    if (prop) {
        uint32_t count = 0, choice = 0;
        const struct spa_pod *values = spa_pod_get_values(&prop->value, &count, &choice);
        const uint32_t *ids = values && values->type == SPA_TYPE_Array ? spa_pod_get_array(values, &positions) : nullptr;
        for (uint32_t i = 0; ids && i < positions; i++) {
            uint32_t speaker = speaker_of(ids[i]);
            /* windows orders channels as the bits of the mask, and has no name for the rest. */
            if (!speaker || speaker <= mask) {
                mask = 0;
                break;
            }
            mask |= speaker;
        }
    }
    pthread_mutex_lock(&g_lock);
    o->bits = bits;
    o->valid_bits = valid;
    o->is_float = is_float;
    o->rate = rate && *rate > 0 ? (uint32_t)*rate : 0;
    o->channels = channels && *channels > 0 ? (uint32_t)*channels : 0;
    o->channel_mask = o->channels && positions == o->channels ? mask : 0;
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
}

static void read_route(Object *o, uint32_t index, const struct spa_pod *param)
{
    Route route = {0};
    const uint32_t *direction = first_value(param, SPA_PARAM_ROUTE_direction, SPA_TYPE_Id);
    const int32_t *device = first_value(param, SPA_PARAM_ROUTE_device, SPA_TYPE_Int);
    if (!direction || !device)
        return;
    route.direction = *direction;
    route.device = (uint32_t)*device;
    const struct spa_pod_prop *prop = spa_pod_find_prop(param, nullptr, SPA_PARAM_ROUTE_description);
    const char *text = nullptr;
    if (prop && spa_pod_get_string(&prop->value, &text) == 0)
        copy(route.description, sizeof(route.description), text);
    prop = spa_pod_find_prop(param, nullptr, SPA_PARAM_ROUTE_info);
    if (prop && spa_pod_is_struct(&prop->value)) {
        /* a count, then keys and their values. */
        const struct spa_pod *item;
        const char *key = nullptr;
        int at = 0;
        SPA_POD_STRUCT_FOREACH(&prop->value, item) {
            if (at++ == 0 || spa_pod_get_string(item, &text) != 0)
                continue;
            if (at % 2 == 0) {
                key = text;
            } else if (key && !strcmp(key, "port.type")) {
                copy(route.type, sizeof(route.type), text);
            }
        }
    }
    pthread_mutex_lock(&g_lock);
    if (index == 0)
        o->route_count = 0;
    if (o->route_count < MAX_ROUTES)
        o->routes[o->route_count++] = route;
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
}

static void node_info(void *data, const struct pw_node_info *info)
{
    Object *o = data;
    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS) || !info->props)
        return;
    const char *name = spa_dict_lookup(info->props, PW_KEY_NODE_NAME);
    const char *description = spa_dict_lookup(info->props, PW_KEY_NODE_DESCRIPTION);
    const char *virt = spa_dict_lookup(info->props, PW_KEY_NODE_VIRTUAL);
    const char *media = spa_dict_lookup(info->props, PW_KEY_MEDIA_CLASS);
    const char *factory = spa_dict_lookup(info->props, PW_KEY_FACTORY_NAME);
    const char *mixer = spa_dict_lookup(info->props, "alsa.mixer_name");
    if (!mixer || !mixer[0]) {
      mixer = spa_dict_lookup(info->props, "alsa.card_name");
    }
    const char *bus = spa_dict_lookup(info->props, PW_KEY_DEVICE_BUS);
    pthread_mutex_lock(&g_lock);
    copy(o->name, sizeof(o->name), name);
    copy(o->description, sizeof(o->description), description ? description : name);
    if (virt && (!strcasecmp(virt, "true") || !strcmp(virt, "1"))) {
      o->is_virtual = true;
    }
    if (media && media[0]) {
      copy(o->media_class, sizeof(o->media_class), media);
    }
    if (factory && factory[0]) {
      copy(o->factory, sizeof(o->factory), factory);
    }
    if (mixer && mixer[0]) {
      copy(o->mixer, sizeof(o->mixer), mixer);
    }
    if (bus && bus[0]) {
      copy(o->bus, sizeof(o->bus), bus);
    }
    o->device = number(info->props, PW_KEY_DEVICE_ID, SPA_ID_INVALID);
    o->route_device = number(info->props, "card.profile.device", SPA_ID_INVALID);
    o->resolution = number(info->props, "alsa.resolution_bits", 0);
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
}

static void node_param(void *data, int seq, uint32_t id, uint32_t index, uint32_t next, const struct spa_pod *param)
{
    if (id == SPA_PARAM_EnumFormat && param && spa_pod_is_object(param))
        read_format(data, param);
}

static void device_info(void *data, const struct pw_device_info *info)
{
    Object *o = data;
    if (!(info->change_mask & PW_DEVICE_CHANGE_MASK_PROPS) || !info->props)
        return;
    const char *bus = spa_dict_lookup(info->props, PW_KEY_DEVICE_BUS);
    const char *vendor = spa_dict_lookup(
      info->props, PW_KEY_DEVICE_VENDOR_NAME);
    const char *product = spa_dict_lookup(
      info->props, PW_KEY_DEVICE_PRODUCT_NAME);
    const char *vid = spa_dict_lookup(info->props, PW_KEY_DEVICE_VENDOR_ID);
    const char *mixer = spa_dict_lookup(info->props, "alsa.mixer_name");
    if (!mixer || !mixer[0]) {
      mixer = spa_dict_lookup(info->props, "alsa.card_name");
    }
    pthread_mutex_lock(&g_lock);
    copy(o->adapter, sizeof(o->adapter), spa_dict_lookup(info->props, PW_KEY_DEVICE_DESCRIPTION));
    copy(o->form, sizeof(o->form), spa_dict_lookup(info->props, PW_KEY_DEVICE_FORM_FACTOR));
    note_change_locked();
    if (bus && bus[0]) {
      copy(o->bus, sizeof(o->bus), bus);
    }
    if (vendor && vendor[0]) {
      copy(o->vendor, sizeof(o->vendor), vendor);
    }
    if (product && product[0]) {
      copy(o->product, sizeof(o->product), product);
    }
    if (mixer && mixer[0]) {
      copy(o->mixer, sizeof(o->mixer), mixer);
    }
    if (vid && vid[0]) {
      o->vendor_id = (uint32_t)strtoul(vid, nullptr, 0);
    }
    pthread_mutex_unlock(&g_lock);
}

static void device_param(void *data, int seq, uint32_t id, uint32_t index, uint32_t next, const struct spa_pod *param)
{
    if (id == SPA_PARAM_Route && param && spa_pod_is_object(param))
        read_route(data, index, param);
}

/* the value is {"name": "the node's name"}, and none at all when the server has no device to choose. */
static int metadata_property(void *data, uint32_t subject, const char *key, const char *type, const char *value)
{
    int which = !key ? -1 : !strcmp(key, "default.audio.sink") ? 0 : !strcmp(key, "default.audio.source") ? 1 : -1;
    if (which < 0 && key)
        return 0;
    char name[sizeof(g_default[0])] = "";
    const char *at = value ? strstr(value, "\"name\"") : nullptr;
    at = at ? strchr(at + 6, ':') : nullptr;
    at = at ? strchr(at, '"') : nullptr;
    if (at) {
        size_t n = 0;
        for (at++; *at && *at != '"' && n + 1 < sizeof(name); at++) {
            if (*at == '\\' && at[1])
                at++;
            name[n++] = *at;
        }
        name[n] = 0;
    }
    pthread_mutex_lock(&g_lock);
    /* no key: every property of the subject is gone. */
    for (int i = 0; i < 2; i++)
        if (which == i || which < 0)
            copy(g_default[i], sizeof(g_default[i]), name);
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .info = node_info,
    .param = node_param,
};
static const struct pw_device_events device_events = {
    PW_VERSION_DEVICE_EVENTS,
    .info = device_info,
    .param = device_param,
};
static const struct pw_metadata_events metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = metadata_property,
};

static void registry_global(void *data, uint32_t id, uint32_t permissions, const char *type, uint32_t version,
                            const struct spa_dict *props)
{
    if (!props)
        return;
    const char *media = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    int kind;
    bool capture = false;
    if (!strcmp(type, PW_TYPE_INTERFACE_Node) && media && !strncmp(media, "Audio/Sink", 10)) {
        kind = KIND_NODE;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Node) && media && !strncmp(media, "Audio/Source", 12)) {
        kind = KIND_NODE;
        capture = true;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Device) && media && !strncmp(media, "Audio/", 6)) {
        kind = KIND_DEVICE;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Metadata)) {
        const char *name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
        if (!name || strcmp(name, "default"))
            return;
        kind = KIND_METADATA;
    } else {
        return;
    }
    Object *o = calloc(1, sizeof(*o));
    if (!o)
        return;
    o->id = id;
    o->kind = kind;
    o->capture = capture;
    o->device = o->route_device = SPA_ID_INVALID;
    if (kind == KIND_NODE) {
      const char *virt = spa_dict_lookup(props, PW_KEY_NODE_VIRTUAL);
      const char *factory = spa_dict_lookup(props, PW_KEY_FACTORY_NAME);
      if (virt && (!strcasecmp(virt, "true") || !strcmp(virt, "1"))) {
        o->is_virtual = true;
      }
      if (media && media[0]) {
        copy(o->media_class, sizeof(o->media_class), media);
      }
      if (factory && factory[0]) {
        copy(o->factory, sizeof(o->factory), factory);
      }
    }
    uint32_t wanted = kind == KIND_NODE ? PW_VERSION_NODE : kind == KIND_DEVICE ? PW_VERSION_DEVICE : PW_VERSION_METADATA;
    o->proxy = pw_registry_bind(g_registry, id, type, wanted < version ? wanted : version, 0);
    if (!o->proxy) {
        free(o);
        return;
    }
    pthread_mutex_lock(&g_lock);
    Object **last = &g_objects;
    while (*last)
        last = &(*last)->next;
    *last = o;
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
    if (kind == KIND_NODE) {
        uint32_t params[] = {SPA_PARAM_EnumFormat};
        pw_node_add_listener((struct pw_node *)o->proxy, &o->listener, &node_events, o);
        pw_node_subscribe_params((struct pw_node *)o->proxy, params, 1);
    } else if (kind == KIND_DEVICE) {
        uint32_t params[] = {SPA_PARAM_Route};
        pw_device_add_listener((struct pw_device *)o->proxy, &o->listener, &device_events, o);
        pw_device_subscribe_params((struct pw_device *)o->proxy, params, 1);
    } else {
        pw_metadata_add_listener((struct pw_metadata *)o->proxy, &o->listener, &metadata_events, o);
    }
}

static void registry_global_remove(void *data, uint32_t id)
{
    pthread_mutex_lock(&g_lock);
    Object *found = nullptr;
    for (Object **at = &g_objects; *at; at = &(*at)->next) {
        if ((*at)->id == id) {
            found = *at;
            *at = found->next;
            break;
        }
    }
    if (found && found->kind == KIND_METADATA)
        g_default[0][0] = g_default[1][0] = 0;
    if (found)
        note_change_locked();
    pthread_mutex_unlock(&g_lock);
    if (!found)
        return;
    spa_hook_remove(&found->listener);
    pw.proxy_destroy(found->proxy);
    free(found);
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* the objects are bound in a first round trip and tell their properties in a second one. */
static void core_done(void *data, uint32_t id, int seq)
{
    if (id != PW_ID_CORE || seq != g_sync_seq)
        return;
    pthread_mutex_lock(&g_lock);
    if (++g_sync_rounds < 3)
        g_sync_seq = pw_core_sync(g_core, PW_ID_CORE, 0);
    else
        pthread_cond_broadcast(&g_synced);
    pthread_mutex_unlock(&g_lock);
}

static void core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    if (id != PW_ID_CORE)
        return;
    /* the server is gone: what it told no longer stands. */
    pthread_mutex_lock(&g_lock);
    g_alive = false;
    note_change_locked();
    pthread_mutex_unlock(&g_lock);
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .done = core_done,
    .error = core_error,
};

static bool load(void)
{
    void *lib = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!lib)
        return false;
    const struct {
        void *slot;
        const char *name;
    } symbols[] = {
        {&pw.init, "pw_init"},
        {&pw.thread_loop_new, "pw_thread_loop_new"},
        {&pw.thread_loop_start, "pw_thread_loop_start"},
        {&pw.thread_loop_lock, "pw_thread_loop_lock"},
        {&pw.thread_loop_unlock, "pw_thread_loop_unlock"},
        {&pw.thread_loop_get_loop, "pw_thread_loop_get_loop"},
        {&pw.context_new, "pw_context_new"},
        {&pw.context_connect, "pw_context_connect"},
        {&pw.core_disconnect, "pw_core_disconnect"},
        {&pw.proxy_destroy, "pw_proxy_destroy"},
        {&pw.properties_new, "pw_properties_new"},
        {&pw.stream_new, "pw_stream_new"},
        {&pw.stream_add_listener, "pw_stream_add_listener"},
        {&pw.stream_connect, "pw_stream_connect"},
        {&pw.stream_dequeue_buffer, "pw_stream_dequeue_buffer"},
        {&pw.stream_queue_buffer, "pw_stream_queue_buffer"},
        {&pw.stream_set_active, "pw_stream_set_active"},
        {&pw.stream_destroy, "pw_stream_destroy"},
    };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
        void *address = dlsym(lib, symbols[i].name);
        if (!address)
            return false;
        memcpy(symbols[i].slot, &address, sizeof(address));
    }
    return true;
}

bool mime_pipewire_start(void)
{
    pthread_mutex_lock(&g_lock);
    bool first = !g_started;
    g_started = true;
    pthread_mutex_unlock(&g_lock);
    if (!first)
        return g_alive;
    if (!load())
        return false;
    pw.init(nullptr, nullptr);
    struct pw_thread_loop *loop = pw.thread_loop_new("mime-audio-devices", nullptr);
    struct pw_context *context = loop ? pw.context_new(pw.thread_loop_get_loop(loop), nullptr, 0) : nullptr;
    if (!context || pw.thread_loop_start(loop) < 0)
        return false;
    pw.thread_loop_lock(loop);
    g_core = pw.context_connect(context, nullptr, 0);
    g_registry = g_core ? pw_core_get_registry(g_core, PW_VERSION_REGISTRY, 0) : nullptr;
    if (g_registry) {
        pw_core_add_listener(g_core, &g_core_listener, &core_events, nullptr);
        pw_registry_add_listener(g_registry, &g_registry_listener, &registry_events, nullptr);
        pthread_mutex_lock(&g_lock);
        g_alive = true;
        g_sync_seq = pw_core_sync(g_core, PW_ID_CORE, 0);
        pthread_mutex_unlock(&g_lock);
    }
    pw.thread_loop_unlock(loop);
    if (!g_registry)
        return false;
    g_context = context;
    g_loop = loop;
    /* the first list the guest reads already holds what the server tells. */
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 1;
    pthread_mutex_lock(&g_lock);
    while (g_sync_rounds < 3 && pthread_cond_timedwait(&g_synced, &g_lock, &until) == 0) {
    }
    pthread_mutex_unlock(&g_lock);
    return true;
}

static uint32_t form_of(const char *type)
{
    static const struct {
        const char *type;
        uint32_t form;
    } forms[] = {
        {"speaker", MIME_AUDIO_FORM_SPEAKERS},   {"internal", MIME_AUDIO_FORM_SPEAKERS},
        {"hifi", MIME_AUDIO_FORM_SPEAKERS},      {"car", MIME_AUDIO_FORM_SPEAKERS},
        {"portable", MIME_AUDIO_FORM_SPEAKERS},  {"headphones", MIME_AUDIO_FORM_HEADPHONES},
        {"headphone", MIME_AUDIO_FORM_HEADPHONES}, {"line", MIME_AUDIO_FORM_LINE},
        {"aux", MIME_AUDIO_FORM_LINE},           {"mic", MIME_AUDIO_FORM_MICROPHONE},
        {"microphone", MIME_AUDIO_FORM_MICROPHONE}, {"webcam", MIME_AUDIO_FORM_MICROPHONE},
        {"headset", MIME_AUDIO_FORM_HEADSET},    {"handsfree", MIME_AUDIO_FORM_HEADSET},
        {"hands-free", MIME_AUDIO_FORM_HEADSET}, {"handset", MIME_AUDIO_FORM_HANDSET},
        {"earpiece", MIME_AUDIO_FORM_HANDSET},   {"phone", MIME_AUDIO_FORM_HANDSET},
        {"spdif", MIME_AUDIO_FORM_SPDIF},        {"hdmi", MIME_AUDIO_FORM_DISPLAY},
        {"tv", MIME_AUDIO_FORM_DISPLAY},         {"video", MIME_AUDIO_FORM_DISPLAY},
    };
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++)
        if (!strcmp(type, forms[i].type))
            return forms[i].form;
    return MIME_AUDIO_FORM_UNKNOWN;
}

static bool contains_ci(const char *hay, const char *needle)
{
  if (!hay || !hay[0]) {
    return false;
  }
  size_t nlen = strlen(needle);
  if (!nlen) {
    return true;
  }
  for (const char *p = hay; *p; p++) {
    if (strncasecmp(p, needle, nlen) == 0) {
      return true;
    }
  }
  return false;
}

static bool ends_with_ci(const char *text, const char *suffix)
{
  if (!text || !suffix) {
    return false;
  }
  size_t tlen = strlen(text);
  size_t slen = strlen(suffix);
  return tlen >= slen && strcasecmp(text + tlen - slen, suffix) == 0;
}

static bool has_alc_codec(const char *text)
{
  if (!text) {
    return false;
  }
  for (const char *p = text; p[0] && p[1] && p[2] && p[3]; p++) {
    if (strncasecmp(p, "alc", 3) == 0 && isdigit((unsigned char)p[3])) {
      return true;
    }
  }
  return false;
}

static bool audio_meta_has(
  const Object *node, const Object *card, const char *needle)
{
  if (contains_ci(node->mixer, needle) ||
      contains_ci(node->description, needle) ||
      contains_ci(node->name, needle)) {
    return true;
  }
  if (!card) {
    return false;
  }
  return contains_ci(card->mixer, needle) ||
         contains_ci(card->adapter, needle) ||
         contains_ci(card->vendor, needle) ||
         contains_ci(card->product, needle);
}

static bool is_virtual_node(const Object *node, const Object *card)
{
  if (node->is_virtual) {
    return true;
  }
  if (contains_ci(node->media_class, "virtual") ||
      contains_ci(node->media_class, "monitor")) {
    return true;
  }
  if (contains_ci(node->factory, "null-audio-sink") ||
      contains_ci(node->factory, "loopback") ||
      contains_ci(node->factory, "virtual")) {
    return true;
  }
  if (ends_with_ci(node->name, ".monitor") ||
      strcasecmp(node->name, "null") == 0 ||
      strcasecmp(node->description, "null") == 0) {
    return true;
  }

  static const char *const bad_names[] = {
    "auto_null", "auto-null", "null_sink", "null-sink", "null_source",
    "null-source", "sink.null", "source.null", "dummy", "easyeffects",
    "ee_soe", "ee_sie", "jamesdsp", "pulseeffects", "loopback", "virtual",
    "echo-cancel", "echo_cancel", "filter-chain", "filter_chain", "combine",
    "rnnoise", "noisetorch", "deepfilternet", "cadence", "jack_out",
    "jack_in", "pipewire-pulse", "tunnel.", "raop_sink", "roc-", "monitor",
  };
  for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
    if (contains_ci(node->name, bad_names[i])) {
      return true;
    }
  }

  static const char *const bad_descs[] = {
    "dummy output", "dummy input", "auto-null", "auto_null", "null output",
    "null input", "null sink", "null source", "null audio", "easyeffects",
    "jamesdsp", "pulseeffects", "loopback", "monitor of ", "virtual sink",
    "virtual source", "virtual speaker", "virtual mic", "virtual audio",
    "virtual surround", "echo-cancel", "echo cancel", "noisetorch",
    "simultaneous output", "combined sink", "filter chain", "pipewire",
  };
  for (size_t i = 0; i < sizeof(bad_descs) / sizeof(bad_descs[0]); i++) {
    if (contains_ci(node->description, bad_descs[i])) {
      return true;
    }
  }

  if (card) {
    static const char *const bad_cards[] = {
      "dummy", "null", "easyeffects", "jamesdsp", "pulseeffects",
      "loopback", "virtual", "pipewire",
    };
    for (size_t i = 0; i < sizeof(bad_cards) / sizeof(bad_cards[0]); i++) {
      if (contains_ci(card->adapter, bad_cards[i])) {
        return true;
      }
    }
  }
  return false;
}

static uint32_t infer_form(
  const Object *node, const Object *card, const char *route_desc,
  const char *route_type, bool capture)
{
  uint32_t form = route_type && route_type[0]
    ? form_of(route_type)
    : MIME_AUDIO_FORM_UNKNOWN;
  if (form == MIME_AUDIO_FORM_UNKNOWN && card && card->form[0]) {
    form = form_of(card->form);
  }
  if (form != MIME_AUDIO_FORM_UNKNOWN) {
    return form;
  }

  const char *texts[3] = {route_desc, node->description, node->name};
  for (size_t i = 0; i < 3; i++) {
    const char *t = texts[i];
    if (!t || !t[0]) {
      continue;
    }
    if (contains_ci(t, "headset") || contains_ci(t, "handsfree") ||
        contains_ci(t, "hands-free")) {
      return MIME_AUDIO_FORM_HEADSET;
    }
    if (contains_ci(t, "headphone")) {
      return MIME_AUDIO_FORM_HEADPHONES;
    }
    if (contains_ci(t, "hdmi") || contains_ci(t, "displayport") ||
        contains_ci(t, "dp-")) {
      return MIME_AUDIO_FORM_DISPLAY;
    }
    if (contains_ci(t, "spdif") || contains_ci(t, "s/pdif") ||
        contains_ci(t, "iec958") || contains_ci(t, "optical") ||
        contains_ci(t, "digital")) {
      return MIME_AUDIO_FORM_SPDIF;
    }
    if (contains_ci(t, "line in") || contains_ci(t, "line-in") ||
        contains_ci(t, "line out") || contains_ci(t, "line-out") ||
        contains_ci(t, "aux")) {
      return MIME_AUDIO_FORM_LINE;
    }
    if (contains_ci(t, "mic")) {
      return MIME_AUDIO_FORM_MICROPHONE;
    }
    if (contains_ci(t, "speaker")) {
      return MIME_AUDIO_FORM_SPEAKERS;
    }
  }
  return capture ? MIME_AUDIO_FORM_MICROPHONE : MIME_AUDIO_FORM_SPEAKERS;
}

static void normalize_port(uint32_t form, bool capture, char *out, size_t size)
{
  const char *port = nullptr;
  if (capture) {
    switch (form) {
      case MIME_AUDIO_FORM_HEADSET:
        port = "Headset Microphone";
        break;
      case MIME_AUDIO_FORM_LINE:
        port = "Line In";
        break;
      case MIME_AUDIO_FORM_SPDIF:
        port = "Digital Audio";
        break;
      default:
        port = "Microphone";
        break;
    }
  }
  else {
    switch (form) {
      case MIME_AUDIO_FORM_HEADPHONES:
        port = "Headphones";
        break;
      case MIME_AUDIO_FORM_HEADSET:
        port = "Headset Earphone";
        break;
      case MIME_AUDIO_FORM_HANDSET:
        port = "Handset";
        break;
      case MIME_AUDIO_FORM_LINE:
        port = "Line Out";
        break;
      case MIME_AUDIO_FORM_SPDIF:
      case MIME_AUDIO_FORM_DISPLAY:
        port = "Digital Audio";
        break;
      default:
        port = "Speakers";
        break;
    }
  }
  copy(out, size, port);
}

static void strip_alsa_suffix(char *text)
{
  static const char *const suffixes[] = {
    " Digital Stereo (IEC958)",
    " Digital Stereo (HDMI)",
    " Analog Stereo",
    " Analog Mono",
    " Digital Stereo",
    " Surround 7.1",
    " Surround 5.1",
    " Surround 4.0",
    " Multichannel",
    " Mono",
    " Stereo",
    " IEC958",
    " Pro",
  };
  bool changed = true;
  while (changed) {
    changed = false;
    size_t len = strlen(text);
    while (len && (text[len - 1] == ' ' || text[len - 1] == '\t')) {
      text[--len] = 0;
    }
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
      if (ends_with_ci(text, suffixes[i])) {
        text[len - strlen(suffixes[i])] = 0;
        changed = true;
        break;
      }
    }
  }
}

static void normalize_adapter(
  const Object *node, const Object *card, uint32_t form, char *out,
  size_t size)
{
  const char *bus = (card && card->bus[0]) ? card->bus : node->bus;
  bool is_usb_bt = !strcasecmp(bus, "usb") || !strcasecmp(bus, "bluetooth");
  if (is_usb_bt) {
    const char *raw = (card && card->product[0]) ? card->product
                      : (card && card->adapter[0]) ? card->adapter
                                                   : node->description;
    if (raw && raw[0] && !contains_ci(raw, "alsa_") &&
        !contains_ci(raw, "pci-") && !contains_ci(raw, "built-in audio") &&
        !contains_ci(raw, "hd audio controller")) {
      char clean[64];
      copy(clean, sizeof(clean), raw);
      strip_alsa_suffix(clean);
      if (clean[0]) {
        if (!strcasecmp(clean, "usb audio")) {
          copy(out, size, "USB Audio Device");
        }
        else {
          copy(out, size, clean);
        }
        return;
      }
    }
    copy(out, size, "USB Audio Device");
    return;
  }

  uint32_t vid = card ? card->vendor_id : 0;
  bool is_display = form == MIME_AUDIO_FORM_DISPLAY;
  bool has_realtek = audio_meta_has(node, card, "realtek") ||
                     has_alc_codec(node->mixer) ||
                     (card && has_alc_codec(card->mixer));
  if (has_realtek && !is_display) {
    copy(out, size, "Realtek(R) Audio");
    return;
  }

  if (vid == 0x10DEu || audio_meta_has(node, card, "nvidia")) {
    copy(out, size, "NVIDIA High Definition Audio");
    return;
  }

  bool is_amd = vid == 0x1002u || vid == 0x1022u ||
                audio_meta_has(node, card, "amd") ||
                audio_meta_has(node, card, "radeon") ||
                audio_meta_has(node, card, "navi") ||
                audio_meta_has(node, card, "ati ") ||
                audio_meta_has(node, card, "starship") ||
                audio_meta_has(node, card, "matisse") ||
                audio_meta_has(node, card, "family 17h") ||
                audio_meta_has(node, card, "family 19h") ||
                audio_meta_has(node, card, "family 1ah") ||
                audio_meta_has(node, card, "rembrandt") ||
                audio_meta_has(node, card, "raphael") ||
                audio_meta_has(node, card, "renoir") ||
                audio_meta_has(node, card, "cezanne") ||
                audio_meta_has(node, card, "phoenix");
  if (is_amd) {
    if (is_display || vid == 0x1002u || audio_meta_has(node, card, "radeon") ||
        audio_meta_has(node, card, "navi")) {
      copy(out, size, "AMD High Definition Audio Device");
    }
    else {
      copy(out, size, "High Definition Audio Device");
    }
    return;
  }

  bool is_intel = vid == 0x8086u || audio_meta_has(node, card, "intel") ||
                  audio_meta_has(node, card, "smart sound") ||
                  audio_meta_has(node, card, "tiger lake") ||
                  audio_meta_has(node, card, "alder lake") ||
                  audio_meta_has(node, card, "raptor lake") ||
                  audio_meta_has(node, card, "meteor lake") ||
                  audio_meta_has(node, card, "arrow lake") ||
                  audio_meta_has(node, card, "comet lake") ||
                  audio_meta_has(node, card, "cannon lake") ||
                  audio_meta_has(node, card, "coffee lake") ||
                  audio_meta_has(node, card, "kaby lake") ||
                  audio_meta_has(node, card, "skylake");
  if (is_intel) {
    if (is_display || audio_meta_has(node, card, "hdmi") ||
        audio_meta_has(node, card, "displayport")) {
      copy(out, size, "Intel(R) Display Audio");
    }
    else if (audio_meta_has(node, card, "smart sound") ||
             audio_meta_has(node, card, "sof")) {
      copy(out, size, "Intel(R) Smart Sound Technology");
    }
    else {
      copy(out, size, "High Definition Audio Device");
    }
    return;
  }

  if (audio_meta_has(node, card, "conexant")) {
    copy(out, size, "Conexant SmartAudio HD");
    return;
  }
  if (audio_meta_has(node, card, "cirrus")) {
    copy(out, size, "Cirrus Logic Superior High Definition Audio");
    return;
  }
  if (audio_meta_has(node, card, "creative") ||
      audio_meta_has(node, card, "sound blaster")) {
    copy(out, size, "Sound Blaster Audio");
    return;
  }
  if (audio_meta_has(node, card, "c-media") ||
      audio_meta_has(node, card, "cmedia")) {
    copy(out, size, "C-Media Audio");
    return;
  }
  if (audio_meta_has(node, card, "via ")) {
    copy(out, size, "VIA High Definition Audio");
    return;
  }

  copy(out, size, "High Definition Audio Device");
}

void mime_pipewire_list(bool capture, MimeAudioDeviceList *out)
{
    memset(out, 0, sizeof(*out));
    MimeAudioDevice *chosen = nullptr;
    pthread_mutex_lock(&g_lock);
    for (const Object *node = g_alive ? g_objects : nullptr; node && out->count < MIME_AUDIO_MAX_DEVICES; node = node->next) {
        if (node->kind != KIND_NODE || node->capture != capture || !node->description[0])
            continue;
        const Object *card = nullptr;
        for (const Object *o = g_objects; o && !card; o = o->next)
            if (o->kind == KIND_DEVICE && o->id == node->device)
                card = o;
        if (is_virtual_node(node, card))
            continue;

        MimeAudioDevice *d = &out->devices[out->count++];
        d->id = node->id;
        /* what the server mixes in, for a device that tells no format of its own. */
        d->rate = 48000;
        d->channels = 2;
        d->bits = 32;
        d->is_float = 1;
        if (node->bits) {
            d->bits = node->bits;
            d->is_float = node->is_float;
            d->valid_bits = node->valid_bits;
            if (node->resolution && node->resolution < d->bits && !d->is_float)
                d->valid_bits = node->resolution;
            if (node->rate)
                d->rate = node->rate;
            if (node->channels) {
                d->channels = node->channels;
                d->channel_mask = node->channel_mask;
            }
        }
        if (!chosen && g_default[capture][0] && !strcmp(g_default[capture], node->name))
            chosen = d;

        const char *route_desc = nullptr;
        const char *route_type = nullptr;
        if (card) {
          for (uint32_t i = 0; i < card->route_count; i++) {
            const Route *route = &card->routes[i];
            if (route->device != node->route_device ||
                (route->direction == SPA_DIRECTION_INPUT) != capture) {
              continue;
            }
            route_desc = route->description;
            route_type = route->type;
          }
        }

        d->form = infer_form(node, card, route_desc, route_type, capture);
        normalize_port(d->form, capture, d->port, sizeof(d->port));
        normalize_adapter(node, card, d->form, d->adapter, sizeof(d->adapter));
        snprintf(d->name, sizeof(d->name), "%s (%s)", d->port, d->adapter);
    }
    if (!chosen && out->count)
        chosen = &out->devices[0];
    if (chosen)
        chosen->flags |= MIME_AUDIO_DEVICE_DEFAULT;
    pthread_mutex_unlock(&g_lock);
}

struct MimePwStream {
    struct pw_stream *stream;
    Client *client;
    struct spa_hook listener;
    MimePwProcess process;
    void *ctx;
    uint32_t stride;
    bool capture;
    bool failed;
};

static void stream_process(void *data)
{
    MimePwStream *s = data;
    struct pw_buffer *b = pw.stream_dequeue_buffer(s->stream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data && s->capture) {
        uint32_t offset = SPA_MIN(d->chunk->offset, d->maxsize);
        uint32_t size = SPA_MIN(d->chunk->size, d->maxsize - offset);
        s->process(s->ctx, (uint8_t *)d->data + offset, size / s->stride);
    } else if (d->data) {
        uint32_t frames = d->maxsize / s->stride;
        if (b->requested && b->requested < frames)
            frames = (uint32_t)b->requested;
        s->process(s->ctx, d->data, frames);
        d->chunk->offset = 0;
        d->chunk->stride = (int32_t)s->stride;
        d->chunk->size = frames * s->stride;
    }
    pw.stream_queue_buffer(s->stream, b);
}

static void stream_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    MimePwStream *s = data;
    if (state == PW_STREAM_STATE_ERROR) {
        __atomic_store_n(&s->failed, true, __ATOMIC_RELEASE);
        pthread_mutex_lock(&g_lock);
        note_change_locked();
        pthread_mutex_unlock(&g_lock);
    }
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = stream_state,
    .process = stream_process,
};

/* the speakers of a count of channels in the order windows has them. */
static void positions_of(uint32_t channels, uint32_t *position)
{
    static const uint32_t layouts[9][8] = {
        {0},
        {SPA_AUDIO_CHANNEL_MONO},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_LFE},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_RL, SPA_AUDIO_CHANNEL_RR},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC, SPA_AUDIO_CHANNEL_RL, SPA_AUDIO_CHANNEL_RR},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC, SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_RL,
         SPA_AUDIO_CHANNEL_RR},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC, SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_RC,
         SPA_AUDIO_CHANNEL_SL, SPA_AUDIO_CHANNEL_SR},
        {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC, SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_RL,
         SPA_AUDIO_CHANNEL_RR, SPA_AUDIO_CHANNEL_SL, SPA_AUDIO_CHANNEL_SR},
    };
    for (uint32_t i = 0; i < channels && channels <= 8; i++)
        position[i] = layouts[channels][i];
}

static Client *client_get(const MimePwProgram *program)
{
    for (Client *c = g_clients; c; c = c->next)
        if (c->pid == program->pid)
            return c;
    Client *c = calloc(1, sizeof(*c));
    if (!c)
        return nullptr;
    struct pw_properties *props =
        pw.properties_new(PW_KEY_APP_NAME, program->name, PW_KEY_APP_PROCESS_BINARY, program->binary,
                          program->icon[0] ? PW_KEY_APP_ICON_NAME : nullptr, program->icon, nullptr);
    c->core = props ? pw.context_connect(g_context, props, 0) : nullptr;
    if (!c->core) {
        free(c);
        return nullptr;
    }
    c->pid = program->pid;
    copy(c->name, sizeof(c->name), program->name);
    c->next = g_clients;
    g_clients = c;
    return c;
}

static void client_put(Client *c)
{
    if (--c->streams)
        return;
    for (Client **at = &g_clients; *at; at = &(*at)->next)
        if (*at == c) {
            *at = c->next;
            break;
        }
    pw.core_disconnect(c->core);
    free(c);
}

MimePwStream *mime_pipewire_open(const MimePwProgram *program, bool capture, uint32_t device, uint32_t rate,
                                 uint32_t channels, uint32_t bits, bool is_float, MimePwProcess process, void *ctx)
{
    if (!g_loop || !channels || channels > 8)
        return nullptr;
    /* a device the guest names is told by the name the server knows it by. */
    char target[256] = "";
    if (device) {
        pthread_mutex_lock(&g_lock);
        for (const Object *o = g_alive ? g_objects : nullptr; o; o = o->next)
            if (o->kind == KIND_NODE && o->id == device && o->capture == capture)
                copy(target, sizeof(target), o->name);
        pthread_mutex_unlock(&g_lock);
        if (!target[0])
            return nullptr;
    }
    MimePwStream *s = calloc(1, sizeof(*s));
    if (!s)
        return nullptr;
    s->process = process;
    s->ctx = ctx;
    s->capture = capture;
    s->stride = channels * bits / 8;
    struct spa_audio_info_raw info = {
        .format = is_float ? SPA_AUDIO_FORMAT_F32_LE
                  : bits == 16 ? SPA_AUDIO_FORMAT_S16_LE
                  : bits == 24 ? SPA_AUDIO_FORMAT_S24_LE
                               : SPA_AUDIO_FORMAT_S32_LE,
        .rate = rate,
        .channels = channels,
    };
    positions_of(channels, info.position);
    uint8_t buffer[1024];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    /* the period of windows' own mixer. */
    char latency[32];
    snprintf(latency, sizeof(latency), "%u/%u", rate / 100, rate);
    pw.thread_loop_lock(g_loop);
    s->client = client_get(program);
    bool ok = s->client != nullptr;
    if (ok) {
        s->client->streams++;
        const char *name = s->client->name;
        struct pw_properties *props =
            pw.properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, capture ? "Capture" : "Playback",
                              PW_KEY_MEDIA_ROLE, "Game", PW_KEY_NODE_NAME, name, PW_KEY_NODE_LATENCY, latency,
                              target[0] ? PW_KEY_TARGET_OBJECT : nullptr, target, PW_KEY_NODE_DONT_RECONNECT, "true",
                              nullptr);
        s->stream = props ? pw.stream_new(s->client->core, name, props) : nullptr;
        ok = s->stream != nullptr;
    }
    if (ok) {
        pw.stream_add_listener(s->stream, &s->listener, &stream_events, s);
        ok = pw.stream_connect(s->stream, capture ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, PW_ID_ANY,
                               PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS |
                                   PW_STREAM_FLAG_INACTIVE,
                               params, 1) >= 0;
        if (!ok)
            pw.stream_destroy(s->stream);
    }
    if (!ok && s->client)
        client_put(s->client);
    pw.thread_loop_unlock(g_loop);
    if (!ok) {
        free(s);
        return nullptr;
    }
    return s;
}

bool mime_pipewire_run(MimePwStream *s, bool running)
{
    pw.thread_loop_lock(g_loop);
    bool ok = pw.stream_set_active(s->stream, running) >= 0;
    pw.thread_loop_unlock(g_loop);
    return ok;
}

bool mime_pipewire_failed(const MimePwStream *s)
{
    return __atomic_load_n(&s->failed, __ATOMIC_ACQUIRE);
}

void mime_pipewire_close(MimePwStream *s)
{
    pw.thread_loop_lock(g_loop);
    pw.stream_destroy(s->stream);
    client_put(s->client);
    pw.thread_loop_unlock(g_loop);
    free(s);
}
