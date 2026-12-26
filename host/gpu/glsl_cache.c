#include "glsl_cache.h"
#include "../linux/spirv_patch.h"
#include "../mime_host.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_MAGIC 0x4c534c47u
#define CACHE_VERSION 1u
#define FILE_LIMIT (64u << 20)
#define RECORD_LIMIT (32u << 20)
#define MODULES (MIME_GPU_STAGES + MIME_SHADER_EXTRAS)
#define MAX_BINDINGS (1 + MIME_GPU_MAX_UNIFORM_BLOCKS + MIME_GPU_STAGES * MIME_GPU_MAX_TEXTURES + \
                      MIME_GPU_MAX_STORAGE_BLOCKS + MIME_GPU_MAX_IMAGES + MIME_GPU_MAX_COUNTER_BUFFERS)

/* Private, native format. Each record contains this header, the five modules
 * in stage-bit order, bindings, then exactly the blob produced by write_info. */
typedef struct Record {
    uint32_t magic, version, bytes, stages;
    uint64_t hash[2], checksum[2];
    uint32_t module_bytes[MODULES], binding_size, binding_bytes, info_bytes;
    uint32_t draw_parameters, draw_location;
    char entry[MIME_GPU_STAGES][64];
} Record;

_Static_assert(sizeof(((Record *)0)->entry) == sizeof(((MimeShaderResult *)0)->entry));
_Static_assert(MODULES == 5 && MIME_GPU_STAGES == 2);

static pthread_once_t once = PTHREAD_ONCE_INIT;
static MimeGlslKey build;
static char path[MIME_PATH_MAX], lock_path[MIME_PATH_MAX];

static uint64_t rotate(uint64_t v, int n)
{
    return v << n | v >> (64 - n);
}

static uint64_t finish(uint64_t v)
{
    v = (v ^ v >> 33) * 0xFF51AFD7ED558CCDull;
    v = (v ^ v >> 33) * 0xC4CEB9FE1A85EC53ull;
    return v ^ v >> 33;
}

/* MurmurHash3, with the length of each part after it. */
void mime_glsl_key_add(MimeGlslKey *key, const void *data, size_t size)
{
    const uint64_t m = 0x87C37B91114253D5ull, n = 0x4CF5AD432745937Full;
    const uint8_t *at = data;
    uint64_t a = key->hash[0], b = key->hash[1];

    for (size_t left = size; left;) {
        uint64_t k[2] = {};
        size_t part = left < sizeof(k) ? left : sizeof(k);
        memcpy(k, at, part);
        at += part;
        left -= part;

        a ^= rotate(k[0] * m, 31) * n;
        a = (rotate(a, 27) + b) * 5 + 0x52DCE729;
        b ^= rotate(k[1] * n, 33) * m;
        b = (rotate(b, 31) + a) * 5 + 0x38495AB5;
    }

    a ^= size;
    if (!data)
        a ^= UINT64_MAX;  /* Absent and present-empty are distinct inputs. */
    b ^= size;
    a += b;
    b += a;
    a = finish(a);
    b = finish(b);
    a += b;
    b += a;
    key->hash[0] = a;
    key->hash[1] = b;
}

static void init_cache(void)
{
    const char *setting = getenv("MIME_GL_GLSL_CACHE");
    if (setting && !strcmp(setting, "0"))
        return;
    const MimePaths *paths = mime_daemon_paths();
    uint8_t id[MIME_BUILD_ID_MAX];
    size_t length = mime_build_id(id);
    if (!paths || !paths->cache[0] || !length || length > sizeof(id))
        return;
    int n = snprintf(path, sizeof(path), "%s/glsl-v%u.cache", paths->cache, CACHE_VERSION);
    if (n < 0 || (size_t)n + sizeof(".XXXXXX") > sizeof(path)) {
        path[0] = 0;
        return;
    }
    memcpy(lock_path, path, n);
    memcpy(lock_path + n, ".lock", sizeof(".lock"));
    const uint32_t abi[] = {CACHE_VERSION, SPIRV_PATCH_ABI};
    mime_glsl_key_add(&build, abi, sizeof(abi));
    mime_glsl_key_add(&build, id, length);
}

bool mime_glsl_cache_enabled(void)
{
    pthread_once(&once, init_cache);
    return path[0] != 0;
}

MimeGlslKey mime_glsl_key(void)
{
    pthread_once(&once, init_cache);
    return build;
}

