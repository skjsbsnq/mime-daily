#include "mvk_host.h"

#include "dxbc/dxbc.h"
#include "dxil/dxil.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#ifndef __APPLE__
#include <sys/resource.h>
#endif

#define HOST_ARENA_SIZE (4u << 20)
#define HOST_ARENA_BUMP_MAGIC 0xD12B057A57AC4001ull
#define HOST_ARENA_HEAP_MAGIC 0xD12B057A4EA90002ull

typedef struct HostArena {
    uint8_t *buf;
    size_t used, cap;
} HostArena;

static pthread_key_t g_arena_key;
static pthread_once_t g_arena_once = PTHREAD_ONCE_INIT;

static void arena_destroy(void *p)
{
    HostArena *a = p;
    if (!a)
        return;
    free(a->buf);
    free(a);
}

static void arena_key_init(void)
{
    pthread_key_create(&g_arena_key, arena_destroy);
}

static HostArena *arena_get(void)
{
    pthread_once(&g_arena_once, arena_key_init);
    HostArena *a = pthread_getspecific(g_arena_key);
    if (!a) {
        a = calloc(1, sizeof(*a));
        if (!a)
            return nullptr;
        a->buf = malloc(HOST_ARENA_SIZE);
        if (a->buf)
            a->cap = HOST_ARENA_SIZE;
        pthread_setspecific(g_arena_key, a);
    }
    return a;
}

static void *arena_alloc(void *ctx, size_t size)
{
    HostArena *a = ctx;
    size_t aligned = (size + 15u) & ~(size_t)15u;
    size_t total = 16u + aligned;
    if (a && a->buf && total <= a->cap && a->used <= a->cap - total) {
        uint8_t *p = a->buf + a->used;
        a->used += total;
        ((uint64_t *)p)[0] = HOST_ARENA_BUMP_MAGIC;
        return p + 16;
    }
    uint8_t *p = malloc(total);
    if (!p)
        return nullptr;
    ((uint64_t *)p)[0] = HOST_ARENA_HEAP_MAGIC;
    return p + 16;
}

static void arena_free(void *ctx, void *ptr)
{
    (void)ctx;
    if (!ptr)
        return;
    uint8_t *p = (uint8_t *)ptr - 16;
    if (((uint64_t *)p)[0] == HOST_ARENA_HEAP_MAGIC)
        free(p);
}

static void hash_mix(uint64_t *h0, uint64_t *h1, const void *data, size_t len)
{
    const uint8_t *p = data;
    uint64_t a = *h0, b = *h1;
    while (len >= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        a ^= v;
        a *= 0x100000001b3ull;
        a ^= a >> 31;
        b ^= v + 0x9e3779b97f4a7c15ull;
        b *= 0xbf58476d1ce4e5b9ull;
        b ^= b >> 27;
        p += 8;
        len -= 8;
    }
    while (len--) {
        a ^= *p;
        a *= 0x100000001b3ull;
        b ^= (uint64_t)*p + 0x9e3779b97f4a7c15ull;
        b *= 0xbf58476d1ce4e5b9ull;
        p++;
    }
    *h0 = a;
    *h1 = b;
}

static void hash_u32(uint64_t *h0, uint64_t *h1, uint32_t v)
{
    hash_mix(h0, h1, &v, sizeof(v));
}

static void hash_u64(uint64_t *h0, uint64_t *h1, uint64_t v)
{
    hash_mix(h0, h1, &v, sizeof(v));
}

enum { ENTRY_COMPILING = 1, ENTRY_READY = 2, ENTRY_FAILED = 3, ENTRY_PREREG = 4 };

typedef struct StageEntry {
    uint64_t h0, h1;
    int state;
    uint32_t *spirv;
    uint32_t spirv_words;
    uint32_t wave_min, wave_max, wave_preferred;
} StageEntry;

enum { GPL_VI = 0, GPL_PRERAST = 1, GPL_FS = 2, GPL_FRAGOUT = 3 };

typedef struct GplEntry {
    uint64_t h0, h1;
    uint32_t kind;
    VkPipelineLayout layout;
    int state;
    VkPipeline lib;
} GplEntry;

enum { HOT_IDLE = 1, HOT_QUEUED = 2, HOT_COMPILING = 3, HOT_DONE = 4, HOT_CANCELLED = 5 };

typedef struct HotGfxEntry {
    uint64_t pipeline_id;
    VkPipeline gpl_pipe;
    VkPipelineLayout layout;
    VkPipelineCache cache;
    VkPipelineCreateFlags flags;
    int state;
    bool busy;
    bool queued;
    uint8_t binds;
    struct HotGfxEntry *qnext;

    /* borrowed SPIR-V pointers into pc->stages (live until mvk_d12pipe_close). */
    const uint32_t *vs_spirv, *ps_spirv;
    uint32_t vs_words, ps_words;
    uint32_t vs_wave, ps_wave;

    VkVertexInputBindingDescription bindings[32];
    uint32_t binding_count;
    VkVertexInputBindingDivisorDescriptionKHR divisors[32];
    uint32_t divisor_count;
    VkVertexInputAttributeDescription attrs[32];
    uint32_t attr_count;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineViewportStateCreateInfo vp;
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineRasterizationDepthClipStateCreateInfoEXT depth_clip;
    bool has_depth_clip;
    VkPipelineRasterizationConservativeStateCreateInfoEXT conservative;
    bool has_conservative;
    VkPipelineRasterizationLineStateCreateInfoEXT line_state;
    bool has_line_state;
    VkPipelineMultisampleStateCreateInfo ms;
    VkSampleMask sample_mask;
    bool has_sample_mask;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendStateCreateInfo cb;
    VkPipelineColorBlendAttachmentState cb_att[8];
    VkPipelineRenderingCreateInfo rend;
    VkFormat color_fmts[8];
    VkPipelineFragmentShadingRateStateCreateInfoKHR fsr;
    bool has_fsr;
    VkDynamicState dyn[24];
    uint32_t dyn_count;
    bool has_vi, has_ia, has_vp, has_rs, has_ms, has_ds, has_cb, has_rend;
} HotGfxEntry;

#define HOT_CHUNK_BITS 12
#define HOT_CHUNK_IDS (1u << HOT_CHUNK_BITS)
#define HOT_MAX_CHUNKS 256u

typedef struct MvkD12PipeCache {
    MvkConnection *conn;
    pthread_mutex_t stage_lock;
    pthread_cond_t stage_cond;
    StageEntry **stages;
    size_t stage_count, stage_cap;

    pthread_mutex_t gpl_lock;
    pthread_cond_t gpl_cond;
    GplEntry **gpls;
    size_t gpl_count, gpl_cap;

    /* on-demand background monolithic upgrade for fast-linked GPL pipelines that are actually bound. */
    pthread_mutex_t hot_lock;
    pthread_cond_t hot_work_cond;
    pthread_cond_t hot_done_cond;
    HotGfxEntry **hot_tab;
    size_t hot_count, hot_cap;
    uint8_t *hot_chunks[HOT_MAX_CHUNKS];
    volatile uint32_t hot_idle;
    HotGfxEntry *lto_head, *lto_tail;
    pthread_t lto_threads[2];
    uint32_t lto_thread_count;
    bool stopping;
    VkPipeline *retired;
    size_t retired_count, retired_cap;

    /* host-side disk persistence for compiled SPIR-V and driver VkPipelineCache. */
    pthread_mutex_t disk_lock;
    int spirv_fd;
    uint64_t spirv_bytes;
    VkPipelineCache vk_cache;
    char vk_cache_path[MIME_PATH_MAX];
} MvkD12PipeCache;

#define D12_HOST_SPIRV_MAGIC 0x56505344u
#define D12_HOST_SPIRV_VERSION 2u
#define D12_HOST_SPIRV_MAX_FILE (256ull << 20)
#define D12_HOST_VKPIPE_MAX_FILE (128ull << 20)

typedef struct D12HostSpirvRecord {
    uint32_t magic;
    uint32_t version;
    uint64_t h0, h1;
    uint32_t spirv_words;
    uint32_t wave_min, wave_max, wave_preferred;
} D12HostSpirvRecord;

