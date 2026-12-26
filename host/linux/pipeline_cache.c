#include "pipeline_cache.h"
#include "../mime_host.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CACHE_MAGIC 0x4350564du
#define CACHE_VERSION 1u
#define CACHE_LIMIT (64u << 20)
#define SAVE_DELAY 3

typedef struct Identity {
    uint32_t magic, version, target_api, device_api;
    uint32_t vendor, device, driver, build_size;
    uint8_t build[MIME_BUILD_ID_MAX];
    uint8_t device_uuid[VK_UUID_SIZE], driver_uuid[VK_UUID_SIZE], pipeline_uuid[VK_UUID_SIZE];
} Identity;

typedef struct Envelope {
    Identity id;
    uint64_t bytes, checksum;
} Envelope;

typedef struct Seed {
    void *data;
    size_t size;
} Seed;

static Identity identity;
static char path[MIME_PATH_MAX];
static MvkConnection *connection;
static VkPipelineCache handle;

static bool identify(const VkPhysicalDeviceProperties *props, const VkPhysicalDeviceIDProperties *ids)
{
    const char *setting = getenv("MIME_GL_PIPELINE_CACHE");
    const uint8_t missing[VK_UUID_SIZE] = {};
    if ((setting && !strcmp(setting, "0")) || !props || !ids ||
        !memcmp(ids->deviceUUID, missing, sizeof(missing)) || !memcmp(ids->driverUUID, missing, sizeof(missing)) ||
        !memcmp(props->pipelineCacheUUID, missing, sizeof(missing)))
        return false;
    const MimePaths *paths = mime_daemon_paths();
    if (!paths || !paths->cache[0])
        return false;
    int n = snprintf(path, sizeof(path), "%s/gl-pipeline-v%u-%04x-%04x.cache", paths->cache, CACHE_VERSION,
                     props->vendorID, props->deviceID);
    if (n < 0 || (size_t)n + sizeof(".XXXXXX") > sizeof(path))
        return false;
    identity = (Identity){
        .magic = CACHE_MAGIC, .version = CACHE_VERSION, .target_api = VK_API_VERSION_1_3,
        .device_api = props->apiVersion, .vendor = props->vendorID, .device = props->deviceID,
        .driver = props->driverVersion,
    };
    size_t length = mime_build_id(identity.build);
    if (!length || length > sizeof(identity.build))
        return false;
    identity.build_size = (uint32_t)length;
    memcpy(identity.device_uuid, ids->deviceUUID, VK_UUID_SIZE);
    memcpy(identity.driver_uuid, ids->driverUUID, VK_UUID_SIZE);
    memcpy(identity.pipeline_uuid, props->pipelineCacheUUID, VK_UUID_SIZE);
    return true;
}

static bool valid_payload(const void *data, size_t size)
{
    VkPipelineCacheHeaderVersionOne header;
    if (size < sizeof(header))
        return false;
    memcpy(&header, data, sizeof(header));
    return header.headerSize == sizeof(header) && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header.vendorID == identity.vendor && header.deviceID == identity.device &&
           !memcmp(header.pipelineCacheUUID, identity.pipeline_uuid, VK_UUID_SIZE);
}

/* FNV-1a over the fixed envelope prefix and the entire opaque driver blob. */
static uint64_t checksum(const Envelope *env, const uint8_t *data)
{
    uint64_t sum = UINT64_C(14695981039346656037);
    const uint8_t *p = (const void *)env;
    for (size_t i = 0; i < offsetof(Envelope, checksum); i++)
        sum = (sum ^ p[i]) * UINT64_C(1099511628211);
    for (size_t i = 0; i < env->bytes; i++)
        sum = (sum ^ data[i]) * UINT64_C(1099511628211);
    return sum;
}

static bool transfer(int fd, void *data, size_t bytes, bool save)
{
    uint8_t *p = data;
    while (bytes) {
        ssize_t n = save ? write(fd, p, bytes) : read(fd, p, bytes);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        bytes -= (size_t)n;
    }
    return true;
}

/* Never expose the size read from disk independently of a validated buffer. */
static Seed load(void)
{
    Seed seed = {};
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return seed;
    struct stat st;
    Envelope env;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == geteuid() &&
        !(st.st_mode & 077) && st.st_size >= (off_t)sizeof(env) && st.st_size <= CACHE_LIMIT &&
        transfer(fd, &env, sizeof(env), false) && !memcmp(&env.id, &identity, sizeof(identity)) &&
        env.bytes == (uint64_t)st.st_size - sizeof(env) && env.bytes >= sizeof(VkPipelineCacheHeaderVersionOne)) {
        size_t size = (size_t)env.bytes;
        void *data = malloc(size);
        if (data && transfer(fd, data, size, false) && env.checksum == checksum(&env, data) && valid_payload(data, size))
            seed = (Seed){data, size};
        else
            free(data);
    }
    close(fd);
    return seed;
}