/* Check instruction framing before handing a disk module to the patchers.
 * glslang emits one entry point per module, including the extra stages. */
static bool valid_module(const uint32_t *code, size_t words, uint32_t model)
{
    if (words < 5 || code[0] != 0x07230203u || code[1] < 0x10000 || code[1] > 0x10600 ||
        (code[1] & 0xff) || code[3] < 2 || code[3] > 0x3fffff || code[4])
        return false;
    bool entry = false;
    for (size_t i = 5; i < words;) {
        uint32_t count = code[i] >> 16;
        if (!count || count > words - i)
            return false;
        if ((code[i] & 0xffff) == 15) { /* OpEntryPoint */
            if (entry || count < 5 || code[i + 1] != model || !code[i + 2] || code[i + 2] >= code[3] ||
                memcmp(code + i + 3, "main", sizeof("main")))
                return false;
            /* Two words for the NUL-terminated "main", followed by interface IDs. */
            for (uint32_t j = 5; j < count; j++)
                if (!code[i + j] || code[i + j] >= code[3])
                    return false;
            entry = true;
        }
        i += count;
    }
    return entry;
}

static bool valid_stages(uint32_t bits, uint32_t stages)
{
    return bits && !(bits & ~stages);
}

static bool valid_binding(const MimeShaderBinding *b, const MimeGpuProgramInfo *info, uint32_t stages)
{
    if (!valid_stages(b->stages, stages) || !b->count)
        return false;
    switch (b->kind) {
    case MIME_SHADER_UNIFORMS:
        return !b->binding && !b->slot && b->count == 1 && b->bytes <= info->uniform_bytes;
    case MIME_SHADER_BLOCK:
        return b->binding && b->binding <= info->block_count && !b->slot && b->count == 1 && b->bytes <= 16384;
    case MIME_SHADER_STORAGE:
        return b->slot < info->storage_count && b->binding == MIME_SHADER_STORAGE_BINDING(b->slot) && b->count == 1;
    case MIME_SHADER_COUNTER:
        return b->slot < MIME_GPU_MAX_COUNTER_BUFFERS && b->binding == MIME_SHADER_COUNTER_BINDING(b->slot) &&
               b->count == 1;
    case MIME_SHADER_IMAGE:
        return b->slot < MIME_GPU_MAX_IMAGES && b->count <= MIME_GPU_MAX_IMAGES - b->slot &&
               b->binding == MIME_SHADER_IMAGE_BINDING(b->slot);
    case MIME_SHADER_TEXEL:
    case MIME_SHADER_TEXTURE:
        return b->slot < MIME_GPU_MAX_TEXTURES && b->count <= MIME_GPU_MAX_TEXTURES - b->slot &&
               (b->binding == MIME_SHADER_TEXTURE_BINDING(0, b->slot) ||
                b->binding == MIME_SHADER_TEXTURE_BINDING(1, b->slot));
    default:
        return false;
    }
}

/* Require the canonical packed layout. Advancing through names in order
 * also bounds the total work even if every name offset in a file is bogus. */
static bool table(size_t *pos, size_t size, uint32_t offset, uint32_t count, size_t stride)
{
    if (offset != *pos || count > (size - *pos) / stride)
        return false;
    *pos += count * stride;
    return true;
}

static bool name_at(const uint8_t *data, size_t *pos, size_t end, uint32_t offset)
{
    if (offset != *pos || *pos >= end)
        return false;
    const uint8_t *nul = memchr(data + *pos, 0, end - *pos);
    if (!nul)
        return false;
    *pos = (size_t)(nul - data) + 1;
    return true;
}

