/* Linux KVM mappings of host-visible local Vulkan memory. */
#include "../gpu/gpu.h"
#include "../vulkan/mvk_host.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define VRAM_CHUNK (2ull << 30)
#define VRAM_BLOCKS_MAX 4096u

_Static_assert(sizeof(MimeBootInfo) == 4096, "the boot ABI must fit exactly one page");
_Static_assert(MIME_WINDOW_VRAM_SIZE % VRAM_CHUNK == 0, "whole VRAM slots");

/* A reservation belongs to the kernel connection that made it. The device can
 * disappear before the guest releases its view, or the view can go first. */
typedef struct VramBlock {
    uint64_t pa, size, usable; /* the reservation includes padding, descriptor writes cannot */
    uint32_t owner;
    MvkConnection *placed;
    VkDeviceMemory memory;
    bool released;
} VramBlock;

/* All members, including links through the enabled devices, are under window_lock. */
typedef struct MimeVram {
    MvkConnection *devices;
    uint32_t slots[MIME_WINDOW_VRAM_SIZE / VRAM_CHUNK];
    uint32_t registered, count;
    bool split, quarantined;
    VramBlock blocks[]; /* sorted by guest address, only allocated for the split window */
} MimeVram;

/* The first file reservation or Vulkan probe fixes the layout under window_lock.
 * A later probe or device failure must never move the boundary. */
uint64_t mime_window_file_size(MimeVm *vm)
{
    if (!vm->vram) {
        const char *opt = getenv("MIME_VK_VRAM");
        bool split = opt && !strcmp(opt, "1");
        size_t bytes = sizeof(MimeVram) + (split ? VRAM_BLOCKS_MAX * sizeof(VramBlock) : 0);
        vm->vram = calloc(1, bytes);
        if (!vm->vram)
            return 0;
        vm->vram->split = split;
    }
    return vm->vram->split ? MIME_WINDOW_VRAM - MIME_WINDOW_BASE : MIME_WINDOW_SIZE;
}

static void *host_of(MimeVm *vm, uint64_t pa)
{
    return vm->window_host + (pa - MIME_WINDOW_BASE);
}

