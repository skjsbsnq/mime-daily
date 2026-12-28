/* Force immediate wire-id and physical-device address reuse, without a VM or GPU. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#define MVK_GUEST 1
#include "device.c"
#include "instance.c"

HANDLE GetProcessHeap(void) { return (HANDLE)1; }
void *HeapAlloc(HANDLE h, DWORD flags, SIZE_T n) { return flags & HEAP_ZERO_MEMORY ? calloc(1, n) : malloc(n); }
BOOL HeapFree(HANDLE h, DWORD flags, void *p) { free(p); return TRUE; }
void InitializeSRWLock(PSRWLOCK l) { l->Ptr = nullptr; }
void AcquireSRWLockExclusive(PSRWLOCK l) { assert(!l->Ptr); l->Ptr = (void *)1; }
void ReleaseSRWLockExclusive(PSRWLOCK l) { assert(l->Ptr); l->Ptr = nullptr; }
void AcquireSRWLockShared(PSRWLOCK l) { AcquireSRWLockExclusive(l); }
void ReleaseSRWLockShared(PSRWLOCK l) { ReleaseSRWLockExclusive(l); }
ULONGLONG GetTickCount64(void) { return 10; }

static uint8_t bytes[512];
static MvkEncoder request;
static MvkDecoder reply;
static unsigned op, extensions, budgets, recycled;
static SetPool *replacement;
enum { FIRST_SET_ID = 77, SET_BATCH = 256 };
static uint64_t freed_ids[SET_BATCH + 1];
static unsigned set_count, acknowledged;
static bool pool_destroyed;

BOOL mvk_connect(void) { return TRUE; }
BOOL mvk_lost(void) { return FALSE; }

MvkEncoder *mvk_call_begin(uint32_t opcode)
{
    op = opcode;
    request = (MvkEncoder){bytes, bytes, bytes + sizeof(bytes)};
    return &request;
}

BOOL mvk_call_end(MvkEncoder *e)
{
    assert(false && "Descriptor pool teardown requires a reply");
    return FALSE;
}

VkResult mvk_call_result(MvkEncoder *e)
{
    assert(e != &request && !e->overflow && !pool_destroyed);
    assert(e->p - e->start >= (ptrdiff_t)sizeof(MvkCallHeader));
    const MvkCallHeader *header = (const MvkCallHeader *)e->start;
    MvkDecoder d = {e->start, e->start + sizeof(*header), e->p};
    assert(mvk_get_u64(&d) == 41 && recycled == acknowledged);
    if (header->op == MVK_OP_FREE_DESCRIPTOR_SETS) {
        /* Each call releases the remaining list's tail, in insertion order. */
        unsigned remaining = set_count - acknowledged;
        unsigned n = remaining < SET_BATCH ? remaining : SET_BATCH;
        assert(n && mvk_get_u32(&d) == n);
        for (unsigned i = 0; i < n; i++) {
            uint64_t id = mvk_get_u64(&d);
            assert(id == FIRST_SET_ID + remaining - n + i);
            freed_ids[acknowledged++] = id;
        }
    } else {
        assert(header->op == MVK_OP_DESTROY_DESCRIPTOR_POOL && acknowledged == set_count);
        pool_destroyed = true;
    }
    assert(!d.error && d.p == d.end);
    return VK_SUCCESS;
}

MvkDecoder *mvk_call_wait(MvkEncoder *e)
{
    assert(op == MVK_OP_DEVICE_EXTENSIONS && !e->overflow);
    VkExtensionProperties ext = {.specVersion = ++extensions};
    MvkEncoder result = {bytes, bytes, bytes + sizeof(bytes)};
    mvk_put_u32(&result, VK_SUCCESS);
    mvk_put_u32(&result, 1);
    mvk_put_bytes(&result, &ext, sizeof(ext));
    assert(!result.overflow);
    reply = (MvkDecoder){bytes, bytes, result.p};
    return &reply;
}

void mvk_call_done(MvkDecoder *d) { assert(!d->error && d->p == d->end); }

void mvk_raw_vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties2 *out)
{
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *b = out->pNext;
    b->heapUsage[0] = ++budgets;
}

void mvk_free_id(uint64_t id)
{
    if (id == 41) {
        assert(pool_destroyed && !map_get(&g_set_pools, id));
        /* Simulate a different thread taking the freed id before the destroy call returns. */
        map_put(&g_set_pools, id, replacement);
    } else {
        assert(!pool_destroyed && recycled < acknowledged && id == freed_ids[recycled]);
        recycled++;
    }
}

static void check_pool_destroy(unsigned count)
{
    assert(count <= SET_BATCH + 1);
    set_count = count;
    acknowledged = recycled = 0;
    pool_destroyed = false;
    SetPool *old = zalloc(sizeof(*old));
    replacement = zalloc(sizeof(*replacement));
    assert(old && replacement);
    for (unsigned i = 0; i < count; i++)
        assert(pool_track_add(old, FIRST_SET_ID + i));
    assert(map_put(&g_set_pools, 41, old));
    vkDestroyDescriptorPool(nullptr, (VkDescriptorPool)41, nullptr);
    assert(pool_destroyed && recycled == count && map_take(&g_set_pools, 41) == replacement);
    zfree(replacement);
    map_reset(&g_set_pools);
}

int main(void)
{
    check_pool_destroy(1);
    check_pool_destroy(SET_BATCH + 1);

    struct VkPhysicalDevice_T p = {};
    for (unsigned i = 1; i <= 20; i++) {
        p.obj.id = i;
        for (int j = 0; j < 2; j++) {
            VkExtensionProperties *list;
            uint32_t n;
            assert(mvk_device_extensions(&p, &list, &n) == VK_SUCCESS && n == 1 && list->specVersion == i);
            VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 out = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
            vkGetPhysicalDeviceMemoryProperties2(&p, &out);
            assert(b.heapUsage[0] == i);
        }
        free_physical_cache(p.cache);
        p.cache = nullptr;
    }
    assert(extensions == 20 && budgets == 20);
    puts("u3-vulkan-1-sync-host: PASS (descriptor pool id reuse, extension and budget cache lifetime)");
}