static bool publish(void *data, size_t size)
{
    Envelope env = {.id = identity, .bytes = size};
    env.checksum = checksum(&env, data);
    char temp[MIME_PATH_MAX];
    size_t n = strlen(path);
    memcpy(temp, path, n);
    memcpy(temp + n, ".XXXXXX", sizeof(".XXXXXX"));
    int fd = mkostemp(temp, O_CLOEXEC);
    if (fd < 0)
        return false;
    bool ok = transfer(fd, &env, sizeof(env), true) && transfer(fd, data, size, true) && !fsync(fd);
    if (close(fd) || !ok || rename(temp, path)) {
        unlink(temp);
        return false;
    }
    return true;
}

static bool snapshot(void)
{
    /* The driver synchronizes this cache (no EXTERNALLY_SYNCHRONIZED flag).
     * A concurrent build can grow the blob between the two calls. */
    for (int attempt = 0; attempt < 2; attempt++) {
        size_t capacity = 0;
        VkResult result = connection->fn.vkGetPipelineCacheData(connection->device, handle, &capacity, nullptr);
        if (result == VK_INCOMPLETE)
            continue;
        if (result != VK_SUCCESS || capacity < sizeof(VkPipelineCacheHeaderVersionOne) ||
            capacity > CACHE_LIMIT - sizeof(Envelope))
            return false;
        void *data = malloc(capacity);
        if (!data)
            return false;
        size_t size = capacity;
        result = connection->fn.vkGetPipelineCacheData(connection->device, handle, &size, data);
        bool ok = result == VK_SUCCESS && size <= capacity && valid_payload(data, size) && publish(data, size);
        free(data);
        if (result != VK_INCOMPLETE)
            return ok;
    }
    return false;
}

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER;
static pthread_t saver;
static uint64_t built, saved;
static bool running, stopping, queued;

static void *saver_main(void *arg)
{
    mime_set_thread_name("mime-gpu-cache");
    pthread_mutex_lock(&gate);
    for (;;) {
        while (!stopping && !queued)
            pthread_cond_wait(&work, &gate);
        if (stopping && saved == built)
            break;
        if (!stopping) {
            /* Coalesce a burst into one snapshot. Shutdown interrupts the delay. */
            struct timespec deadline;
            clock_gettime(CLOCK_MONOTONIC, &deadline);
            deadline.tv_sec += SAVE_DELAY;
            while (!stopping && !pthread_cond_clockwait(&work, &gate, CLOCK_MONOTONIC, &deadline))
                continue;
        }
        uint64_t generation = built;
        bool final = stopping;
        queued = false;
        pthread_mutex_unlock(&gate);
        bool ok = snapshot();
        pthread_mutex_lock(&gate);
        /* A failure stays dirty for the next build or the final flush. A
         * build during snapshot has already queued the next generation. */
        if (ok)
            saved = generation;
        if (final)
            break;
    }
    pthread_mutex_unlock(&gate);
    return nullptr;
}

VkPipelineCache pipeline_cache_open(MvkConnection *vk, const VkPhysicalDeviceProperties *props,
                                    const VkPhysicalDeviceIDProperties *ids)
{
    if (!vk->fn.vkCreatePipelineCache)
        return VK_NULL_HANDLE;
    bool persist = vk->fn.vkGetPipelineCacheData && identify(props, ids);
    Seed seed = persist ? load() : (Seed){};
    VkPipelineCacheCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = seed.size,
        .pInitialData = seed.data,
    };
    VkPipelineCache cache = VK_NULL_HANDLE;
    VkResult result = vk->fn.vkCreatePipelineCache(vk->device, &info, nullptr, &cache);
    free(seed.data);
    if (result != VK_SUCCESS && seed.size) {
        info = (VkPipelineCacheCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        result = vk->fn.vkCreatePipelineCache(vk->device, &info, nullptr, &cache);
    }
    if (result != VK_SUCCESS)
        return VK_NULL_HANDLE;
    if (cache && persist) {
        pthread_mutex_lock(&gate);
        connection = vk;
        handle = cache;
        built = saved = 0;
        stopping = queued = false;
        running = !pthread_create(&saver, nullptr, saver_main, nullptr);
        pthread_mutex_unlock(&gate);
    }
    return cache;
}

void pipeline_cache_built(void)
{
    pthread_mutex_lock(&gate);
    if (running && !stopping) {
        built++;
        if (!queued) {
            queued = true;
            pthread_cond_signal(&work);
        }
    }
    pthread_mutex_unlock(&gate);
}

void pipeline_cache_shutdown(void)
{
    pthread_mutex_lock(&gate);
    bool join = running && !stopping;
    if (join) {
        stopping = true;
        pthread_cond_signal(&work);
    }
    pthread_mutex_unlock(&gate);
    if (join) {
        pthread_join(saver, nullptr);
        pthread_mutex_lock(&gate);
        running = false;
        pthread_mutex_unlock(&gate);
    }
}