static bool anonymous(void *host, uint64_t size, int protection)
{
    return mmap(host, size, protection, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == host;
}

static VramBlock *find_block(MimeVram *v, uint64_t pa)
{
    for (uint32_t i = 0; i < v->count; i++)
        if (v->blocks[i].pa == pa)
            return &v->blocks[i];
    return nullptr;
}

static void remove_block(MimeVram *v, VramBlock *b)
{
    size_t at = (size_t)(b - v->blocks);
    memmove(b, b + 1, (v->count - at - 1) * sizeof(*b));
    v->blocks[--v->count] = (VramBlock){};
}

static void unregister_to(MimeVm *vm, uint32_t keep)
{
    MimeVram *v = vm->vram;
    while (v->registered > keep) {
        uint32_t i = v->registered - 1;
        uint64_t pa = MIME_WINDOW_VRAM + i * VRAM_CHUNK;
        /* Never recycle a slot which KVM still owns. */
        if (!mime_kvm_set_slot(vm, v->slots[i], pa, 0, nullptr, false)) {
            mime_vm_request_stop(vm, 1);
            return;
        }
        mime_kvm_free_slot(vm, v->slots[i]);
        v->slots[i] = 0;
        v->registered--;
    }
}

/* Keep the device, blocks and reservation alive until process exit. Even
 * teardown must not unmap an address whose ownership is uncertain. */
static void quarantine(MimeVm *vm)
{
    vm->vram->quarantined = true;
    mime_error("cannot safely restore VRAM window, stopping the VM");
    mime_vm_request_stop(vm, 1);
    unregister_to(vm, 0);
}

/* A failed fixed mapping may have left a hole. Only reclaim an empty span,
 * never replace or mprotect whatever might now occupy that address. */
static bool recover_hole(MimeVm *vm, uint64_t pa, uint64_t size)
{
    void *host = host_of(vm, pa);
    void *p = mmap(host, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == host)
        return true;
    if (p != MAP_FAILED) /* older kernel ignored MAP_FIXED_NOREPLACE */
        munmap(p, size);
    quarantine(vm);
    return false;
}

/* Publish the block only after both the new slots and its backing exist. */
static bool register_block(MimeVm *vm, uint64_t pa, uint64_t size)
{
    MimeVram *v = vm->vram;
    uint32_t before = v->registered;
    while (MIME_WINDOW_VRAM + v->registered * VRAM_CHUNK < pa + size) {
        uint64_t start = MIME_WINDOW_VRAM + v->registered * VRAM_CHUNK;
        uint32_t slot = mime_kvm_alloc_slot(vm);
        if (!mime_kvm_set_slot(vm, slot, start, VRAM_CHUNK, host_of(vm, start), false)) {
            mime_kvm_free_slot(vm, slot);
            unregister_to(vm, before);
            return false;
        }
        v->slots[v->registered++] = slot;
    }
    if (anonymous(host_of(vm, pa), size, PROT_READ | PROT_WRITE))
        return true;

    if (recover_hole(vm, pa, size))
        unregister_to(vm, before);
    return false;
}

void mvk_vram_enable(MvkConnection *c, uint32_t types)
{
    MimeVm *vm = c->vm;
    if (!vm || !types || !c->fn.vkMapMemory2 || !c->fn.vkUnmapMemory2 || !c->fn.vkUnmapMemory)
        return;
    pthread_mutex_lock(&vm->window_lock);
    if (mime_window_file_size(vm) == MIME_WINDOW_VRAM - MIME_WINDOW_BASE && !vm->vram->quarantined && !c->vram_types) {
        c->vram_types = types;
        c->vram_failed = false;
        c->vram_next = vm->vram->devices;
        vm->vram->devices = c;
    }
    pthread_mutex_unlock(&vm->window_lock);
}

uint64_t mime_vk_reserve(MimeVm *vm, uint64_t size, uint64_t connection, uint64_t *pa)
{
    if (!pa || !size || size % MIME_WINDOW_ALIGN || size > MIME_WINDOW_VRAM_SIZE)
        return MIME_HC_STATUS_INVALID;

    uint64_t status = MIME_HC_STATUS_UNSUPPORTED;
    pthread_mutex_lock(&vm->window_lock);
    MimeVram *v = vm->vram;
    MvkConnection *c = v ? v->devices : nullptr;
    while (c && c->index != connection)
        c = c->vram_next;
    if (c && !v->quarantined && !c->vram_failed && !__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE)) {
        status = MIME_HC_STATUS_NO_MEMORY;
        uint64_t at = MIME_WINDOW_VRAM;
        uint32_t i = 0;
        while (i < v->count && at + size > v->blocks[i].pa) {
            at = v->blocks[i].pa + v->blocks[i].size;
            i++;
        }
        if (v->count < VRAM_BLOCKS_MAX && at + size <= MIME_WINDOW_VRAM + MIME_WINDOW_VRAM_SIZE &&
            mime_window_reserve(vm) && register_block(vm, at, size)) {
            memmove(&v->blocks[i + 1], &v->blocks[i], (v->count - i) * sizeof(*v->blocks));
            v->blocks[i] = (VramBlock){.pa = at, .size = size, .owner = c->index};
            v->count++;
            *pa = at;
            status = MIME_HC_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&vm->window_lock);
    return status;
}

uint64_t mime_vk_release(MimeVm *vm, uint64_t pa, uint64_t connection)
{
    pthread_mutex_lock(&vm->window_lock);
    VramBlock *b = vm->vram ? find_block(vm->vram, pa) : nullptr;
    bool found = b && b->owner == connection && !b->released;
    if (found) {
        b->released = true;
        if (!b->placed)
            remove_block(vm->vram, b);
    }
    pthread_mutex_unlock(&vm->window_lock);
    return found ? MIME_HC_STATUS_OK : MIME_HC_STATUS_INVALID;
}

static bool map_at(VkDevice device, VkDeviceMemory memory, void *address, PFN_vkMapMemory2 map,
                   PFN_vkUnmapMemory unmap)
{
    VkMemoryMapPlacedInfoEXT place = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, nullptr, address};
    VkMemoryMapInfo info = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO, &place, VK_MEMORY_MAP_PLACED_BIT_EXT,
                            memory, 0, VK_WHOLE_SIZE};
    void *actual = nullptr;
    if (map(device, &info, &actual) != VK_SUCCESS)
        return false;
    if (actual == address)
        return true;
    unmap(device, memory);
    return false;
}