static bool valid_info(const uint8_t *data, size_t size, uint32_t stages)
{
    const MimeGpuProgramInfo *p = (const void *)data;
    const MimeGpuStageInfo empty = {};
    size_t pos = sizeof(*p);
    if (size < pos || size % 8 || p->size != size || p->status || p->flat_inputs > 1 ||
        memcmp(&p->stage, &empty, sizeof(empty)) || p->attrib_count > MIME_GPU_MAX_ATTRIBS ||
        p->block_count > MIME_GPU_MAX_UNIFORM_BLOCKS || p->storage_count > MIME_GPU_MAX_STORAGE_BLOCKS ||
        p->counter_count > 64 || p->uniform_bytes % 16 || p->uniform_bytes > RECORD_LIMIT ||
        p->log_offset >= size || p->log_bytes >= size - p->log_offset)
        return false;
    if (stages == MIME_SHADER_BIT_VERTEX) {
        if (p->attrib_count || p->flat_inputs)
            return false;
    } else if (p->local_size[0] || p->local_size[1] || p->local_size[2])
        return false;
    if (!table(&pos, size, p->attrib_offset, p->attrib_count, sizeof(MimeGpuAttribInfo)) ||
        !table(&pos, size, p->uniform_offset, p->uniform_count, sizeof(MimeGpuUniformInfo)) ||
        !table(&pos, size, p->block_offset, p->block_count, sizeof(MimeGpuUniformBlockInfo)) ||
        !table(&pos, size, p->storage_offset, p->storage_count, sizeof(MimeGpuStorageBlockInfo)) ||
        !table(&pos, size, p->counter_offset, p->counter_count, sizeof(MimeGpuCounterInfo)))
        return false;

    const MimeGpuAttribInfo *a = (const void *)(data + p->attrib_offset);
    const MimeGpuUniformInfo *u = (const void *)(data + p->uniform_offset);
    const MimeGpuUniformBlockInfo *block = (const void *)(data + p->block_offset);
    const MimeGpuStorageBlockInfo *storage = (const void *)(data + p->storage_offset);
    const MimeGpuCounterInfo *counter = (const void *)(data + p->counter_offset);
    for (uint32_t i = 0; i < p->attrib_count; i++, a++)
        if (!name_at(data, &pos, p->log_offset, a->name_offset) || !a->array_size ||
            a->location >= MIME_GPU_MAX_ATTRIBS || a->array_size > MIME_GPU_MAX_ATTRIBS - a->location)
            return false;
    for (uint32_t i = 0; i < p->uniform_count; i++, u++) {
        if (!name_at(data, &pos, p->log_offset, u->name_offset) || !u->array_size ||
            u->block > p->block_count || u->binding < -1)
            return false;
        bool resource = false;
        for (int s = 0; s < MIME_GPU_STAGES; s++) {
            int32_t slot = u->texture[s];
            if (slot < -1 || slot >= MIME_GPU_MAX_TEXTURES ||
                (slot >= 0 && u->array_size > MIME_GPU_MAX_TEXTURES - (uint32_t)slot))
                return false;
            resource |= slot >= 0;
        }
        if (!resource) {
            uint32_t bytes = u->block ? block[u->block - 1].bytes : p->uniform_bytes;
            uint64_t last = u->offset + (uint64_t)(u->array_size - 1) * u->array_stride;
            if (last >= bytes || u->matrix_stride > bytes || u->array_stride > bytes || u->array_size > bytes)
                return false;
        } else if (u->block || u->offset || u->array_stride || u->matrix_stride)
            return false;
    }
    for (uint32_t i = 0; i < p->block_count; i++)
        if (!name_at(data, &pos, p->log_offset, block[i].name_offset) || block[i].bytes > 16384 ||
            !valid_stages(block[i].stages, stages) || block[i].binding < -1 ||
            block[i].binding >= MIME_GPU_MAX_UNIFORM_BLOCKS)
            return false;
    for (uint32_t i = 0; i < p->storage_count; i++, storage++)
        if (!name_at(data, &pos, p->log_offset, storage->name_offset) || !valid_stages(storage->stages, stages) ||
            storage->atomic > 1 || storage->variables > UINT16_MAX || storage->binding < -1 ||
            storage->binding >= MIME_GPU_MAX_STORAGE_BLOCKS)
            return false;
    for (uint32_t i = 0; i < p->counter_count; i++, counter++)
        if (!name_at(data, &pos, p->log_offset, counter->name_offset) || !valid_stages(counter->stages, stages) ||
            counter->binding >= MIME_GPU_MAX_COUNTER_BUFFERS || !counter->array_size || counter->offset % 4 ||
            counter->array_size > (UINT32_MAX - counter->offset) / 4)
            return false;
    if (pos != p->log_offset)
        return false;
    pos += p->log_bytes;
    if (size - pos > 8)
        return false;
    while (pos < size)
        if (data[pos++])
            return false;
    return true;
}

