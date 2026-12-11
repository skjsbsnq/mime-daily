/* vulkan-1.dll: the guest vulkan api, run by the host driver over the mime/mvk_wire.h wire. */
#ifndef MVK_GUEST_H
#define MVK_GUEST_H

#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

#define VK_USE_PLATFORM_WIN32_KHR 1
#include <mime/mvk_wire.h>
#include <vulkan/vulkan_win32.h>

#include "mvk_protocol.h"
#include "mvk_guest_out.h"

#define MVK_LOADER_MAGIC 0x01CDC0DEu

/* every dispatchable object: what loaders expect first, then the wire id. */
typedef struct MvkObject {
    uintptr_t loader_magic;
    uint64_t id;
} MvkObject;

struct VkInstance_T {
    MvkObject obj;
    uint32_t api_version;
    uint32_t physical_count;
    struct VkPhysicalDevice_T *physical[16];
};

struct VkPhysicalDevice_T {
    MvkObject obj;
    VkInstance instance;
    uint32_t boot_index;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t memory_known;
};

struct VkQueue_T {
    MvkObject obj;
    VkDevice device;
    uint32_t family, index, flags;
    struct VkQueue_T *next;
    /* the timeline semaphore its fenced submits signal, see vkQueueSubmit: 1 made, -1 none, 0 not tried. */
    int fence_state;
    int fence_slot;
    uint64_t fence_timeline, fence_value;
};

typedef struct MvkStreamPool MvkStreamPool;

struct VkDevice_T {
    MvkObject obj;
    VkPhysicalDevice physical;
    struct VkQueue_T *queues;
    MvkStreamPool *streams;
};

struct VkCommandBuffer_T {
    MvkObject obj;
    VkDevice device;
    uint64_t pool;
    struct VkCommandBuffer_T *pool_next;
    /* guest memory chunks the host reads when the buffer ends. */
    MvkStreamChunk *first, *last;
    uint64_t first_pa, last_pa;
    uint64_t bytes;
    VkCommandBufferBeginInfo begin;
    VkCommandBufferInheritanceInfo inheritance;
    int has_inheritance;
    int recording;
    /* the record being encoded is in the stream's last chunk or in scratch memory. */
    struct Stream *stream;
    MvkEncoder enc;
    int in_place;
    uint8_t *scratch;
    size_t scratch_size;
};

/* main.c: the connection and calls. */
BOOL mvk_connect(void);
uint64_t mvk_new_id(void);
void mvk_free_id(uint64_t id);
MvkEncoder *mvk_call_begin(uint32_t op);
void mvk_call_end(MvkEncoder *e);
MvkDecoder *mvk_call_wait(MvkEncoder *e);
VkResult mvk_call_result(MvkEncoder *e);
void mvk_call_done(MvkDecoder *d);
uint64_t mvk_last_serial(void);
void mvk_wait_serial(uint64_t serial);
uint64_t mvk_events(void);
/* header slots of mirrored timeline semaphores. */
volatile uint64_t *mvk_mirrors(void);
volatile uint64_t *mvk_mirror_wake(void);
uint64_t mvk_done_serial(void);
BOOL mvk_lost(void);
/* the process allocated or freed device memory, so a budget read before is stale. */
void mvk_memory_changed(void);
NTSTATUS mvk_wait_events(uint64_t seen, ULONG timeout_ms, BOOL spin, HANDLE interrupt);
void *mvk_block_alloc(SIZE_T size, ULONG64 *pa);
void mvk_block_free(void *base);
void mvk_block_free_after(void *base, uint64_t serial);
void mvk_log(const char *fmt, ...);
void mvk_fence_host(VkFence fence);

/* input chains are encoded, output chains are described then filled. */
void mvk_put_chain(MvkEncoder *e, const void *next);
void mvk_put_out_shape(MvkEncoder *e, const VkBaseOutStructure *s);
void mvk_out_chain(MvkDecoder *d, void *next);
void mvk_out_chain_struct(MvkDecoder *d, VkBaseOutStructure *s);
void mvk_skip_pointer(MvkDecoder *d);
uint64_t mvk_dispatch_id(const void *object);

/* commands go to the command buffer's stream. */
MvkEncoder *mvk_cmd_begin(VkCommandBuffer buffer, uint32_t op);
void mvk_cmd_end(VkCommandBuffer buffer, MvkEncoder *e);

typedef struct MvkProc {
    const char *name;
    PFN_vkVoidFunction fn;
    /* its first argument is a physical device, set in the generated table only. */
    int physical;
} MvkProc;
extern const MvkProc mvk_procs[];
/* video.c: private commands. */
extern const MvkProc mvk_video_procs[];
/* share.c: memory and semaphores shared with other processes' devices. */
extern const MvkProc mvk_share_procs[];
extern const MvkProc mvk_wsi_procs[];
VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_bind_sparse_checked(VkQueue, uint32_t, const VkBindSparseInfo *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_submit2_checked(VkQueue, uint32_t, const VkSubmitInfo2 *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d3d11_wait_present_serial(VkDevice, const VkSemaphoreWaitInfo *, uint64_t);
VKAPI_ATTR uint32_t VKAPI_CALL mvk_d12_reserve_slot(void);
VKAPI_ATTR void VKAPI_CALL mvk_d12_release_slot(uint32_t slot);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_submit_status(uint32_t slot, VkBool32 drain);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_queue_submit2(VkQueue, uint32_t, const VkSubmitInfo2 *, uint32_t, VkBool32);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_present(VkQueue, const VkPresentInfoKHR *, uint32_t);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_wait_semaphores(VkDevice, const VkSemaphoreWaitInfo *, uint64_t, HANDLE);
VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d11_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *out);
VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d12_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *out);

/* generated entry points the hand written ones extend. */
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physical,
                                                                       VkPhysicalDeviceMemoryProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice physical,
                                                                        VkPhysicalDeviceMemoryProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceProperties(VkPhysicalDevice physical,
                                                                 VkPhysicalDeviceProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceProperties2(VkPhysicalDevice physical,
                                                                  VkPhysicalDeviceProperties2 *properties);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
                                                           const VkAllocationCallbacks *allocator, VkCommandPool *pool);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateDescriptorSetLayout(VkDevice device,
                                                                   const VkDescriptorSetLayoutCreateInfo *info,
                                                                   const VkAllocationCallbacks *allocator,
                                                                   VkDescriptorSetLayout *layout);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkDestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
                                                                const VkAllocationCallbacks *allocator);


#endif