static bool unmap_reserved(VkDevice device, VkDeviceMemory memory, PFN_vkUnmapMemory2 unmap)
{
    VkMemoryUnmapInfo info = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO, nullptr, VK_MEMORY_UNMAP_RESERVE_BIT_EXT, memory};
    return unmap(device, &info) == VK_SUCCESS;
}

/* Check the enabled device dispatch and a real aligned map/unmap before
 * advertising a type. This temporary mapping never enters the guest window. */
bool mvk_vram_probe(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, uint32_t type)
{
    PFN_vkMapMemory2 map = (PFN_vkMapMemory2)gdpa(device, "vkMapMemory2");
    PFN_vkUnmapMemory2 unmap = (PFN_vkUnmapMemory2)gdpa(device, "vkUnmapMemory2");
    if (!map)
        map = (PFN_vkMapMemory2)gdpa(device, "vkMapMemory2KHR");
    if (!unmap)
        unmap = (PFN_vkUnmapMemory2)gdpa(device, "vkUnmapMemory2KHR");
    PFN_vkUnmapMemory plain = (PFN_vkUnmapMemory)gdpa(device, "vkUnmapMemory");
    PFN_vkAllocateMemory allocate = (PFN_vkAllocateMemory)gdpa(device, "vkAllocateMemory");
    PFN_vkFreeMemory release = (PFN_vkFreeMemory)gdpa(device, "vkFreeMemory");
    if (!map || !unmap || !plain || !allocate || !release)
        return false;
    VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, MIME_WINDOW_ALIGN, type};
    VkDeviceMemory memory;
    if (allocate(device, &info, nullptr, &memory) != VK_SUCCESS)
        return false;
    size_t length = 2 * MIME_WINDOW_ALIGN;
    void *base = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    bool ok = false;
    if (base != MAP_FAILED) {
        void *address = (void *)MIME_ALIGN_UP((uintptr_t)base, MIME_WINDOW_ALIGN);
        if (map_at(device, memory, address, map, plain)) {
            ok = unmap_reserved(device, memory, unmap);
            if (!ok)
                plain(device, memory);
        }
        /* Only a successful reserved unmap guarantees we still own the
         * middle. Plain unmap may have handed it to another thread. */
        size_t prefix = (uintptr_t)address - (uintptr_t)base;
        size_t suffix = length - prefix - MIME_WINDOW_ALIGN;
        if (prefix)
            munmap(base, prefix);
        if (ok)
            munmap(address, MIME_WINDOW_ALIGN);
        if (suffix)
            munmap((uint8_t *)address + MIME_WINDOW_ALIGN, suffix);
    }
    release(device, memory, nullptr);
    return ok;
}

bool mvk_vram_place(MvkConnection *c, uint64_t pa, uint64_t size, VkDeviceMemory memory)
{
    MimeVm *vm = c->vm;
    uint64_t span = MIME_ALIGN_UP(size, MIME_WINDOW_ALIGN);
    bool placed = false;
    pthread_mutex_lock(&vm->window_lock);
    VramBlock *b = vm->vram ? find_block(vm->vram, pa) : nullptr;
    if (c->vram_types && b && !vm->vram->quarantined && !c->vram_failed && b->owner == c->index &&
        !b->released && !b->placed && memory && size && size <= b->size && b->size == span) {
        placed = map_at(c->device, memory, host_of(vm, pa), c->fn.vkMapMemory2, c->fn.vkUnmapMemory);
        if (placed) {
            b->placed = c;
            b->memory = memory;
            b->usable = size;
        } else {
            c->vram_failed = true;
            recover_hole(vm, b->pa, b->size);
        }
    }
    pthread_mutex_unlock(&vm->window_lock);
    if (placed)
        mime_window_prefault(vm, pa, span);
    return placed;
}