static bool write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool read_all(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static StageEntry *stage_find_locked(MvkD12PipeCache *pc, uint64_t h0, uint64_t h1);
static bool stage_put_locked(MvkD12PipeCache *pc, StageEntry *e);

static void host_spirv_cache_init(MvkD12PipeCache *pc, const char *dir)
{
    pc->spirv_fd = -1;
    char path[MIME_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/d12_spirv_v2.cache", dir) >= (int)sizeof(path))
        return;
    int fd = open(path, O_RDWR | O_CREAT | O_APPEND, 0644);
    if (fd < 0)
        return;
    pc->spirv_fd = fd;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || (uint64_t)st.st_size > D12_HOST_SPIRV_MAX_FILE)
        return;
    uint64_t total = (uint64_t)st.st_size, off = 0;
    while (off + sizeof(D12HostSpirvRecord) <= total) {
        D12HostSpirvRecord rec;
        if (!read_all(fd, &rec, sizeof(rec)))
            break;
        uint64_t bytes = (uint64_t)rec.spirv_words * 4u;
        if (rec.magic != D12_HOST_SPIRV_MAGIC || rec.version != D12_HOST_SPIRV_VERSION || !rec.h0 ||
            !rec.spirv_words || bytes > total - (off + sizeof(rec)))
            break;
        uint32_t *spv = malloc(bytes);
        if (!spv) {
            /* Allocation failure says nothing about the remaining records. Keep them for the next load. */
            pc->spirv_bytes = total;
            return;
        }
        if (!read_all(fd, spv, bytes) || spv[0] != 0x07230203u) {
            free(spv);
            break;
        }
        if (!stage_find_locked(pc, rec.h0, rec.h1)) {
            StageEntry *e = calloc(1, sizeof(*e));
            if (e) {
                e->h0 = rec.h0;
                e->h1 = rec.h1;
                e->state = ENTRY_READY;
                e->spirv = spv;
                e->spirv_words = rec.spirv_words;
                e->wave_min = rec.wave_min;
                e->wave_max = rec.wave_max;
                e->wave_preferred = rec.wave_preferred;
            }
            if (!e || !stage_put_locked(pc, e)) {
                free(e);
                free(spv);
            }
        } else {
            free(spv);
        }
        off += sizeof(rec) + bytes;
    }
    if (off < total)
        (void)ftruncate(fd, (off_t)off);
    pc->spirv_bytes = off;
}

static void host_spirv_cache_append(MvkD12PipeCache *pc, uint64_t h0, uint64_t h1, const uint32_t *spv,
                                    uint32_t words, uint32_t wmin, uint32_t wmax, uint32_t wpref)
{
    if (pc->spirv_fd < 0 || !h0 || !spv || !words)
        return;
    uint64_t bytes = (uint64_t)words * 4u;
    uint64_t total = sizeof(D12HostSpirvRecord) + bytes;
    pthread_mutex_lock(&pc->disk_lock);
    if (pc->spirv_bytes + total <= D12_HOST_SPIRV_MAX_FILE) {
        D12HostSpirvRecord rec = {D12_HOST_SPIRV_MAGIC, D12_HOST_SPIRV_VERSION, h0, h1, words, wmin, wmax, wpref};
        struct iovec iov[2] = {{&rec, sizeof(rec)}, {(void *)spv, (size_t)bytes}};
        ssize_t n;
        do {
            n = writev(pc->spirv_fd, iov, 2);
        } while (n < 0 && errno == EINTR);
        if (n == (ssize_t)total)
            pc->spirv_bytes += total;
    }
    pthread_mutex_unlock(&pc->disk_lock);
}

static void host_vk_cache_init(MvkConnection *c, MvkD12PipeCache *pc, const char *dir)
{
    if (!c->device || !c->physical_device || !c->fn.vkGetPhysicalDeviceProperties || !c->fn.vkCreatePipelineCache)
        return;
    VkPhysicalDeviceProperties props = {};
    c->fn.vkGetPhysicalDeviceProperties(c->physical_device, &props);
    if (snprintf(pc->vk_cache_path, sizeof(pc->vk_cache_path), "%s/d12_vkpipe_%04x_%04x.cache", dir, props.vendorID,
                 props.deviceID) >= (int)sizeof(pc->vk_cache_path)) {
        pc->vk_cache_path[0] = 0;
        return;
    }
    void *initial = nullptr;
    size_t initial_size = 0;
    int fd = open(pc->vk_cache_path, O_RDONLY);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0 && (uint64_t)st.st_size <= D12_HOST_VKPIPE_MAX_FILE) {
            initial = malloc((size_t)st.st_size);
            if (initial && read_all(fd, initial, (size_t)st.st_size))
                initial_size = (size_t)st.st_size;
            else {
                free(initial);
                initial = nullptr;
            }
        }
        close(fd);
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = initial_size;
    ci.pInitialData = initial;
    if (c->fn.vkCreatePipelineCache(c->device, &ci, nullptr, &pc->vk_cache) != VK_SUCCESS)
        pc->vk_cache = VK_NULL_HANDLE;
    free(initial);
}

static void host_vk_cache_save(MvkConnection *c, MvkD12PipeCache *pc)
{
    if (!pc->vk_cache || !c->device)
        return;
    if (pc->vk_cache_path[0] && c->fn.vkGetPipelineCacheData) {
        size_t size = 0;
        if (c->fn.vkGetPipelineCacheData(c->device, pc->vk_cache, &size, nullptr) == VK_SUCCESS && size > 0 &&
            size <= D12_HOST_VKPIPE_MAX_FILE) {
            void *data = malloc(size);
            if (data && c->fn.vkGetPipelineCacheData(c->device, pc->vk_cache, &size, data) == VK_SUCCESS && size > 0) {
                char tmp[sizeof(pc->vk_cache_path) + sizeof(".XXXXXX")];
                snprintf(tmp, sizeof(tmp), "%s.XXXXXX", pc->vk_cache_path);
                int fd = mkstemp(tmp);
                if (fd >= 0) {
                  bool ok = write_all(fd, data, size);
                  if (close(fd) != 0 || !ok || rename(tmp, pc->vk_cache_path))
                    unlink(tmp);
                }
            }
            free(data);
        }
    }
    if (c->fn.vkDestroyPipelineCache)
        c->fn.vkDestroyPipelineCache(c->device, pc->vk_cache, nullptr);
    pc->vk_cache = VK_NULL_HANDLE;
}

static pthread_mutex_t g_cache_init_lock = PTHREAD_MUTEX_INITIALIZER;