static bool valid_header(const Record *h, size_t available)
{
    const uint32_t graphics = MIME_SHADER_BIT_VERTEX | MIME_SHADER_BIT_FRAGMENT;
    if (h->stages != MIME_SHADER_BIT_VERTEX && ((h->stages & graphics) != graphics || h->stages >> MODULES))
        return false;
    if (h->magic != CACHE_MAGIC || h->version != CACHE_VERSION || h->bytes < sizeof(*h) ||
        h->bytes > RECORD_LIMIT || h->bytes > available || h->binding_size != sizeof(MimeShaderBinding) ||
        h->binding_bytes % sizeof(MimeShaderBinding) || h->binding_bytes / sizeof(MimeShaderBinding) > MAX_BINDINGS ||
        h->info_bytes < sizeof(MimeGpuProgramInfo) || h->draw_parameters > 1)
        return false;
    size_t left = h->bytes - sizeof(*h);
    for (int i = 0; i < MODULES; i++) {
        uint32_t bytes = h->module_bytes[i];
        if (bytes > left || bytes % 4 || !!bytes != !!(h->stages & (1u << i)))
            return false;
        if (i < MIME_GPU_STAGES && memcmp(h->entry[i], bytes ? "main" : "", bytes ? sizeof("main") : 1))
            return false;
        left -= bytes;
    }
    return h->binding_bytes <= left && left - h->binding_bytes == h->info_bytes;
}

static bool valid_parts(const Record *h)
{
    const uint8_t *pos = (const void *)(h + 1);
    /* SPIR-V execution models in slot order: CS/VS, FS, TCS, TES, GS. */
    const uint32_t models[] = {h->stages == MIME_SHADER_BIT_VERTEX ? 5u : 0u, 4, 1, 2, 3};
    for (int i = 0; i < MODULES; i++) {
        if (h->module_bytes[i] && !valid_module((const void *)pos, h->module_bytes[i] / 4, models[i]))
            return false;
        pos += h->module_bytes[i];
    }
    const MimeShaderBinding *bindings = (const void *)pos;
    pos += h->binding_bytes;
    if (!valid_info(pos, h->info_bytes, h->stages))
        return false;
    /* Arrays consume consecutive slots in shader.c. Distinct starting
     * bindings alone do not bound the total descriptor count in gpu.c. */
    bool used[MIME_SHADER_COUNTER_BINDING(MIME_GPU_MAX_COUNTER_BUFFERS)] = {};
    for (size_t i = 0; i < h->binding_bytes / sizeof(*bindings); i++) {
        const MimeShaderBinding *b = &bindings[i];
        if (!valid_binding(b, (const void *)pos, h->stages) || b->binding >= MIME_ARRAY_COUNT(used) ||
            b->count > MIME_ARRAY_COUNT(used) - b->binding)
            return false;
        for (uint32_t j = 0; j < b->count; j++) {
            if (used[b->binding + j])
                return false;
            used[b->binding + j] = true;
        }
    }
    return true;
}

static MimeGlslKey digest(Record *h)
{
    MimeGlslKey key = {};
    memset(h->checksum, 0, sizeof(h->checksum));
    mime_glsl_key_add(&key, h, h->bytes);
    return key;
}

static Record *encode(const MimeGlslKey *key, const MimeShaderResult *r)
{
    if (!r->ok || !r->info || r->info_size > RECORD_LIMIT - sizeof(Record) ||
        r->binding_count > MAX_BINDINGS || (r->binding_count && !r->bindings))
        return nullptr;
    Record header = {
        .magic = CACHE_MAGIC, .version = CACHE_VERSION, .stages = key->stages,
        .binding_size = sizeof(MimeShaderBinding), .binding_bytes = r->binding_count * sizeof(MimeShaderBinding),
        .info_bytes = r->info_size, .draw_parameters = r->draw_parameters, .draw_location = r->draw_location,
    };
    memcpy(header.hash, key->hash, sizeof(header.hash));
    memcpy(header.entry, r->entry, sizeof(header.entry));
    size_t bytes = sizeof(Record) + header.info_bytes + header.binding_bytes;
    if (bytes > RECORD_LIMIT)
        return nullptr;
    const uint32_t *module[MODULES];
    for (int i = 0; i < MODULES; i++) {
        int x = i - MIME_GPU_STAGES;
        size_t words = x < 0 ? r->spirv_words[i] : r->extra_words[x];
        module[i] = x < 0 ? r->spirv[i] : r->spirv_extra[x];
        if (!!module[i] != !!words || words > (RECORD_LIMIT - bytes) / 4)
            return nullptr;
        header.module_bytes[i] = (uint32_t)(words * 4);
        bytes += header.module_bytes[i];
    }
    header.bytes = (uint32_t)bytes;
    if (!valid_header(&header, bytes))
        return nullptr;
    Record *h = malloc(bytes);
    if (!h)
        return nullptr;
    *h = header;
    uint8_t *pos = (void *)(h + 1);
    for (int i = 0; i < MODULES; i++) {
        if (h->module_bytes[i])
            memcpy(pos, module[i], h->module_bytes[i]);
        pos += h->module_bytes[i];
    }
    if (h->binding_bytes)
        memcpy(pos, r->bindings, h->binding_bytes);
    memcpy(pos + h->binding_bytes, r->info, h->info_bytes);
    if (!valid_parts(h)) {
        free(h);
        return nullptr;
    }
    MimeGlslKey sum = digest(h);
    memcpy(h->checksum, sum.hash, sizeof(h->checksum));
    return h;
}