static bool unplace_locked(MimeVm *vm, VramBlock *b)
{
    MvkConnection *c = b->placed;
    if (!unmap_reserved(c->device, b->memory, c->fn.vkUnmapMemory2)) {
        /* The driver still owns a live mapping. Never plain-unmap or free it. */
        c->vram_failed = true;
        quarantine(vm);
        return false;
    }
    /* The reserved unmap retained ownership. A guest view may still exist. */
    if (!anonymous(host_of(vm, b->pa), b->size, PROT_READ | PROT_WRITE) && !recover_hole(vm, b->pa, b->size))
        return false;
    b->usable = 0;
    b->placed = nullptr;
    b->memory = VK_NULL_HANDLE;
    if (b->released)
        remove_block(vm->vram, b);
    return true;
}

bool mvk_vram_unplace(MvkConnection *c, VkDeviceMemory memory)
{
    MimeVm *vm = c->vm;
    pthread_mutex_lock(&vm->window_lock);
    MimeVram *v = vm->vram;
    bool ok = v && !v->quarantined;
    for (uint32_t i = 0; ok && i < v->count; i++) {
        VramBlock *b = &v->blocks[i];
        if (b->placed == c && b->memory == memory) {
            ok = unplace_locked(vm, b);
            break;
        }
    }
    pthread_mutex_unlock(&vm->window_lock);
    return ok;
}

/* Called with the device idle, before destroying leftover allocations. */
static bool disable_locked(MvkConnection *c)
{
    MimeVram *v = c->vm->vram;
    if (!v || v->quarantined)
        return false;
    for (uint32_t i = v->count; i > 0; i--) {
        VramBlock *b = &v->blocks[i - 1];
        if (b->placed == c && !unplace_locked(c->vm, b))
            return false;
    }
    MvkConnection **link = &v->devices;
    while (*link && *link != c)
        link = &(*link)->vram_next;
    if (*link)
        *link = c->vram_next;
    c->vram_next = nullptr;
    c->vram_types = 0;
    return true;
}

bool mvk_vram_disable(MvkConnection *c)
{
    pthread_mutex_lock(&c->vm->window_lock);
    bool ok = !c->vram_types || disable_locked(c);
    pthread_mutex_unlock(&c->vm->window_lock);
    return ok;
}

/* After device teardown and before reusing a connection id, reap reservations
 * left by an interrupted guest, including ones which were never placed. */
void mvk_vram_close(MvkConnection *c)
{
    pthread_mutex_lock(&c->vm->window_lock);
    MimeVram *v = c->vm->vram;
    for (uint32_t i = v ? v->count : 0; i > 0; i--) {
        VramBlock *b = &v->blocks[i - 1];
        if (b->owner == c->index && !b->placed)
            remove_block(v, b);
    }
    pthread_mutex_unlock(&c->vm->window_lock);
}

bool mvk_vram_write(MvkConnection *c, uint64_t pa, const void *data, size_t size)
{
    if (!data || !size)
        return false;
    MimeVm *vm = c->vm;
    bool written = false;
    pthread_mutex_lock(&vm->window_lock);
    MimeVram *v = vm->vram;
    for (uint32_t i = 0; v && !v->quarantined && i < v->count; i++) {
        const VramBlock *b = &v->blocks[i];
        if (b->placed != c || !b->memory || b->released || pa < b->pa)
            continue;
        uint64_t offset = pa - b->pa;
        if (offset >= b->usable || size > b->usable - offset)
            continue;
        memcpy(host_of(vm, pa), data, size);
        /* Order even write-combined stores before the completion reply. */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        written = true;
        break;
    }
    pthread_mutex_unlock(&vm->window_lock);
    return written;
}

/* mime_vm_destroy -> mime_fs_close_all -> mime_window_unmap_all holds window_lock. */
void mime_vram_destroy(MimeVm *vm)
{
    MimeVram *v = vm->vram;
    if (!v)
        return;
    while (v->devices && !v->quarantined)
        if (!disable_locked(v->devices))
            break;
    unregister_to(vm, 0);
    if (v->quarantined || v->registered)
        return;
    if (vm->window_host && v->split) {
        if (!vm->window_registered) {
            munmap(vm->window_host, MIME_WINDOW_SIZE);
            vm->window_host = nullptr;
        } else {
            munmap(host_of(vm, MIME_WINDOW_VRAM), MIME_WINDOW_VRAM_SIZE);
        }
    }
    free(v);
    vm->vram = nullptr;
}