static MvkD12PipeCache *cache_of(MvkConnection *c)
{
    MvkD12PipeCache *pc = __atomic_load_n(&c->d12pipe, __ATOMIC_ACQUIRE);
    if (pc)
        return pc;
    pthread_mutex_lock(&g_cache_init_lock);
    pc = c->d12pipe;
    if (!pc) {
        pc = calloc(1, sizeof(*pc));
        if (pc) {
            pc->conn = c;
            pthread_mutex_init(&pc->stage_lock, nullptr);
            pthread_cond_init(&pc->stage_cond, nullptr);
            pthread_mutex_init(&pc->gpl_lock, nullptr);
            pthread_cond_init(&pc->gpl_cond, nullptr);
            pthread_mutex_init(&pc->hot_lock, nullptr);
            pthread_cond_init(&pc->hot_work_cond, nullptr);
            pthread_cond_init(&pc->hot_done_cond, nullptr);
            pthread_mutex_init(&pc->disk_lock, nullptr);
            pc->spirv_fd = -1;
            const MimePaths *paths = mime_daemon_paths();
            if (paths && paths->cache[0]) {
              host_spirv_cache_init(pc, paths->cache);
              host_vk_cache_init(c, pc, paths->cache);
            }
            __atomic_store_n(&c->d12pipe, pc, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_cache_init_lock);
    return pc;
}

static void stage_key(const MvkD12HostStage *s, uint64_t *o0, uint64_t *o1)
{
    uint64_t h0 = 0xcbf29ce484222325ull, h1 = 0x84222325cbf29ce4ull;
    uint32_t meta[6] = {s->stage, s->dxil_size, s->binding_count, s->sample_count, s->flags, s->inf_nan_widths};
    hash_mix(&h0, &h1, meta, sizeof(meta));
    if (s->vk_stage == VK_SHADER_STAGE_COMPUTE_BIT)
      hash_u32(&h0, &h1, DXIL_COMPUTE_REVISION);
    if (s->binding_count && s->bindings)
        hash_mix(&h0, &h1, s->bindings, (size_t)s->binding_count * sizeof(DxbcRootBinding));
    if (s->dxil_size && s->dxil)
        hash_mix(&h0, &h1, s->dxil, s->dxil_size);
    if (!h0)
        h0 = 1;
    *o0 = h0;
    *o1 = h1;
}

static StageEntry *stage_find_locked(MvkD12PipeCache *pc, uint64_t h0, uint64_t h1)
{
    if (!pc->stage_cap)
        return nullptr;
    size_t mask = pc->stage_cap - 1;
    for (size_t i = (size_t)h0 & mask; pc->stages[i]; i = (i + 1) & mask)
        if (pc->stages[i]->h0 == h0 && pc->stages[i]->h1 == h1)
            return pc->stages[i];
    return nullptr;
}

static bool stage_put_locked(MvkD12PipeCache *pc, StageEntry *e)
{
    if ((pc->stage_count + 1) * 2 > pc->stage_cap) {
        size_t ncap = pc->stage_cap ? pc->stage_cap * 2 : 2048;
        StageEntry **ntab = calloc(ncap, sizeof(*ntab));
        if (!ntab)
            return false;
        size_t mask = ncap - 1;
        for (size_t i = 0; i < pc->stage_cap; i++) {
            StageEntry *old = pc->stages[i];
            if (!old)
                continue;
            size_t j = (size_t)old->h0 & mask;
            while (ntab[j])
                j = (j + 1) & mask;
            ntab[j] = old;
        }
        free(pc->stages);
        pc->stages = ntab;
        pc->stage_cap = ncap;
    }
    size_t mask = pc->stage_cap - 1;
    size_t i = (size_t)e->h0 & mask;
    while (pc->stages[i])
        i = (i + 1) & mask;
    pc->stages[i] = e;
    pc->stage_count++;
    return true;
}

typedef struct CompiledStage {
    uint64_t h0, h1;
    const uint32_t *spirv;
    uint32_t *owned_spirv;
    uint32_t spirv_words;
    uint32_t required_wave;
    VkShaderStageFlagBits vk_stage;
} CompiledStage;

static uint32_t resolve_wave_size(const MvkD12HostStage *s, uint32_t wmin, uint32_t wmax, uint32_t wpref, bool *ok)
{
    *ok = true;
    if (!wmin)
        return 0;
    bool control = (s->wave_stages & s->vk_stage) != 0;
    uint32_t size = 0, cand[8], n = 0;
    if (wpref)
        cand[n++] = wpref;
    for (uint32_t want = wmin; want && want <= wmax && n < 8; want *= 2)
        cand[n++] = want;
    for (uint32_t i = 0; i < n && !size; i++)
        if (cand[i] == s->wave_size || (control && cand[i] >= s->wave_min && cand[i] <= s->wave_max))
            size = cand[i];
    if (!size) {
        *ok = false;
        return 0;
    }
    return (s->wave_min != s->wave_max && control) ? size : 0;
}

static void free_shader_info(DxbcShaderInfo *info, const MimeAllocator *alloc)
{
    alloc->free(alloc->ctx, info->inputs.elements);
    alloc->free(alloc->ctx, info->outputs.elements);
    alloc->free(alloc->ctx, info->patch_constants.elements);
    alloc->free(alloc->ctx, info->spirv);
    memset(info, 0, sizeof(*info));
}

static bool compile_dxil_raw(const MvkD12HostStage *s, uint32_t **out_spirv, uint32_t *out_words,
                             uint32_t *wmin, uint32_t *wmax, uint32_t *wpref)
{
    if (!s->dxil || !s->dxil_size || s->binding_stride != sizeof(DxbcRootBinding))
        return false;
    DxbcCompileOptions opt = {};
    opt.root_signature = 1;
    opt.root = (const DxbcRootBinding *)s->bindings;
    opt.root_count = s->binding_count;
    opt.sample_count = s->sample_count;
    opt.dual_source = (s->flags & 1u) != 0;
    opt.nonconstant_offsets = (s->flags & 2u) != 0;
    opt.compute_derivatives = (s->flags & 4u) != 0;
    opt.residency = (s->flags & 8u) != 0;
    opt.mesh_derivatives = (s->flags & 16u) != 0;
    opt.inf_nan_widths = s->inf_nan_widths;

    HostArena *a = arena_get();
    if (a)
        a->used = 0;
    MimeAllocator alloc = {arena_alloc, arena_free, a};
    DxbcShaderInfo info = {};
    int failed = dxil_compile(s->dxil, s->dxil_size, &opt, &info, &alloc);
    if (failed || !info.spirv || !info.spirv_words) {
        mime_warn("d3d12: DXIL compilation failed for Vulkan stage %#x, "
                  "%u bytes: %s", s->vk_stage, s->dxil_size,
                  info.error[0] ? info.error : "no SPIR-V output");
        free_shader_info(&info, &alloc);
        if (a)
            a->used = 0;
        return false;
    }
    size_t bytes = info.spirv_words * 4u;
    uint32_t *copy = malloc(bytes);
    if (!copy) {
        free_shader_info(&info, &alloc);
        if (a)
            a->used = 0;
        return false;
    }
    memcpy(copy, info.spirv, bytes);
    *out_spirv = copy;
    *out_words = (uint32_t)info.spirv_words;
    *wmin = info.wave_min;
    *wmax = info.wave_max;
    *wpref = info.wave_preferred;
    free_shader_info(&info, &alloc);
    if (a)
        a->used = 0;
    return true;
}

void mvk_d12pipe_preregister(MvkConnection *c, uint32_t stage_count, const MvkD12HostStage *stages)
{
    MvkD12PipeCache *pc = cache_of(c);
    if (!pc || !stage_count || !stages)
        return;
    pthread_mutex_lock(&pc->stage_lock);
    for (uint32_t i = 0; i < stage_count; i++) {
        const MvkD12HostStage *s = &stages[i];
        if (!s->dxil_size || !s->h0)
            continue;
        if (stage_find_locked(pc, s->h0, s->h1))
            continue;
        StageEntry *e = calloc(1, sizeof(*e));
        if (!e)
            continue;
        e->h0 = s->h0;
        e->h1 = s->h1;
        e->state = ENTRY_PREREG;
        if (!stage_put_locked(pc, e))
            free(e);
    }
    pthread_mutex_unlock(&pc->stage_lock);
}

static bool get_stage(MvkD12PipeCache *pc, const MvkD12HostStage *s, bool cache_spirv, CompiledStage *out)
{
    memset(out, 0, sizeof(*out));
    out->vk_stage = (VkShaderStageFlagBits)s->vk_stage;
    if (s->h0) {
        out->h0 = s->h0;
        out->h1 = s->h1;
    } else {
        stage_key(s, &out->h0, &out->h1);
    }

    if (!cache_spirv) {
        uint32_t *spv = nullptr;
        uint32_t words = 0, wmin = 0, wmax = 0, wpref = 0;
        if (!compile_dxil_raw(s, &spv, &words, &wmin, &wmax, &wpref))
            return false;
        bool wave_ok = true;
        out->required_wave = resolve_wave_size(s, wmin, wmax, wpref, &wave_ok);
        if (!wave_ok) {
            free(spv);
            return false;
        }
        out->spirv = spv;
        out->owned_spirv = spv;
        out->spirv_words = words;
        return true;
    }

    pthread_mutex_lock(&pc->stage_lock);
    StageEntry *e = stage_find_locked(pc, out->h0, out->h1);
    if (e) {
        if (e->state == ENTRY_PREREG && s->dxil_size > 0) {
            e->state = ENTRY_COMPILING;
            pthread_mutex_unlock(&pc->stage_lock);
            goto compile_entry;
        }
        while (e->state == ENTRY_COMPILING || e->state == ENTRY_PREREG)
            pthread_cond_wait(&pc->stage_cond, &pc->stage_lock);
        bool ok = e->state == ENTRY_READY && e->spirv != nullptr;
        uint32_t wmin = e->wave_min, wmax = e->wave_max, wpref = e->wave_preferred;
        out->spirv = e->spirv;
        out->spirv_words = e->spirv_words;
        pthread_mutex_unlock(&pc->stage_lock);
        if (!ok)
            return false;
        bool wave_ok = true;
        out->required_wave = resolve_wave_size(s, wmin, wmax, wpref, &wave_ok);
        if (!wave_ok) {
          mime_warn(
            "d12pipe: unsupported wave size %u..%u", wmin, wmax
          );
        }
        return wave_ok;
    }
    if (!s->dxil_size) {
        pthread_mutex_unlock(&pc->stage_lock);
        mime_warn(
          "d12pipe: stage %#llx missing from host cache",
          (unsigned long long)out->h0
        );
        return false;
    }
    e = calloc(1, sizeof(*e));
    if (e) {
        e->h0 = out->h0;
        e->h1 = out->h1;
        e->state = ENTRY_COMPILING;
    }
    if (!e || !stage_put_locked(pc, e)) {
        free(e);
        pthread_mutex_unlock(&pc->stage_lock);
        return false;
    }
    pthread_mutex_unlock(&pc->stage_lock);

compile_entry:;
    uint32_t *spv = nullptr;
    uint32_t words = 0, wmin = 0, wmax = 0, wpref = 0;
    bool ok = compile_dxil_raw(s, &spv, &words, &wmin, &wmax, &wpref);

    pthread_mutex_lock(&pc->stage_lock);
    if (ok) {
        e->spirv = spv;
        e->spirv_words = words;
        e->wave_min = wmin;
        e->wave_max = wmax;
        e->wave_preferred = wpref;
        e->state = ENTRY_READY;
    } else {
        e->state = ENTRY_FAILED;
    }
    pthread_cond_broadcast(&pc->stage_cond);
    pthread_mutex_unlock(&pc->stage_lock);

    if (!ok)
        return false;
    host_spirv_cache_append(pc, out->h0, out->h1, spv, words, wmin, wmax, wpref);
    bool wave_ok = true;
    out->spirv = spv;
    out->spirv_words = words;
    out->required_wave = resolve_wave_size(s, wmin, wmax, wpref, &wave_ok);
    return wave_ok;
}

/* ------------------------------------------------------------------ GPL cache */

static GplEntry *gpl_find_locked(MvkD12PipeCache *pc, uint64_t h0, uint64_t h1, uint32_t kind, VkPipelineLayout layout)
{
    if (!pc->gpl_cap)
        return nullptr;
    size_t mask = pc->gpl_cap - 1;
    for (size_t i = (size_t)h0 & mask; pc->gpls[i]; i = (i + 1) & mask) {
        GplEntry *e = pc->gpls[i];
        if (e->h0 == h0 && e->h1 == h1 && e->kind == kind && e->layout == layout && e->state != 0)
            return e;
    }
    return nullptr;
}

static bool gpl_put_locked(MvkD12PipeCache *pc, GplEntry *e)
{
    if ((pc->gpl_count + 1) * 2 > pc->gpl_cap) {
        size_t ncap = pc->gpl_cap ? pc->gpl_cap * 2 : 2048;
        GplEntry **ntab = calloc(ncap, sizeof(*ntab));
        if (!ntab)
            return false;
        size_t mask = ncap - 1;
        size_t kept = 0;
        for (size_t i = 0; i < pc->gpl_cap; i++) {
            GplEntry *old = pc->gpls[i];
            if (!old)
                continue;
            if (old->state == 0) {
                free(old);
                continue;
            }
            size_t j = (size_t)old->h0 & mask;
            while (ntab[j])
                j = (j + 1) & mask;
            ntab[j] = old;
            kept++;
        }
        free(pc->gpls);
        pc->gpls = ntab;
        pc->gpl_cap = ncap;
        pc->gpl_count = kept;
    }
    size_t mask = pc->gpl_cap - 1;
    size_t i = (size_t)e->h0 & mask;
    while (pc->gpls[i])
        i = (i + 1) & mask;
    pc->gpls[i] = e;
    pc->gpl_count++;
    return true;
}

static VkPipeline gpl_get_or_create(MvkConnection *c, MvkD12PipeCache *pc, VkDevice device, VkPipelineCache cache,
                                    uint32_t kind, VkPipelineLayout layout, uint64_t h0, uint64_t h1,
                                    const VkGraphicsPipelineCreateInfo *ci)
{
    if (!h0)
        h0 = 1;
    pthread_mutex_lock(&pc->gpl_lock);
    GplEntry *e = gpl_find_locked(pc, h0, h1, kind, layout);
    if (e) {
        while (e->state == ENTRY_COMPILING)
            pthread_cond_wait(&pc->gpl_cond, &pc->gpl_lock);
        VkPipeline lib = e->state == ENTRY_READY ? e->lib : VK_NULL_HANDLE;
        pthread_mutex_unlock(&pc->gpl_lock);
        return lib;
    }
    e = calloc(1, sizeof(*e));
    if (e) {
        e->h0 = h0;
        e->h1 = h1;
        e->kind = kind;
        e->layout = layout;
        e->state = ENTRY_COMPILING;
    }
    if (!e || !gpl_put_locked(pc, e)) {
        free(e);
        pthread_mutex_unlock(&pc->gpl_lock);
        return VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&pc->gpl_lock);

    VkPipeline lib = VK_NULL_HANDLE;
    VkResult r = c->fn.vkCreateGraphicsPipelines(device, cache, 1, ci, nullptr, &lib);
    if (r != VK_SUCCESS)
        lib = VK_NULL_HANDLE;

    pthread_mutex_lock(&pc->gpl_lock);
    e->lib = lib;
    e->state = lib ? ENTRY_READY : ENTRY_FAILED;
    pthread_cond_broadcast(&pc->gpl_cond);
    pthread_mutex_unlock(&pc->gpl_lock);
    return lib;
}

static uint32_t filter_dynamic(const VkPipelineDynamicStateCreateInfo *src, uint32_t kind, VkDynamicState *dst,
                               uint32_t max_dst)
{
    if (!src || !src->dynamicStateCount || !src->pDynamicStates)
        return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < src->dynamicStateCount && n < max_dst; i++) {
        VkDynamicState ds = src->pDynamicStates[i];
        bool keep = false;
        if (kind == GPL_VI) {
            keep = ds == VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY || ds == VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE ||
                   ds == VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE || ds == VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
        } else if (kind == GPL_PRERAST) {
            keep = ds == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT || ds == VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT ||
                   ds == VK_DYNAMIC_STATE_DEPTH_BIAS || ds == VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE ||
                   ds == VK_DYNAMIC_STATE_CULL_MODE || ds == VK_DYNAMIC_STATE_FRONT_FACE ||
                   ds == VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE ||
                   ds == VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT ||
                   ds == VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
        } else if (kind == GPL_FS) {
            keep = ds == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE || ds == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE ||
                   ds == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP || ds == VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE ||
                   ds == VK_DYNAMIC_STATE_DEPTH_BOUNDS || ds == VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE ||
                   ds == VK_DYNAMIC_STATE_STENCIL_OP || ds == VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK ||
                   ds == VK_DYNAMIC_STATE_STENCIL_WRITE_MASK || ds == VK_DYNAMIC_STATE_STENCIL_REFERENCE ||
                   ds == VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
        } else if (kind == GPL_FRAGOUT) {
            keep = ds == VK_DYNAMIC_STATE_BLEND_CONSTANTS;
        }
        if (keep)
            dst[n++] = ds;
    }
    return n;
}

static const void *find_pnext(const void *pnext, VkStructureType stype)
{
    for (const VkBaseInStructure *s = pnext; s; s = s->pNext)
        if (s->sType == stype)
            return s;
    return nullptr;
}

static void fill_stage_ci(const CompiledStage *cs, VkShaderModuleCreateInfo *sm,
                          VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *wave,
                          VkPipelineShaderStageCreateInfo *out)
{
    memset(sm, 0, sizeof(*sm));
    sm->sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm->codeSize = (size_t)cs->spirv_words * 4u;
    sm->pCode = cs->spirv;
    memset(out, 0, sizeof(*out));
    out->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    out->pNext = sm;
    if (cs->required_wave) {
        memset(wave, 0, sizeof(*wave));
        wave->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
        wave->pNext = sm;
        wave->requiredSubgroupSize = cs->required_wave;
        out->pNext = wave;
    }
    out->stage = cs->vk_stage;
    out->pName = "main";
}

static void hash_multisample(uint64_t *h0, uint64_t *h1, const VkPipelineMultisampleStateCreateInfo *ms)
{
    if (!ms) {
        hash_u32(h0, h1, 0);
        return;
    }
    hash_u32(h0, h1, 1);
    hash_u32(h0, h1, (uint32_t)ms->rasterizationSamples);
    hash_u32(h0, h1, (uint32_t)ms->sampleShadingEnable);
    hash_mix(h0, h1, &ms->minSampleShading, sizeof(ms->minSampleShading));
    hash_u32(h0, h1, (uint32_t)ms->alphaToCoverageEnable);
    hash_u32(h0, h1, (uint32_t)ms->alphaToOneEnable);
    if (ms->pSampleMask) {
        hash_u32(h0, h1, 1);
        hash_u32(h0, h1, ms->pSampleMask[0]);
    } else {
        hash_u32(h0, h1, 0);
    }
}

static VkResult try_gpl_graphics(MvkConnection *c, MvkD12PipeCache *pc, VkDevice device, VkPipelineCache cache,
                                 const VkGraphicsPipelineCreateInfo *info, const CompiledStage *vs,
                                 const CompiledStage *ps, VkPipeline *out)
{
    const VkPipelineRenderingCreateInfo *rend =
        find_pnext(info->pNext, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    if (!rend || info->renderPass != VK_NULL_HANDLE || !info->pVertexInputState || !info->pInputAssemblyState ||
        info->pTessellationState || !info->pRasterizationState || !vs)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (info->pRasterizationState->rasterizerDiscardEnable)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    /* The library key and the deferred pipeline copy only cover one sample-mask word. */
    if (info->pMultisampleState && info->pMultisampleState->rasterizationSamples > VK_SAMPLE_COUNT_32_BIT)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (find_pnext(info->pRasterizationState->pNext,
                   VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT))
        return VK_ERROR_FEATURE_NOT_PRESENT;

    VkPipelineCreateFlags base_flags =
        (info->flags & ~VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT) | VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;

    /* 1. Vertex input interface library */
    VkDynamicState vi_dyns[8];
    uint32_t vi_dyn_n = filter_dynamic(info->pDynamicState, GPL_VI, vi_dyns, 8);
    VkPipelineDynamicStateCreateInfo vi_dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                               vi_dyn_n, vi_dyns};
    uint64_t vh0 = 0x1010101010101011ull, vh1 = 0x2020202020202023ull;
    hash_u32(&vh0, &vh1, (uint32_t)base_flags);
    hash_u32(&vh0, &vh1, info->pVertexInputState->vertexBindingDescriptionCount);
    if (info->pVertexInputState->vertexBindingDescriptionCount)
        hash_mix(&vh0, &vh1, info->pVertexInputState->pVertexBindingDescriptions,
                 info->pVertexInputState->vertexBindingDescriptionCount * sizeof(VkVertexInputBindingDescription));
    hash_u32(&vh0, &vh1, info->pVertexInputState->vertexAttributeDescriptionCount);
    if (info->pVertexInputState->vertexAttributeDescriptionCount)
        hash_mix(&vh0, &vh1, info->pVertexInputState->pVertexAttributeDescriptions,
                 info->pVertexInputState->vertexAttributeDescriptionCount * sizeof(VkVertexInputAttributeDescription));
    const VkPipelineVertexInputDivisorStateCreateInfoKHR *div =
        find_pnext(info->pVertexInputState->pNext, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR);
    if (div && div->vertexBindingDivisorCount) {
        hash_u32(&vh0, &vh1, div->vertexBindingDivisorCount);
        hash_mix(&vh0, &vh1, div->pVertexBindingDivisors,
                 div->vertexBindingDivisorCount * sizeof(VkVertexInputBindingDivisorDescriptionKHR));
    }
    hash_u32(&vh0, &vh1, (uint32_t)info->pInputAssemblyState->topology);
    hash_u32(&vh0, &vh1, (uint32_t)info->pInputAssemblyState->primitiveRestartEnable);
    hash_mix(&vh0, &vh1, vi_dyns, vi_dyn_n * sizeof(VkDynamicState));

    VkGraphicsPipelineLibraryCreateInfoEXT vi_gpl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                     nullptr,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT};
    VkGraphicsPipelineCreateInfo vi_ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &vi_gpl, base_flags};
    vi_ci.pVertexInputState = info->pVertexInputState;
    vi_ci.pInputAssemblyState = info->pInputAssemblyState;
    vi_ci.pDynamicState = vi_dyn_n ? &vi_dyn : nullptr;
    VkPipeline vi_lib = gpl_get_or_create(c, pc, device, cache, GPL_VI, VK_NULL_HANDLE, vh0, vh1, &vi_ci);
    if (!vi_lib)
        return VK_ERROR_INITIALIZATION_FAILED;

    /* 2. Pre-rasterization shaders library (VS + rasterizer + viewport) */
    VkDynamicState pr_dyns[12];
    uint32_t pr_dyn_n = filter_dynamic(info->pDynamicState, GPL_PRERAST, pr_dyns, 12);
    VkPipelineDynamicStateCreateInfo pr_dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                               pr_dyn_n, pr_dyns};
    bool has_dyn_cull = false, has_dyn_front = false, has_dyn_discard = false, has_dyn_bias = false;
    for (uint32_t i = 0; i < pr_dyn_n; i++) {
        has_dyn_cull |= pr_dyns[i] == VK_DYNAMIC_STATE_CULL_MODE;
        has_dyn_front |= pr_dyns[i] == VK_DYNAMIC_STATE_FRONT_FACE;
        has_dyn_discard |= pr_dyns[i] == VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
        has_dyn_bias |= pr_dyns[i] == VK_DYNAMIC_STATE_DEPTH_BIAS;
    }
    const VkPipelineRasterizationStateCreateInfo *rs = info->pRasterizationState;
    uint64_t ph0 = 0x3030303030303035ull, ph1 = 0x4040404040404047ull;
    hash_u32(&ph0, &ph1, (uint32_t)base_flags);
    hash_u64(&ph0, &ph1, (uint64_t)(uintptr_t)info->layout);
    hash_u64(&ph0, &ph1, vs->h0);
    hash_u64(&ph0, &ph1, vs->h1);
    hash_u32(&ph0, &ph1, vs->required_wave);
    hash_u32(&ph0, &ph1, (uint32_t)rs->depthClampEnable);
    hash_u32(&ph0, &ph1, has_dyn_discard ? 0u : (uint32_t)rs->rasterizerDiscardEnable);
    hash_u32(&ph0, &ph1, (uint32_t)rs->polygonMode);
    hash_u32(&ph0, &ph1, has_dyn_cull ? 0u : (uint32_t)rs->cullMode);
    hash_u32(&ph0, &ph1, has_dyn_front ? 0u : (uint32_t)rs->frontFace);
    if (!has_dyn_bias) {
        hash_u32(&ph0, &ph1, (uint32_t)rs->depthBiasEnable);
        hash_mix(&ph0, &ph1, &rs->depthBiasConstantFactor, sizeof(float) * 3);
    }
    hash_mix(&ph0, &ph1, &rs->lineWidth, sizeof(float));
    const VkPipelineRasterizationDepthClipStateCreateInfoEXT *clip =
        find_pnext(rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
    hash_u32(&ph0, &ph1, clip ? (clip->depthClipEnable ? 2u : 1u) : 0u);
    const VkPipelineRasterizationConservativeStateCreateInfoEXT *cons =
        find_pnext(rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT);
    hash_u32(&ph0, &ph1, cons ? (uint32_t)cons->conservativeRasterizationMode + 1u : 0u);
    const VkPipelineRasterizationLineStateCreateInfoEXT *line =
        find_pnext(rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT);
    if (line) {
        hash_u32(&ph0, &ph1, (uint32_t)line->lineRasterizationMode + 1u);
        hash_u32(&ph0, &ph1, (uint32_t)line->stippledLineEnable);
        hash_u32(&ph0, &ph1, line->lineStippleFactor);
        hash_u32(&ph0, &ph1, line->lineStipplePattern);
    } else {
        hash_u32(&ph0, &ph1, 0u);
    }
    hash_u32(&ph0, &ph1, rend->viewMask);
    hash_mix(&ph0, &ph1, pr_dyns, pr_dyn_n * sizeof(VkDynamicState));

    VkShaderModuleCreateInfo vs_sm;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo vs_wave;
    VkPipelineShaderStageCreateInfo vs_stage;
    fill_stage_ci(vs, &vs_sm, &vs_wave, &vs_stage);
    VkPipelineRenderingCreateInfo pr_rend = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, rend->viewMask};
    VkGraphicsPipelineLibraryCreateInfoEXT pr_gpl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                     &pr_rend,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT};
    VkGraphicsPipelineCreateInfo pr_ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr_gpl, base_flags};
    pr_ci.stageCount = 1;
    pr_ci.pStages = &vs_stage;
    pr_ci.pViewportState = info->pViewportState;
    pr_ci.pRasterizationState = rs;
    pr_ci.pDynamicState = pr_dyn_n ? &pr_dyn : nullptr;
    pr_ci.layout = info->layout;
    VkPipeline pr_lib = gpl_get_or_create(c, pc, device, cache, GPL_PRERAST, info->layout, ph0, ph1, &pr_ci);
    if (!pr_lib)
        return VK_ERROR_INITIALIZATION_FAILED;

    /* 3. Fragment shader library (PS or depth-only + depth/stencil + multisample) */
    VkDynamicState fs_dyns[16];
    uint32_t fs_dyn_n = filter_dynamic(info->pDynamicState, GPL_FS, fs_dyns, 16);
    VkPipelineDynamicStateCreateInfo fs_dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                               fs_dyn_n, fs_dyns};
    bool has_dyn_dtest = false, has_dyn_dwrite = false, has_dyn_dcmp = false, has_dyn_dbounds_en = false;
    bool has_dyn_stest = false, has_dyn_sop = false, has_dyn_scmp = false, has_dyn_swrite = false;
    for (uint32_t i = 0; i < fs_dyn_n; i++) {
        has_dyn_dtest |= fs_dyns[i] == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE;
        has_dyn_dwrite |= fs_dyns[i] == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE;
        has_dyn_dcmp |= fs_dyns[i] == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
        has_dyn_dbounds_en |= fs_dyns[i] == VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE;
        has_dyn_stest |= fs_dyns[i] == VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE;
        has_dyn_sop |= fs_dyns[i] == VK_DYNAMIC_STATE_STENCIL_OP;
        has_dyn_scmp |= fs_dyns[i] == VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
        has_dyn_swrite |= fs_dyns[i] == VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
    }
    uint64_t fh0 = 0x5050505050505059ull, fh1 = 0x606060606060606bull;
    hash_u32(&fh0, &fh1, (uint32_t)base_flags);
    hash_u64(&fh0, &fh1, (uint64_t)(uintptr_t)info->layout);
    if (ps) {
        hash_u32(&fh0, &fh1, 1);
        hash_u64(&fh0, &fh1, ps->h0);
        hash_u64(&fh0, &fh1, ps->h1);
        hash_u32(&fh0, &fh1, ps->required_wave);
    } else {
        hash_u32(&fh0, &fh1, 0);
    }
    hash_multisample(&fh0, &fh1, info->pMultisampleState);
    if (info->pDepthStencilState) {
        const VkPipelineDepthStencilStateCreateInfo *ds = info->pDepthStencilState;
        hash_u32(&fh0, &fh1, 1);
        hash_u32(&fh0, &fh1, has_dyn_dtest ? 0u : (uint32_t)ds->depthTestEnable);
        hash_u32(&fh0, &fh1, has_dyn_dwrite ? 0u : (uint32_t)ds->depthWriteEnable);
        hash_u32(&fh0, &fh1, has_dyn_dcmp ? 0u : (uint32_t)ds->depthCompareOp);
        hash_u32(&fh0, &fh1, has_dyn_dbounds_en ? 0u : (uint32_t)ds->depthBoundsTestEnable);
        hash_u32(&fh0, &fh1, has_dyn_stest ? 0u : (uint32_t)ds->stencilTestEnable);
        if (!has_dyn_sop) {
            uint32_t ops[8] = {ds->front.failOp, ds->front.passOp, ds->front.depthFailOp, ds->front.compareOp,
                               ds->back.failOp,  ds->back.passOp,  ds->back.depthFailOp,  ds->back.compareOp};
            hash_mix(&fh0, &fh1, ops, sizeof(ops));
        }
        if (!has_dyn_scmp) {
            hash_u32(&fh0, &fh1, ds->front.compareMask);
            hash_u32(&fh0, &fh1, ds->back.compareMask);
        }
        if (!has_dyn_swrite) {
            hash_u32(&fh0, &fh1, ds->front.writeMask);
            hash_u32(&fh0, &fh1, ds->back.writeMask);
        }
    } else {
        hash_u32(&fh0, &fh1, 0);
    }
    hash_u32(&fh0, &fh1, rend->viewMask);
    hash_u32(&fh0, &fh1, (uint32_t)rend->depthAttachmentFormat);
    hash_u32(&fh0, &fh1, (uint32_t)rend->stencilAttachmentFormat);
    hash_mix(&fh0, &fh1, fs_dyns, fs_dyn_n * sizeof(VkDynamicState));

    VkShaderModuleCreateInfo ps_sm;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo ps_wave;
    VkPipelineShaderStageCreateInfo ps_stage;
    if (ps)
        fill_stage_ci(ps, &ps_sm, &ps_wave, &ps_stage);
    VkPipelineRenderingCreateInfo fs_rend = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, rend->viewMask,
                                             0, nullptr, rend->depthAttachmentFormat, rend->stencilAttachmentFormat};
    VkGraphicsPipelineLibraryCreateInfoEXT fs_gpl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                     &fs_rend, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT};
    VkGraphicsPipelineCreateInfo fs_ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &fs_gpl, base_flags};
    fs_ci.stageCount = ps ? 1 : 0;
    fs_ci.pStages = ps ? &ps_stage : nullptr;
    fs_ci.pMultisampleState = info->pMultisampleState;
    fs_ci.pDepthStencilState = info->pDepthStencilState;
    fs_ci.pDynamicState = fs_dyn_n ? &fs_dyn : nullptr;
    fs_ci.layout = info->layout;
    VkPipeline fs_lib = gpl_get_or_create(c, pc, device, cache, GPL_FS, info->layout, fh0, fh1, &fs_ci);
    if (!fs_lib)
        return VK_ERROR_INITIALIZATION_FAILED;

    /* 4. Fragment output interface library (blend + multisample + rendering formats) */
    VkDynamicState fo_dyns[4];
    uint32_t fo_dyn_n = filter_dynamic(info->pDynamicState, GPL_FRAGOUT, fo_dyns, 4);
    VkPipelineDynamicStateCreateInfo fo_dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                               fo_dyn_n, fo_dyns};
    uint64_t oh0 = 0x707070707070707dull, oh1 = 0x808080808080808full;
    hash_u32(&oh0, &oh1, (uint32_t)base_flags);
    hash_multisample(&oh0, &oh1, info->pMultisampleState);
    if (info->pColorBlendState) {
        const VkPipelineColorBlendStateCreateInfo *cb = info->pColorBlendState;
        hash_u32(&oh0, &oh1, 1);
        hash_u32(&oh0, &oh1, (uint32_t)cb->logicOpEnable);
        hash_u32(&oh0, &oh1, (uint32_t)cb->logicOp);
        hash_u32(&oh0, &oh1, cb->attachmentCount);
        if (cb->attachmentCount && cb->pAttachments)
            hash_mix(&oh0, &oh1, cb->pAttachments, cb->attachmentCount * sizeof(VkPipelineColorBlendAttachmentState));
    } else {
        hash_u32(&oh0, &oh1, 0);
    }
    hash_u32(&oh0, &oh1, rend->viewMask);
    hash_u32(&oh0, &oh1, rend->colorAttachmentCount);
    if (rend->colorAttachmentCount && rend->pColorAttachmentFormats)
        hash_mix(&oh0, &oh1, rend->pColorAttachmentFormats, rend->colorAttachmentCount * sizeof(VkFormat));
    hash_u32(&oh0, &oh1, (uint32_t)rend->depthAttachmentFormat);
    hash_u32(&oh0, &oh1, (uint32_t)rend->stencilAttachmentFormat);
    hash_mix(&oh0, &oh1, fo_dyns, fo_dyn_n * sizeof(VkDynamicState));

    VkPipelineRenderingCreateInfo fo_rend = *rend;
    fo_rend.pNext = nullptr;
    VkGraphicsPipelineLibraryCreateInfoEXT fo_gpl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                     &fo_rend,
                                                     VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT};
    VkGraphicsPipelineCreateInfo fo_ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &fo_gpl, base_flags};
    fo_ci.pMultisampleState = info->pMultisampleState;
    fo_ci.pColorBlendState = info->pColorBlendState;
    fo_ci.pDynamicState = fo_dyn_n ? &fo_dyn : nullptr;
    VkPipeline fo_lib = gpl_get_or_create(c, pc, device, cache, GPL_FRAGOUT, VK_NULL_HANDLE, oh0, oh1, &fo_ci);
    if (!fo_lib)
        return VK_ERROR_INITIALIZATION_FAILED;

    /* 5. Fast-link the 4 cached libraries (no LTO -> ~2 microseconds!) */
    VkPipeline libs[4] = {vi_lib, pr_lib, fs_lib, fo_lib};
    VkPipelineLibraryCreateInfoKHR link = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, nullptr, 4, libs};
    VkGraphicsPipelineCreateInfo final_ci = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        &link,
        info->flags & ~(VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT),
    };
    final_ci.layout = info->layout;
    return c->fn.vkCreateGraphicsPipelines(device, cache, 1, &final_ci, nullptr, out);
}