static bool decode(Record *h, size_t bytes, const MimeGlslKey *key, MimeShaderResult *out)
{
    if (bytes < sizeof(*h) || !valid_header(h, bytes) || h->bytes != bytes || key->stages != h->stages ||
        memcmp(key->hash, h->hash, sizeof(h->hash)))
        return false;
    uint64_t saved[2];
    memcpy(saved, h->checksum, sizeof(saved));
    MimeGlslKey sum = digest(h);
    if (memcmp(saved, sum.hash, sizeof(saved)) || !valid_parts(h))
        return false;

    MimeShaderResult r = {.ok = true, .draw_parameters = h->draw_parameters, .draw_location = h->draw_location};
    memcpy(r.entry, h->entry, sizeof(r.entry));
    const uint8_t *pos = (const void *)(h + 1);
    for (int i = 0; i < MODULES; i++) {
        uint32_t n = h->module_bytes[i];
        if (!n)
            continue;
        uint32_t *module = malloc(n);
        if (!module)
            goto failed;
        memcpy(module, pos, n);
        pos += n;
        if (i < MIME_GPU_STAGES) {
            r.spirv[i] = module;
            r.spirv_words[i] = n / 4;
        } else {
            r.spirv_extra[i - MIME_GPU_STAGES] = module;
            r.extra_words[i - MIME_GPU_STAGES] = n / 4;
        }
    }
    if (h->binding_bytes) {
        r.bindings = malloc(h->binding_bytes);
        if (!r.bindings)
            goto failed;
        memcpy(r.bindings, pos, h->binding_bytes);
        r.binding_count = h->binding_bytes / sizeof(*r.bindings);
        pos += h->binding_bytes;
    }
    r.info = malloc(h->info_bytes);
    if (!r.info)
        goto failed;
    memcpy(r.info, pos, h->info_bytes);
    r.info_size = h->info_bytes;
    *out = r;
    return true;
failed:
    mime_shader_free(&r);
    return false;
}

/* The lock inode stays in place across rollover. Open the data file under
 * that lock so another daemon's rename never sends appends to an old inode. */
#define MAX_RECORDS 8192u
typedef struct Slot {
    uint64_t hash[2];
    uint32_t offset, bytes;
} Slot;

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static bool writes_disabled;
static struct {
    struct stat stat;
    uint32_t count, end;
    Slot slots[MAX_RECORDS * 2];
} cache;

static Slot *find_slot(const uint64_t hash[2])
{
    size_t i = hash[0] % MIME_ARRAY_COUNT(cache.slots);
    while (cache.slots[i].bytes && memcmp(hash, cache.slots[i].hash, sizeof(cache.slots[i].hash)))
        i = (i + 1) % MIME_ARRAY_COUNT(cache.slots);
    return cache.slots + i;
}

static void remember(const Record *h)
{
    Slot *slot = find_slot(h->hash);
    memcpy(slot->hash, h->hash, sizeof(slot->hash));
    slot->offset = cache.end;
    slot->bytes = h->bytes;
    cache.end += h->bytes;
    cache.count++;
}

static bool read_at(int fd, void *dst, size_t size, off_t offset)
{
    uint8_t *p = dst;
    while (size) {
        ssize_t n = pread(fd, p, size, offset);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        offset += n;
        size -= (size_t)n;
    }
    return true;
}