static void hot_flag_set_locked(MvkD12PipeCache *pc, uint64_t id, uint8_t value)
{
    uint64_t ci = id >> HOT_CHUNK_BITS;
    if (!id || ci >= HOT_MAX_CHUNKS)
        return;
    uint8_t *chunk = pc->hot_chunks[ci];
    if (!chunk) {
        if (!value)
            return;
        chunk = calloc(HOT_CHUNK_IDS, 1);
        if (!chunk)
            return;
        __atomic_store_n(&pc->hot_chunks[ci], chunk, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&chunk[id & (HOT_CHUNK_IDS - 1)], value, __ATOMIC_RELEASE);
}

static bool hot_flag_get(MvkD12PipeCache *pc, uint64_t id)
{
    uint64_t ci = id >> HOT_CHUNK_BITS;
    if (!id || ci >= HOT_MAX_CHUNKS)
        return false;
    uint8_t *chunk = __atomic_load_n(&pc->hot_chunks[ci], __ATOMIC_ACQUIRE);
    return chunk && __atomic_load_n(&chunk[id & (HOT_CHUNK_IDS - 1)], __ATOMIC_ACQUIRE) != 0;
}

static size_t hot_hash(uint64_t id)
{
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdull;
    id ^= id >> 33;
    return (size_t)id;
}

static HotGfxEntry *hot_find_locked(MvkD12PipeCache *pc, uint64_t id)
{
    if (!pc->hot_cap || !id)
        return nullptr;
    size_t mask = pc->hot_cap - 1;
    for (size_t i = hot_hash(id) & mask; pc->hot_tab[i]; i = (i + 1) & mask)
        if (pc->hot_tab[i]->pipeline_id == id)
            return pc->hot_tab[i];
    return nullptr;
}

static bool hot_put_locked(MvkD12PipeCache *pc, HotGfxEntry *e)
{
    if ((pc->hot_count + 1) * 2 > pc->hot_cap) {
        size_t ncap = pc->hot_cap ? pc->hot_cap * 2 : 1024;
        HotGfxEntry **ntab = calloc(ncap, sizeof(*ntab));
        if (!ntab)
            return false;
        size_t mask = ncap - 1;
        for (size_t i = 0; i < pc->hot_cap; i++) {
            HotGfxEntry *old = pc->hot_tab[i];
            if (!old)
                continue;
            if (old->state == HOT_CANCELLED && !old->busy && !old->queued) {
                free(old);
                continue;
            }
            size_t j = hot_hash(old->pipeline_id) & mask;
            while (ntab[j])
                j = (j + 1) & mask;
            ntab[j] = old;
        }
        free(pc->hot_tab);
        pc->hot_tab = ntab;
        pc->hot_cap = ncap;
        pc->hot_count = 0;
        for (size_t i = 0; i < ncap; i++)
            if (ntab[i])
                pc->hot_count++;
    }
    size_t mask = pc->hot_cap - 1;
    size_t j = hot_hash(e->pipeline_id) & mask;
    while (pc->hot_tab[j]) {
        if (pc->hot_tab[j]->pipeline_id == e->pipeline_id) {
            HotGfxEntry *old = pc->hot_tab[j];
            if (old->state == HOT_IDLE)
                __atomic_sub_fetch(&pc->hot_idle, 1, __ATOMIC_RELAXED);
            old->state = HOT_CANCELLED;
            if (!old->busy && !old->queued) {
                free(old);
                pc->hot_tab[j] = e;
                return true;
            }
            /* Keep old entry addressable until LTO worker finishes/drains it. */
            return false;
        }
        j = (j + 1) & mask;
    }
    pc->hot_tab[j] = e;
    pc->hot_count++;
    return true;
}

static void retire_pipeline_locked(MvkD12PipeCache *pc, VkPipeline pipe)
{
    if (!pipe)
        return;
    if (pc->retired_count == pc->retired_cap) {
        size_t ncap = pc->retired_cap ? pc->retired_cap * 2 : 256;
        VkPipeline *p = realloc(pc->retired, ncap * sizeof(*p));
        if (!p)
            return;
        pc->retired = p;
        pc->retired_cap = ncap;
    }
    pc->retired[pc->retired_count++] = pipe;
}

static VkPipeline compile_hot_monolithic(MvkConnection *c, const HotGfxEntry *e)
{
    VkShaderModuleCreateInfo sms[2];
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo waves[2];
    VkPipelineShaderStageCreateInfo stages[2];
    uint32_t stage_count = 0;

    CompiledStage vs = {
        .spirv = e->vs_spirv, .spirv_words = e->vs_words, .vk_stage = VK_SHADER_STAGE_VERTEX_BIT,
        .required_wave = e->vs_wave,
    };
    fill_stage_ci(&vs, &sms[stage_count], &waves[stage_count], &stages[stage_count]);
    stage_count++;
    if (e->ps_spirv && e->ps_words) {
        CompiledStage ps = {
            .spirv = e->ps_spirv, .spirv_words = e->ps_words, .vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .required_wave = e->ps_wave,
        };
        fill_stage_ci(&ps, &sms[stage_count], &waves[stage_count], &stages[stage_count]);
        stage_count++;
    }

    VkPipelineVertexInputDivisorStateCreateInfoKHR div_ci = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR, nullptr, e->divisor_count, e->divisors};
    VkPipelineVertexInputStateCreateInfo vi = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        e->divisor_count ? &div_ci : nullptr,
        0,
        e->binding_count,
        e->binding_count ? e->bindings : nullptr,
        e->attr_count,
        e->attr_count ? e->attrs : nullptr,
    };

    VkPipelineRasterizationStateCreateInfo rs = e->rs;
    VkPipelineRasterizationDepthClipStateCreateInfoEXT dc = e->depth_clip;
    VkPipelineRasterizationConservativeStateCreateInfoEXT cons = e->conservative;
    VkPipelineRasterizationLineStateCreateInfoEXT ls = e->line_state;
    const void *rs_next = nullptr;
    if (e->has_line_state) {
        ls.pNext = rs_next;
        rs_next = &ls;
    }
    if (e->has_conservative) {
        cons.pNext = rs_next;
        rs_next = &cons;
    }
    if (e->has_depth_clip) {
        dc.pNext = rs_next;
        rs_next = &dc;
    }
    rs.pNext = rs_next;

    VkPipelineMultisampleStateCreateInfo ms = e->ms;
    VkSampleMask sm = e->sample_mask;
    ms.pNext = nullptr;
    ms.pSampleMask = e->has_sample_mask ? &sm : nullptr;

    VkPipelineColorBlendStateCreateInfo cb = e->cb;
    cb.pNext = nullptr;
    cb.pAttachments = cb.attachmentCount ? e->cb_att : nullptr;

    VkPipelineRenderingCreateInfo rend = e->rend;
    rend.pNext = nullptr;
    rend.pColorAttachmentFormats = rend.colorAttachmentCount ? e->color_fmts : nullptr;
    VkPipelineFragmentShadingRateStateCreateInfoKHR fsr = e->fsr;
    fsr.pNext = nullptr;

    VkPipelineDynamicStateCreateInfo dyn = {
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, e->dyn_count,
        e->dyn_count ? e->dyn : nullptr,
    };

    const void *ci_next = nullptr;
    if (e->has_fsr) {
        fsr.pNext = ci_next;
        ci_next = &fsr;
    }
    if (e->has_rend) {
        rend.pNext = ci_next;
        ci_next = &rend;
    }

    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = ci_next;
    ci.flags = e->flags & ~(VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT);
    ci.stageCount = stage_count;
    ci.pStages = stages;
    ci.pVertexInputState = e->has_vi ? &vi : nullptr;
    ci.pInputAssemblyState = e->has_ia ? &e->ia : nullptr;
    ci.pViewportState = e->has_vp ? &e->vp : nullptr;
    ci.pRasterizationState = e->has_rs ? &rs : nullptr;
    ci.pMultisampleState = e->has_ms ? &ms : nullptr;
    ci.pDepthStencilState = e->has_ds ? &e->ds : nullptr;
    ci.pColorBlendState = e->has_cb ? &cb : nullptr;
    ci.pDynamicState = e->dyn_count ? &dyn : nullptr;
    ci.layout = e->layout;

    VkPipeline mono = VK_NULL_HANDLE;
    if (c->fn.vkCreateGraphicsPipelines(c->device, e->cache, 1, &ci, nullptr, &mono) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return mono;
}

static void *lto_worker_main(void *arg)
{
    MvkD12PipeCache *pc = arg;
    MvkConnection *c = pc->conn;
    mime_set_thread_name("mime-lto");
#ifndef __APPLE__
    setpriority(PRIO_PROCESS, 0, 10);
#endif
    for (;;) {
        pthread_mutex_lock(&pc->hot_lock);
        while (!pc->stopping && !pc->lto_head)
            pthread_cond_wait(&pc->hot_work_cond, &pc->hot_lock);
        if (pc->stopping) {
            pthread_mutex_unlock(&pc->hot_lock);
            break;
        }
        HotGfxEntry *e = pc->lto_head;
        pc->lto_head = e->qnext;
        if (!pc->lto_head)
            pc->lto_tail = nullptr;
        e->qnext = nullptr;
        e->queued = false;
        if (e->state != HOT_QUEUED) {
            pthread_mutex_unlock(&pc->hot_lock);
            continue;
        }
        e->state = HOT_COMPILING;
        e->busy = true;
        pthread_mutex_unlock(&pc->hot_lock);

        VkPipeline mono = compile_hot_monolithic(c, e);

        pthread_mutex_lock(&pc->hot_lock);
        bool ok = (e->state == HOT_COMPILING) && !pc->stopping && mono != VK_NULL_HANDLE;
        if (ok && mvk_cas_handle(c, e->pipeline_id, (uint64_t)e->gpl_pipe, (uint64_t)mono)) {
            mvk_forget(c, (uint64_t)e->gpl_pipe);
            mvk_track(c, (uint64_t)mono, MVK_KIND_VkPipeline);
            retire_pipeline_locked(pc, e->gpl_pipe);
        } else if (mono) {
            c->fn.vkDestroyPipeline(c->device, mono, nullptr);
        }
        e->busy = false;
        if (e->state == HOT_COMPILING)
            e->state = HOT_DONE;
        pthread_cond_broadcast(&pc->hot_done_cond);
        pthread_mutex_unlock(&pc->hot_lock);
    }
    return nullptr;
}