static bool write_record(int fd, const Record *h)
{
    const uint8_t *p = (const void *)h;
    size_t size = h->bytes;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

static bool private_file(int fd, struct stat *st)
{
    return !fstat(fd, st) && S_ISREG(st->st_mode) && st->st_nlink == 1 &&
           st->st_uid == geteuid() && !(st->st_mode & 077);
}

/* Index only complete, bounded records. Verify the checksum and contents on
 * a candidate hit, without reading every shader at daemon startup. */
static bool scan(int fd, const struct stat *st)
{
    if (st->st_size < 0 || st->st_size > FILE_LIMIT)
        return false;
    if (cache.stat.st_dev == st->st_dev && cache.stat.st_ino == st->st_ino &&
        cache.stat.st_size == st->st_size && cache.stat.st_mtim.tv_sec == st->st_mtim.tv_sec &&
        cache.stat.st_mtim.tv_nsec == st->st_mtim.tv_nsec)
        return true;
    memset(&cache, 0, sizeof(cache));
    size_t size = (size_t)st->st_size;
    while (cache.count < MAX_RECORDS && size - cache.end >= sizeof(Record)) {
        Record header;
        if (!read_at(fd, &header, sizeof(header), cache.end))
            return false; /* An I/O failure is not evidence of a truncated tail. */
        if (!valid_header(&header, size - cache.end))
            break;
        remember(&header);
    }
    cache.stat = *st;
    return true;
}

static void rollover(const Record *h)
{
    char temp[MIME_PATH_MAX];
    size_t n = strlen(path);
    memcpy(temp, path, n);
    memcpy(temp + n, ".XXXXXX", sizeof(".XXXXXX"));
    int fd = mkostemp(temp, O_CLOEXEC);
    if (fd < 0)
        return;
    bool ok = write_record(fd, h) && !fsync(fd);
    if (close(fd) || !ok || rename(temp, path))
        unlink(temp);
    else
        memset(&cache, 0, sizeof(cache));
}

static bool truncate_to_end(int fd)
{
    while (ftruncate(fd, cache.end)) {
        if (errno != EINTR) {
            writes_disabled = true;
            return false;
        }
    }
    return true;
}

static void append(int fd, const Record *h)
{
    if (cache.count == MAX_RECORDS || h->bytes > FILE_LIMIT - cache.end) {
        rollover(h);
        return;
    }
    if (cache.stat.st_size != cache.end && !truncate_to_end(fd))
        return;
    if (!write_record(fd, h)) {
        truncate_to_end(fd);
        return;
    }
    remember(h);
    if (fstat(fd, &cache.stat))
        memset(&cache, 0, sizeof(cache));
}

/* A contended lock is a cache miss. Hold the process mutex only for the
 * index and file operations, leaving validation and compilation concurrent. */
static Record *access_cache(const MimeGlslKey *key, const Record *put, size_t *bytes)
{
    Record *result = nullptr;
    struct stat st;
    const int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int lock = -1, fd = -1;
    pthread_mutex_lock(&gate);
    if (put && writes_disabled)
        goto done;
    lock = open(lock_path, flags | O_RDWR | O_CREAT, 0600);
    if (lock < 0 || !private_file(lock, &st) || flock(lock, (put ? LOCK_EX : LOCK_SH) | LOCK_NB))
        goto done;
    fd = open(path, flags | (put ? O_RDWR | O_CREAT | O_APPEND : O_RDONLY), 0600);
    if (fd < 0 || !private_file(fd, &st) || !scan(fd, &st))
        goto done;
    if (put) {
        append(fd, put);
    } else {
        const Slot *slot = find_slot(key->hash);
        if (!slot->bytes)
            goto done;
        *bytes = slot->bytes;
        result = malloc(*bytes);
        if (result && !read_at(fd, result, *bytes, slot->offset)) {
            free(result);
            result = nullptr;
        }
    }
done:
    if (fd >= 0)
        close(fd);
    if (lock >= 0)
        close(lock);
    pthread_mutex_unlock(&gate);
    return result;
}

bool mime_glsl_cache_get(const MimeGlslKey *key, MimeShaderResult *out)
{
    if (!mime_glsl_cache_enabled())
        return false;
    size_t bytes = 0;
    Record *h = access_cache(key, nullptr, &bytes);
    bool ok = h && decode(h, bytes, key, out);
    free(h);
    return ok;
}

void mime_glsl_cache_put(const MimeGlslKey *key, const MimeShaderResult *r)
{
    if (!mime_glsl_cache_enabled())
        return;
    Record *h = encode(key, r);
    if (h) {
        access_cache(key, h, nullptr);
        free(h);
    }
}