static void register_hot_gpl(MvkD12PipeCache *pc, VkPipelineCache cache, const VkGraphicsPipelineCreateInfo *info,
                             const CompiledStage *vs, const CompiledStage *ps, uint64_t pipeline_id,
                             VkPipeline gpl_pipe)
{
    if (!pipeline_id || !gpl_pipe || !vs || !vs->spirv)
        return;
    if (info->pVertexInputState) {
        const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
        if (vi->vertexBindingDescriptionCount > 32 || vi->vertexAttributeDescriptionCount > 32)
            return;
        for (const VkBaseInStructure *s = vi->pNext; s; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR &&
                ((const VkPipelineVertexInputDivisorStateCreateInfoKHR *)s)->vertexBindingDivisorCount > 32)
                return;
    }
    if (info->pColorBlendState && info->pColorBlendState->attachmentCount > 8)
        return;
    const VkPipelineRenderingCreateInfo *rend = nullptr;
    const VkPipelineFragmentShadingRateStateCreateInfoKHR *fsr = nullptr;
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO)
            rend = (const VkPipelineRenderingCreateInfo *)s;
        else if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR)
            fsr = (const VkPipelineFragmentShadingRateStateCreateInfoKHR *)s;
    }
    if (rend && rend->colorAttachmentCount > 8)
        return;

    HotGfxEntry *e = calloc(1, sizeof(*e));
    if (!e)
        return;
    e->pipeline_id = pipeline_id;
    e->gpl_pipe = gpl_pipe;
    e->layout = info->layout;
    e->cache = cache;
    e->flags = info->flags;
    e->state = HOT_IDLE;
    e->vs_spirv = vs->spirv;
    e->vs_words = vs->spirv_words;
    e->vs_wave = vs->required_wave;
    if (ps && ps->spirv) {
        e->ps_spirv = ps->spirv;
        e->ps_words = ps->spirv_words;
        e->ps_wave = ps->required_wave;
    }
    if (info->pVertexInputState) {
        const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
        e->has_vi = true;
        e->binding_count = vi->vertexBindingDescriptionCount;
        if (e->binding_count)
            memcpy(e->bindings, vi->pVertexBindingDescriptions, e->binding_count * sizeof(*e->bindings));
        e->attr_count = vi->vertexAttributeDescriptionCount;
        if (e->attr_count)
            memcpy(e->attrs, vi->pVertexAttributeDescriptions, e->attr_count * sizeof(*e->attrs));
        for (const VkBaseInStructure *s = vi->pNext; s; s = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR) {
                const VkPipelineVertexInputDivisorStateCreateInfoKHR *d =
                    (const VkPipelineVertexInputDivisorStateCreateInfoKHR *)s;
                e->divisor_count = d->vertexBindingDivisorCount;
                if (e->divisor_count)
                    memcpy(e->divisors, d->pVertexBindingDivisors, e->divisor_count * sizeof(*e->divisors));
            }
        }
    }
    if (info->pInputAssemblyState) {
        e->has_ia = true;
        e->ia = *info->pInputAssemblyState;
        e->ia.pNext = nullptr;
    }
    if (info->pViewportState) {
        e->has_vp = true;
        e->vp = *info->pViewportState;
        e->vp.pNext = nullptr;
        e->vp.pViewports = nullptr;
        e->vp.pScissors = nullptr;
    }
    if (info->pRasterizationState) {
        e->has_rs = true;
        e->rs = *info->pRasterizationState;
        e->rs.pNext = nullptr;
        for (const VkBaseInStructure *s = info->pRasterizationState->pNext; s; s = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT) {
                e->depth_clip = *(const VkPipelineRasterizationDepthClipStateCreateInfoEXT *)s;
                e->has_depth_clip = true;
            } else if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT) {
                e->conservative = *(const VkPipelineRasterizationConservativeStateCreateInfoEXT *)s;
                e->has_conservative = true;
            } else if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT) {
                e->line_state = *(const VkPipelineRasterizationLineStateCreateInfoEXT *)s;
                e->has_line_state = true;
            }
        }
    }
    if (info->pMultisampleState) {
        e->has_ms = true;
        e->ms = *info->pMultisampleState;
        e->ms.pNext = nullptr;
        if (info->pMultisampleState->pSampleMask) {
            e->sample_mask = *info->pMultisampleState->pSampleMask;
            e->has_sample_mask = true;
        }
        e->ms.pSampleMask = nullptr;
    }
    if (info->pDepthStencilState) {
        e->has_ds = true;
        e->ds = *info->pDepthStencilState;
        e->ds.pNext = nullptr;
    }
    if (info->pColorBlendState) {
        e->has_cb = true;
        e->cb = *info->pColorBlendState;
        e->cb.pNext = nullptr;
        if (e->cb.attachmentCount && info->pColorBlendState->pAttachments)
            memcpy(e->cb_att, info->pColorBlendState->pAttachments, e->cb.attachmentCount * sizeof(*e->cb_att));
        e->cb.pAttachments = nullptr;
    }
    if (rend) {
        e->has_rend = true;
        e->rend = *rend;
        e->rend.pNext = nullptr;
        if (e->rend.colorAttachmentCount && rend->pColorAttachmentFormats)
            memcpy(e->color_fmts, rend->pColorAttachmentFormats, e->rend.colorAttachmentCount * sizeof(*e->color_fmts));
        e->rend.pColorAttachmentFormats = nullptr;
    }
    if (fsr) {
        e->has_fsr = true;
        e->fsr = *fsr;
        e->fsr.pNext = nullptr;
    }
    if (info->pDynamicState && info->pDynamicState->pDynamicStates) {
        for (uint32_t i = 0; i < info->pDynamicState->dynamicStateCount && e->dyn_count < 24; i++)
            e->dyn[e->dyn_count++] = info->pDynamicState->pDynamicStates[i];
    }

    pthread_mutex_lock(&pc->hot_lock);
    if (!pc->stopping && hot_put_locked(pc, e)) {
        hot_flag_set_locked(pc, pipeline_id, 1);
        __atomic_add_fetch(&pc->hot_idle, 1, __ATOMIC_RELEASE);
    } else {
        free(e);
    }
    pthread_mutex_unlock(&pc->hot_lock);
}

void mvk_d12pipe_touch(MvkConnection *c, uint64_t pipeline_id)
{
    MvkD12PipeCache *pc = __atomic_load_n(&c->d12pipe, __ATOMIC_ACQUIRE);
    if (!pc || !pipeline_id || !hot_flag_get(pc, pipeline_id))
        return;
    pthread_mutex_lock(&pc->hot_lock);
    HotGfxEntry *e = hot_find_locked(pc, pipeline_id);
    if (!e || e->state != HOT_IDLE || pc->stopping) {
        hot_flag_set_locked(pc, pipeline_id, 0);
        pthread_mutex_unlock(&pc->hot_lock);
        return;
    }
    if (++e->binds < 4u) {
        pthread_mutex_unlock(&pc->hot_lock);
        return;
    }
    hot_flag_set_locked(pc, pipeline_id, 0);
    if (e && e->state == HOT_IDLE && !pc->stopping) {
        e->state = HOT_QUEUED;
        e->queued = true;
        __atomic_sub_fetch(&pc->hot_idle, 1, __ATOMIC_RELAXED);
        e->qnext = nullptr;
        if (pc->lto_tail)
            pc->lto_tail->qnext = e;
        else
            pc->lto_head = e;
        pc->lto_tail = e;
        if (!pc->lto_thread_count) {
            for (uint32_t i = 0; i < 2; i++) {
                pthread_t thread;
                if (pthread_create(&thread, nullptr, lto_worker_main, pc) == 0)
                    pc->lto_threads[pc->lto_thread_count++] = thread;
            }
        }
        pthread_cond_signal(&pc->hot_work_cond);
    }
    pthread_mutex_unlock(&pc->hot_lock);
}

void mvk_d12pipe_forget_pipeline(MvkConnection *c, uint64_t pipeline_id)
{
    MvkD12PipeCache *pc = __atomic_load_n(&c->d12pipe, __ATOMIC_ACQUIRE);
    if (!pc || !pipeline_id)
        return;
    pthread_mutex_lock(&pc->hot_lock);
    hot_flag_set_locked(pc, pipeline_id, 0);
    HotGfxEntry *e = hot_find_locked(pc, pipeline_id);
    if (e) {
        if (e->state == HOT_IDLE)
            __atomic_sub_fetch(&pc->hot_idle, 1, __ATOMIC_RELAXED);
        e->state = HOT_CANCELLED;
        while (e->busy)
            pthread_cond_wait(&pc->hot_done_cond, &pc->hot_lock);
    }
    pthread_mutex_unlock(&pc->hot_lock);
}

VkResult mvk_d12pipe_graphics(MvkConnection *c, VkDevice device, VkPipelineCache cache,
                              const VkGraphicsPipelineCreateInfo *info, uint32_t stage_count,
                              const MvkD12HostStage *stages, uint64_t pipeline_id, VkPipeline *out)
{
    *out = VK_NULL_HANDLE;
    MvkD12PipeCache *pc = cache_of(c);
    if (!pc || !stage_count || stage_count > 6)
        return VK_ERROR_INITIALIZATION_FAILED;

    CompiledStage compiled[6];
    const CompiledStage *vs = nullptr, *ps = nullptr;
    bool only_vs_ps = true;
    bool all_ok = true;
    for (uint32_t i = 0; i < stage_count; i++) {
        if (!get_stage(pc, &stages[i], true, &compiled[i])) {
            all_ok = false;
            continue;
        }
        if (compiled[i].vk_stage == VK_SHADER_STAGE_VERTEX_BIT)
            vs = &compiled[i];
        else if (compiled[i].vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT)
            ps = &compiled[i];
        else
            only_vs_ps = false;
    }
    if (!all_ok)
        return VK_ERROR_INITIALIZATION_FAILED;

    VkPipelineCache use_cache = pc->vk_cache ? pc->vk_cache : cache;
    if (c->gpl && only_vs_ps && vs) {
        VkResult r = try_gpl_graphics(c, pc, device, use_cache, info, vs, ps, out);
        if (r == VK_SUCCESS && *out) {
            register_hot_gpl(pc, use_cache, info, vs, ps, pipeline_id, *out);
            return VK_SUCCESS;
        }
    }

    /* monolithic fallback for tessellation, geometry, mesh, stream output, or drivers without GPL. */
    VkShaderModuleCreateInfo sms[6];
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo waves[6];
    VkPipelineShaderStageCreateInfo vk_stages[6];
    for (uint32_t i = 0; i < stage_count; i++)
        fill_stage_ci(&compiled[i], &sms[i], &waves[i], &vk_stages[i]);
    VkGraphicsPipelineCreateInfo mono = *info;
    mono.stageCount = stage_count;
    mono.pStages = vk_stages;
    return c->fn.vkCreateGraphicsPipelines(device, use_cache, 1, &mono, nullptr, out);
}

VkResult mvk_d12pipe_compute(MvkConnection *c, VkDevice device, VkPipelineCache cache,
                             const VkComputePipelineCreateInfo *info, const MvkD12HostStage *stage, VkPipeline *out)
{
    *out = VK_NULL_HANDLE;
    MvkD12PipeCache *pc = cache_of(c);
    if (!pc || !stage)
        return VK_ERROR_INITIALIZATION_FAILED;

    CompiledStage cs;
    if (!get_stage(pc, stage, true, &cs))
        return VK_ERROR_INITIALIZATION_FAILED;

    VkShaderModuleCreateInfo sm;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo wave;
    VkComputePipelineCreateInfo ci = *info;
    fill_stage_ci(&cs, &sm, &wave, &ci.stage);
    VkPipelineCache use_cache = pc->vk_cache ? pc->vk_cache : cache;
    VkResult r = c->fn.vkCreateComputePipelines(device, use_cache, 1, &ci, nullptr, out);
    free(cs.owned_spirv);
    return r;
}

void mvk_d12pipe_forget_cache(MvkConnection *c, VkPipelineCache cache)
{
    MvkD12PipeCache *pc = __atomic_load_n(&c->d12pipe, __ATOMIC_ACQUIRE);
    if (!pc || !cache)
        return;
    pthread_mutex_lock(&pc->hot_lock);
    bool compiling;
    do {
        compiling = false;
        for (size_t i = 0; i < pc->hot_cap; i++) {
            HotGfxEntry *e = pc->hot_tab[i];
            if (!e || e->cache != cache)
                continue;
            hot_flag_set_locked(pc, e->pipeline_id, 0);
            if (e->state == HOT_IDLE) {
                __atomic_sub_fetch(&pc->hot_idle, 1, __ATOMIC_RELAXED);
                e->state = HOT_CANCELLED;
            } else if (e->state == HOT_QUEUED) {
                e->state = HOT_CANCELLED;
            } else if (e->busy) {
                e->state = HOT_CANCELLED;
                compiling = true;
            }
        }
        if (compiling)
            pthread_cond_wait(&pc->hot_done_cond, &pc->hot_lock);
    } while (compiling);
    pthread_mutex_unlock(&pc->hot_lock);
}

void mvk_d12pipe_forget_layout(MvkConnection *c, VkPipelineLayout layout)
{
    MvkD12PipeCache *pc = __atomic_load_n(&c->d12pipe, __ATOMIC_ACQUIRE);
    if (!pc || !layout || !c->device)
        return;
    pthread_mutex_lock(&pc->hot_lock);
    bool compiling;
    do {
        compiling = false;
        for (size_t i = 0; i < pc->hot_cap; i++) {
            HotGfxEntry *e = pc->hot_tab[i];
            if (!e || e->layout != layout)
                continue;
            hot_flag_set_locked(pc, e->pipeline_id, 0);
            if (e->state == HOT_IDLE) {
                __atomic_sub_fetch(&pc->hot_idle, 1, __ATOMIC_RELAXED);
                e->state = HOT_CANCELLED;
            } else if (e->state == HOT_QUEUED) {
                e->state = HOT_CANCELLED;
            } else if (e->busy) {
                e->state = HOT_CANCELLED;
                compiling = true;
            }
        }
        if (compiling)
            pthread_cond_wait(&pc->hot_done_cond, &pc->hot_lock);
    } while (compiling);
    pthread_mutex_unlock(&pc->hot_lock);

    pthread_mutex_lock(&pc->gpl_lock);
    for (size_t i = 0; i < pc->gpl_cap; i++) {
        GplEntry *e = pc->gpls[i];
        if (!e || e->layout != layout || e->state == 0)
            continue;
        if (e->lib) {
            c->fn.vkDestroyPipeline(c->device, e->lib, nullptr);
            e->lib = VK_NULL_HANDLE;
        }
        e->state = 0;
    }
    pthread_mutex_unlock(&pc->gpl_lock);
}

void mvk_d12pipe_close(MvkConnection *c)
{
    MvkD12PipeCache *pc = __atomic_exchange_n(&c->d12pipe, nullptr, __ATOMIC_ACQ_REL);
    if (!pc)
        return;
    pthread_mutex_lock(&pc->hot_lock);
    pc->stopping = true;
    pthread_cond_broadcast(&pc->hot_work_cond);
    pthread_mutex_unlock(&pc->hot_lock);
    for (uint32_t i = 0; i < pc->lto_thread_count; i++)
        pthread_join(pc->lto_threads[i], nullptr);
    host_vk_cache_save(c, pc);
    if (pc->spirv_fd >= 0) {
        close(pc->spirv_fd);
        pc->spirv_fd = -1;
    }
    pthread_mutex_destroy(&pc->disk_lock);
    for (size_t i = 0; i < pc->retired_count; i++)
        if (pc->retired[i] && c->device)
            c->fn.vkDestroyPipeline(c->device, pc->retired[i], nullptr);
    free(pc->retired);
    for (size_t i = 0; i < pc->hot_cap; i++)
        free(pc->hot_tab[i]);
    free(pc->hot_tab);
    for (uint32_t i = 0; i < HOT_MAX_CHUNKS; i++)
        free(pc->hot_chunks[i]);
    pthread_cond_destroy(&pc->hot_done_cond);
    pthread_cond_destroy(&pc->hot_work_cond);
    pthread_mutex_destroy(&pc->hot_lock);

    for (size_t i = 0; i < pc->gpl_cap; i++) {
        GplEntry *e = pc->gpls[i];
        if (!e)
            continue;
        if (e->lib && c->device)
            c->fn.vkDestroyPipeline(c->device, e->lib, nullptr);
        free(e);
    }
    free(pc->gpls);
    for (size_t i = 0; i < pc->stage_cap; i++) {
        StageEntry *e = pc->stages[i];
        if (!e)
            continue;
        free(e->spirv);
        free(e);
    }
    free(pc->stages);
    pthread_cond_destroy(&pc->gpl_cond);
    pthread_mutex_destroy(&pc->gpl_lock);
    pthread_cond_destroy(&pc->stage_cond);
    pthread_mutex_destroy(&pc->stage_lock);
    free(pc);
}
