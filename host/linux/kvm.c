/*
 * x64 KVM backend with split irqchip. local APICs, timers, IPIs and HLT never leave the kernel. host interrupts use
 * an irqfd routed as MSI; port-write hypercalls exchange registers through kvm_run.
 */
#include "../vmm/vmm.h"
#include "../vmm/pci.h"

#include "../rom.h"
#include "../audio/audio.h"
#include "../camera/camera.h"
#include "../codec.h"
#include "../gpu/gpu.h"
#include "../identity.h"
#include "../microcode.h"

#include <errno.h>
#include <sched.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <linux/kvm.h>
#include <poll.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#include <x86intrin.h>

#define KICK_SIGNAL SIGUSR2

/* newer kvm reports a triple fault before the processor state is reset. */
#ifndef KVM_EXIT_TRIPLE_FAULT
#define KVM_EXIT_TRIPLE_FAULT 18
#endif
#define IRQ_GSI 24 /* past the routes KVM keeps for a userspace ioapic, which mime has none of. */
#define MSR_IA32_TSC 0x10

#define CR0_PE (1ull << 0)
#define CR0_MP (1ull << 1)
#define CR0_ET (1ull << 4)
#define CR0_NE (1ull << 5)
#define CR0_WP (1ull << 16)
#define CR0_PG (1ull << 31)
#define CR4_PAE (1ull << 5)
#define CR4_OSFXSR (1ull << 9)
#define CR4_OSXMMEXCPT (1ull << 10)
#define EFER_SCE (1ull << 0)
#define EFER_LME (1ull << 8)
#define EFER_LMA (1ull << 10)
#define EFER_NXE (1ull << 11)

enum {
    SLOT_RAM = 0,
    SLOT_ROM = 1,
    SLOT_FIRST_WINDOW = 2,
};

static int g_vcpu_mmap_size;
static struct kvm_cpuid2 *g_cpuid;
static uint32_t g_cpuid_room;
static bool g_intel;
static bool g_xapic;
static bool g_mwaitx;
static volatile bool g_dump_requested;
static volatile bool g_profiling;
static int g_prefault_fd = -1;
static pthread_mutex_t g_prefault_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_prefault_supported;
static void profile_sample(MimeVcpu *vcpu);

void mime_host_volume_label(char *out, size_t size)
{
    mime_strlcpy(out, "Data", size);
}

void mime_host_wait_word(uint32_t *word, uint32_t value, uint64_t timeout_ns)
{
    struct timespec ts = {(time_t)(timeout_ns / 1000000000u), (long)(timeout_ns % 1000000000u)};
    syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, value, &ts, nullptr, 0);
}

void mime_host_wake_word(uint32_t *word)
{
    syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, INT32_MAX, nullptr, nullptr, 0);
}

void mime_host_wake_word_one(uint32_t *word)
{
    syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

/*
 * the guest can use a bounded share of free swap for commit peaks. the host backs pages on demand, the guest asks
 * for each new host block with MIME_HC_MEM_GRANT, which keeps a floor for the desktop, and free pages go back through
 * MIME_HC_MEM_REPORT.
 */
uint64_t mime_vm_default_ram(void)
{
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    if (pages <= 0 || page <= 0)
        return MIME_VMM_FALLBACK_RAM;
    uint64_t mem = (uint64_t)pages * (uint64_t)page;
    struct sysinfo info;
    if (sysinfo(&info) == 0) {
        uint64_t free_swap = (uint64_t)info.freeswap * info.mem_unit;
        mem += MIME_MIN(MIME_MIN(free_swap, mem) / 4, 3ull << 30);
    }
    return MIME_ALIGN_DOWN(MIME_MIN(mem, MIME_VMM_MAX_RAM), 2ull << 20);
}

/* every processor the machine may run on, up to the 64 of the guest's one processor group. */
static uint32_t host_cpu_count(void)
{
    cpu_set_t set;
    long n = sched_getaffinity(0, sizeof(set), &set) == 0 ? CPU_COUNT(&set) : sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1)
        n = 1;
    return (uint32_t)MIME_MIN((uint64_t)n, MIME_VMM_MAX_VCPUS);
}

/* checks whether transparent huge pages are always enabled or enabled on request. */
static bool transparent_huge_pages(MimeVm *vm)
{
    char mode[128] = {};
    FILE *f = fopen("/sys/kernel/mm/transparent_hugepage/enabled", "r");
    if (f) {
        if (!fgets(mode, sizeof(mode), f))
            mode[0] = 0;
        fclose(f);
    }
    return strstr(mode, "[always]") || (vm->huge_pages && strstr(mode, "[madvise]"));
}

/* host swap substitutes for a guest paging file. */
static uint64_t host_swap_size(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f)
        return 0;
    char line[128];
    unsigned long long kb = 0;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "SwapTotal: %llu kB", &kb) == 1)
            break;
    fclose(f);
    return (uint64_t)kb * 1024;
}

static bool set_slot(MimeVm *vm, uint32_t slot, uint64_t ipa, uint64_t size, void *host, bool readonly)
{
    struct kvm_userspace_memory_region region = {
        .slot = slot,
        .flags = readonly ? KVM_MEM_READONLY : 0,
        .guest_phys_addr = ipa,
        .memory_size = size,
        .userspace_addr = (uint64_t)(uintptr_t)host,
    };
    if (ioctl(vm->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) != 0) {
        mime_error("cannot map guest memory at %#llx (%llu bytes): %s", (unsigned long long)ipa,
                   (unsigned long long)size, strerror(errno));
        return false;
    }
    return true;
}

uint32_t mime_kvm_alloc_slot(MimeVm *vm)
{
    if (vm->free_slot_count)
        return vm->free_slots[--vm->free_slot_count];
    return vm->next_slot++;
}

void mime_kvm_free_slot(MimeVm *vm, uint32_t slot)
{
    if (vm->free_slot_count < MIME_VMM_MAX_WINDOWS)
        vm->free_slots[vm->free_slot_count++] = slot;
}

bool mime_kvm_set_slot(MimeVm *vm, uint32_t slot, uint64_t ipa, uint64_t size, void *host, bool readonly)
{
    return set_slot(vm, slot, ipa, size, host, readonly);
}

static void set_leaf(uint32_t function, uint32_t index, bool indexed, uint32_t eax, uint32_t ebx, uint32_t ecx,
                     uint32_t edx)
{
    struct kvm_cpuid_entry2 *e = nullptr;
    for (uint32_t i = 0; i < g_cpuid->nent && !e; i++)
        if (g_cpuid->entries[i].function == function && g_cpuid->entries[i].index == index)
            e = &g_cpuid->entries[i];
    if (!e) {
        if (g_cpuid->nent >= g_cpuid_room)
            return;
        e = &g_cpuid->entries[g_cpuid->nent++];
    }
    *e = (struct kvm_cpuid_entry2){.function = function, .index = index,
                                   .flags = indexed ? KVM_CPUID_FLAG_SIGNIFCANT_INDEX : 0,
                                   .eax = eax, .ebx = ebx, .ecx = ecx, .edx = edx};
}

static void host_cpuid(uint32_t function, uint32_t index, uint32_t out[4])
{
    __asm__ volatile("cpuid" : "=a"(out[0]), "=b"(out[1]), "=c"(out[2]), "=d"(out[3]) : "a"(function), "c"(index));
}

/*
 * amd's avic runs the reads and writes of the local apic in the guest, with no exit for an end of interrupt or an
 * ipi to a running processor. it does so for the msrs of x2apic mode only on processors with x2avic, zen 4 and
 * later: before those the guest is left in xapic mode, whose registers are memory. without avic that memory is
 * emulated an instruction at a time and x2apic is the cheaper one.
 */
static bool host_wants_xapic(uint32_t vcpu_count)
{
    char on = 'N';
    int fd = open("/sys/module/kvm_amd/parameters/avic", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, &on, 1);
    close(fd);
    if (n != 1 || (on != 'Y' && on != '1'))
        return false;
    uint32_t host[4];
    host_cpuid(0x80000000, 0, host);
    if (host[0] < 0x8000000A)
        return false;
    host_cpuid(0x8000000A, 0, host);
    /* an xapic id is eight bits and 255 names every processor. */
    return (host[3] & (1u << 13)) && !(host[3] & (1u << 18)) && vcpu_count <= 255;
}

/*
 * mwait run by the guest itself: an idle processor that waits in it is woken by a write of another one with no
 * exit on either side, where a halt costs both an exit and the wait for a thread of the host. only mwaitx ends
 * such a wait by a timer of its own, so the guest is told of that one alone. on dedicated vcpus pause exits are
 * closed too, as a spin loop would otherwise leave the guest on every iteration. it must be asked for before
 * the first vcpu exists.
 */
static bool configure_disabled_exits(MimeVm *vm, bool want_mwait)
{
    int exits = ioctl(vm->vm_fd, KVM_CHECK_EXTENSION, KVM_CAP_X86_DISABLE_EXITS);
    if (exits <= 0)
        return false;
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    const char *pin_env = getenv("MIME_PIN_VCPUS");
    bool dedicated = (pin_env && pin_env[0] == '1') || (online > 0 && vm->vcpu_count <= (uint32_t)online);
    uint64_t mask = 0;
    if (want_mwait && (exits & KVM_X86_DISABLE_EXITS_MWAIT))
        mask |= KVM_X86_DISABLE_EXITS_MWAIT;
    if (dedicated && (exits & KVM_X86_DISABLE_EXITS_PAUSE))
        mask |= KVM_X86_DISABLE_EXITS_PAUSE;
    if (!mask)
        return false;
    struct kvm_enable_cap cap = {.cap = KVM_CAP_X86_DISABLE_EXITS, .args = {mask}};
    if (ioctl(vm->vm_fd, KVM_ENABLE_CAP, &cap) == 0)
        return (mask & KVM_X86_DISABLE_EXITS_MWAIT) != 0;
    if ((mask & KVM_X86_DISABLE_EXITS_MWAIT) && (mask & KVM_X86_DISABLE_EXITS_PAUSE)) {
        cap.args[0] = KVM_X86_DISABLE_EXITS_MWAIT;
        if (ioctl(vm->vm_fd, KVM_ENABLE_CAP, &cap) == 0)
            return true;
        cap.args[0] = KVM_X86_DISABLE_EXITS_PAUSE;
        (void)ioctl(vm->vm_fd, KVM_ENABLE_CAP, &cap);
    }
    return false;
}

static bool guest_runs_mwaitx(MimeVm *vm)
{
    uint32_t host[4];
    bool has_mwaitx = false;
    host_cpuid(0x80000000, 0, host);
    if (host[0] >= 0x80000001) {
        host_cpuid(0x80000001, 0, host);
        has_mwaitx = (host[2] & (1u << 29)) != 0;
    }
    bool has_mwait = has_mwaitx;
    if (!has_mwait) {
        host_cpuid(1, 0, host);
        has_mwait = (host[2] & (1u << 3)) != 0;
    }
    bool enabled = configure_disabled_exits(vm, has_mwait);
    return has_mwaitx && enabled;
}

/* kvm leaves the brand string to the machine when it has the leaves; without them the guest would read zeros. */
static void brand_leaves(void)
{
    uint32_t host[4];
    for (uint32_t leaf = 0x80000002; leaf <= 0x80000004; leaf++) {
        host_cpuid(leaf, 0, host);
        set_leaf(leaf, 0, false, host[0], host[1], host[2], host[3]);
    }
}

/*
 * the host's processor as kvm runs it for a guest: its vendor, family, model, brand and the features kvm passes. the
 * leaves kvm empties or fills its own way answer as the host answers them.
 */
static bool load_cpuid(MimeVm *vm, bool filter_pv_msrs)
{
    int n = 256;
    for (;;) {
        g_cpuid = calloc(1, sizeof(*g_cpuid) + (size_t)n * sizeof(struct kvm_cpuid_entry2));
        if (!g_cpuid) {
            mime_error("cannot allocate KVM CPUID table");
            return false;
        }
        g_cpuid->nent = (uint32_t)n;
        if (ioctl(vm->kvm_fd, KVM_GET_SUPPORTED_CPUID, g_cpuid) == 0)
            break;
        free(g_cpuid);
        g_cpuid = nullptr;
        if (errno != E2BIG || n > 4096) {
            mime_error("KVM_GET_SUPPORTED_CPUID failed: %s", strerror(errno));
            return false;
        }
        n *= 2;
    }
    g_cpuid_room = (uint32_t)n;
    const MimeHardwareProfile *model = mime_hardware_profile();
    bool intel = !model || !model->cpu_vendor || !strcmp(model->cpu_vendor, "GenuineIntel");
    g_intel = intel;
    uint32_t host[4];
    uint32_t out = 0;
    for (uint32_t i = 0; i < g_cpuid->nent; i++) {
        struct kvm_cpuid_entry2 *e = &g_cpuid->entries[i];
        /* kvm's own leaves go, and with them the hypervisor bit of leaf 1: the host shows neither. */
        if (filter_pv_msrs && e->function >= 0x40000000 && e->function < 0x40010000)
            continue;
        /* an intel processor has no amd-only leaves, bits or svm. */
        if (intel && (e->function == 0x8000000A || (e->function >= 0x8000001E && e->function <= 0x80000022)))
            continue;
        if (intel && e->function == 0x80000000) {
            host_cpuid(0x80000000, 0, host);
            e->eax = host[0];
        }
        if (e->function == 1) {
            host_cpuid(1, 0, host);
            if (filter_pv_msrs)
                e->ecx &= ~(1u << 31);
            e->ecx |= 1u << 21; /* x2apic */
            /* KVM can supply a deadline timer even without a physical deadline MSR. */
            if (ioctl(vm->kvm_fd, KVM_CHECK_EXTENSION, KVM_CAP_TSC_DEADLINE_TIMER) > 0)
                e->ecx |= 1u << 24;
            else
                e->ecx &= ~(1u << 24);
            /* a multi-thread package keeps HTT and MONITOR as the host processor reports them; kvm's supported set
               clears both, which leaves an impossible single-thread multi-core cpu otherwise. */
            e->edx |= host[3] & (1u << 28);
            e->ecx |= host[2] & (1u << 3);
        }
        if (e->function == 6 && !e->index && (e->ecx & 1u)) {
            /* KVM advertises hardware feedback only when it can serve the counter MSRs. */
            host_cpuid(6, 0, host);
            e->ecx &= ~1u | (host[2] & 1u);
        }
        if (e->function == 7) {
            /* kvm emulates features of its own, umip on this processor: the guest has none the host lacks. */
            host_cpuid(7, e->index, host);
            if (e->index == 0)
                e->eax = e->eax < host[0] ? e->eax : host[0];
            else
                e->eax &= host[0];
            e->ebx &= host[1];
            e->ecx &= host[2];
            e->edx &= host[3];
        }
        if (intel && (e->function == 5 || e->function == 0x15 || e->function == 0x16)) {
            /* the monitor, TSC and frequency leaves, which a real intel processor answers and kvm zeros here. */
            host_cpuid(e->function, 0, host);
            e->eax = host[0];
            e->ebx = host[1];
            e->ecx = host[2];
            e->edx = host[3];
        }
        if (intel && e->function == 0x80000001) {
            e->ecx &= ~((1u << 2) | (1u << 6) | (1u << 7) | (1u << 22)); /* svm, sse4a, misalignsse, topology extensions. */
            e->edx &= ~((1u << 22) | (1u << 30) | (1u << 31));           /* mmxext, 3dnowext, 3dnow. */
        }
        if (intel && e->function == 0x80000008) {
            /* kvm adds the guest's address width and amd's names of the speculation controls, which no intel
               processor reports. */
            host_cpuid(0x80000008, 0, host);
            e->eax &= 0xFF00FFFF;
            e->ebx &= host[1];
        }
        g_cpuid->entries[out++] = *e;
    }
    g_cpuid->nent = out;
    /* kvm leaves the topology leaf empty. the host's levels stand: the apic id of a guest processor is its index,
       and the thread and core widths of the host split those the way they split the host's own. */
    if (intel)
        for (uint32_t level = 0; level < 4; level++) {
            host_cpuid(0xB, level, host);
            set_leaf(0xB, level, true, host[0], host[1], host[2], 0);
            if (!(host[1] & 0xFFFF))
                break;
        }
    brand_leaves();
    mime_info("processor: %s (%s), KVM paravirtual interfaces %s", model ? model->cpu_name : "unknown",
              model ? model->cpu_vendor : "unknown", filter_pv_msrs ? "filtered" : "available");
    return true;
}

static bool cpuid_has(uint32_t function, int reg, int bit)
{
    for (uint32_t i = 0; i < g_cpuid->nent; i++) {
        const struct kvm_cpuid_entry2 *e = &g_cpuid->entries[i];
        if (e->function == function && e->index == 0) {
            uint32_t v = reg == 0 ? e->eax : reg == 1 ? e->ebx : reg == 2 ? e->ecx : e->edx;
            return (v >> bit) & 1;
        }
    }
    return false;
}

static void on_kick(int sig)
{
    (void)sig;
}

/* the host's interrupt reaches processor 0 at MIME_X64_IRQ_VECTOR, from an eventfd any thread can write. */
static bool create_irq(MimeVm *vm)
{
    struct kvm_irq_routing *r = calloc(1, sizeof(*r) + sizeof(struct kvm_irq_routing_entry));
    if (!r) {
        mime_error("cannot allocate KVM IRQ routing table");
        return false;
    }
    r->nr = 1;
    r->entries[0].gsi = IRQ_GSI;
    r->entries[0].type = KVM_IRQ_ROUTING_MSI;
    r->entries[0].u.msi.address_lo = 0xFEE00000u;
    r->entries[0].u.msi.data = MIME_X64_IRQ_VECTOR;
    int result = ioctl(vm->vm_fd, KVM_SET_GSI_ROUTING, r);
    free(r);
    if (result != 0) {
        mime_error("KVM_SET_GSI_ROUTING failed: %s", strerror(errno));
        return false;
    }
    vm->irq_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    struct kvm_irqfd irqfd = {.fd = (uint32_t)vm->irq_fd, .gsi = IRQ_GSI};
    if (vm->irq_fd < 0 || ioctl(vm->vm_fd, KVM_IRQFD, &irqfd) != 0) {
        mime_error("KVM_IRQFD failed: %s", strerror(errno));
        return false;
    }
    return true;
}

bool mime_vm_create(MimeVm *vm, const MimePaths *paths, uint64_t ram_size)
{
    memset(vm, 0, sizeof(*vm));
    vm->paths = paths;
    vm->ram_size = ram_size;
    vm->vcpu_count = host_cpu_count();
    vm->kvm_fd = vm->vm_fd = vm->irq_fd = -1;
    vm->next_slot = SLOT_FIRST_WINDOW;
    pthread_mutex_init(&vm->lock, nullptr);
    pthread_cond_init(&vm->vcpu_cond, nullptr);
    pthread_mutex_init(&vm->fs_lock, nullptr);
    pthread_mutex_init(&vm->window_lock, nullptr);

    vm->kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (vm->kvm_fd < 0) {
        mime_error("cannot open /dev/kvm: %s; is kvm enabled and are you in the kvm group?", strerror(errno));
        return false;
    }
    if (ioctl(vm->kvm_fd, KVM_GET_API_VERSION, 0) != KVM_API_VERSION) {
        mime_error("unsupported kvm api version");
        return false;
    }
    g_vcpu_mmap_size = ioctl(vm->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    vm->vm_fd = ioctl(vm->kvm_fd, KVM_CREATE_VM, 0);
    if (vm->vm_fd < 0 || g_vcpu_mmap_size <= 0) {
        mime_error("KVM_CREATE_VM failed: %s", strerror(errno));
        return false;
    }
    int max_vcpus = ioctl(vm->kvm_fd, KVM_CHECK_EXTENSION, KVM_CAP_MAX_VCPUS);
    if (max_vcpus > 0 && vm->vcpu_count > (uint32_t)max_vcpus)
        vm->vcpu_count = (uint32_t)max_vcpus;
    if (!ioctl(vm->kvm_fd, KVM_CHECK_EXTENSION, KVM_CAP_SYNC_REGS)) {
        mime_error("kvm lacks KVM_CAP_SYNC_REGS");
        return false;
    }
    /* intel needs these pages for its real mode emulation, unused by a guest starting in long mode. */
    ioctl(vm->vm_fd, KVM_SET_TSS_ADDR, 0xFFFBD000ul);
    uint64_t identity = 0xFFFBC000ull;
    ioctl(vm->vm_fd, KVM_SET_IDENTITY_MAP_ADDR, &identity);
    struct kvm_enable_cap split = {.cap = KVM_CAP_SPLIT_IRQCHIP, .args = {IRQ_GSI}};
    if (ioctl(vm->vm_fd, KVM_ENABLE_CAP, &split) != 0) {
        mime_error("kvm cannot keep the local apics in the kernel: %s", strerror(errno));
        return false;
    }
    struct kvm_enable_cap triple = {.cap = KVM_CAP_X86_TRIPLE_FAULT_EVENT};
    vm->triple_event = ioctl(vm->vm_fd, KVM_ENABLE_CAP, &triple) == 0;
    if (!vm->triple_event)
        mime_error("kvm cannot report the state of a triple fault: %s", strerror(errno));
    g_xapic = host_wants_xapic(vm->vcpu_count);
    g_mwaitx = guest_runs_mwaitx(vm);
    bool filter_pv_msrs = false;
#if defined(KVM_CAP_X86_MSR_FILTER) && defined(KVM_X86_SET_MSR_FILTER)
    /* This CPUID profile suppresses the paravirtual interfaces. Use KVM's native
     * #GP path for their MSRs when supported; no userspace MSR exits are enabled. */
    if (ioctl(vm->vm_fd, KVM_CHECK_EXTENSION, KVM_CAP_X86_MSR_FILTER) > 0) {
        static uint8_t denied[0x200 / 8];
        struct kvm_msr_filter filter = {
            .flags = KVM_MSR_FILTER_DEFAULT_ALLOW,
            .ranges = {
                {.flags = KVM_MSR_FILTER_READ | KVM_MSR_FILTER_WRITE, .base = 0x40000000u,
                 .nmsrs = 0x200, .bitmap = denied},
                {.flags = KVM_MSR_FILTER_READ | KVM_MSR_FILTER_WRITE, .base = 0x4b564d00u,
                 .nmsrs = 0x10, .bitmap = denied},
                {.flags = KVM_MSR_FILTER_READ | KVM_MSR_FILTER_WRITE, .base = 0x11u,
                 .nmsrs = 2, .bitmap = denied},
            },
        };
        filter_pv_msrs = ioctl(vm->vm_fd, KVM_X86_SET_MSR_FILTER, &filter) == 0;
        if (!filter_pv_msrs)
            mime_warn("KVM paravirtual MSR filter unavailable: %s", strerror(errno));
    }
#endif
    if (!load_cpuid(vm, filter_pv_msrs))
        return false;
    if (!cpuid_has(0x80000001, 3, 26)) {
        mime_error("the processor has no 1 GiB pages, which the guest's file windows need");
        return false;
    }

    /*
     * reserves uncommitted RAM aligned to 2 MiB, using huge pages where available so guest blocks align with host
     * pages.
     */
    uint64_t align = 2ull << 20;
    uint8_t *raw = mmap(nullptr, ram_size + align, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (raw == MAP_FAILED) {
        mime_error("cannot reserve %llu bytes of guest memory", (unsigned long long)ram_size);
        return false;
    }
    vm->ram = (uint8_t *)MIME_ALIGN_UP((uintptr_t)raw, (uintptr_t)align);
    if (vm->ram != raw)
        munmap(raw, (size_t)(vm->ram - raw));
    munmap(vm->ram + ram_size, (size_t)(raw + align - vm->ram));
    vm->huge_pages = madvise(vm->ram, ram_size, MADV_HUGEPAGE) == 0;
    /* guest memory stays out of core dumps, a crash would otherwise write gigabytes. */
    madvise(vm->ram, ram_size, MADV_DONTDUMP);
    if (!set_slot(vm, SLOT_RAM, MIME_RAM_BASE, ram_size, vm->ram, false))
        return false;

    /* the system files, read only, straight from the executable's pages in the page cache. */
    if (((uintptr_t)mime_rom & 0xFFF) || !set_slot(vm, SLOT_ROM, MIME_ROM_BASE, MIME_ALIGN_UP(mime_rom_size(), 0x1000),
                                                   (void *)mime_rom, true)) {
        mime_error("cannot map the system files");
        return false;
    }
    if (!create_irq(vm))
        return false;

    struct sigaction sa = {.sa_handler = on_kick};
    sigemptyset(&sa.sa_mask);
    sigaction(KICK_SIGNAL, &sa, nullptr);

    if (!mime_vm_init_boot(vm) || !mime_pci_init(vm))
        return false;
    vm->boot->irq_intid = MIME_X64_IRQ_VECTOR;
    vm->boot->memory_block_shift = transparent_huge_pages(vm) ? 21 : 12;
    vm->boot->swap_size = host_swap_size();
    return true;
}

/*
 * returns unused guest pages to the host. no host thread may retain them; GPU and audio close before freeing. KVM
 * drops mappings through the MMU notifier, and subsequent reads return zeros until written.
 */
void mime_vm_discard(MimeVm *vm, uint64_t pa, uint64_t len)
{
    if (madvise(vm->ram + (pa - MIME_RAM_BASE), len, MADV_DONTNEED) != 0)
        mime_error("cannot discard guest memory at 0x%llx", (unsigned long long)pa);
}

bool mime_kvm_prefault(MimeVm *vm, uint64_t gpa, uint64_t size);

/* sparse metadata stays in small pages: one touch would otherwise commit a whole huge page. */
void mime_vm_advise(MimeVm *vm, uint64_t pa, uint64_t len, uint32_t advice)
{
    uint64_t start = MIME_ALIGN_DOWN(pa, (uint64_t)MIME_HOST_PAGE);
    uint64_t end = MIME_ALIGN_UP(pa + len, (uint64_t)MIME_HOST_PAGE);
    uint8_t *host = vm->ram + (start - MIME_RAM_BASE);
    if (advice == MIME_MEM_SPARSE)
        madvise(host, end - start, MADV_NOHUGEPAGE);
#ifdef MADV_POPULATE_WRITE
    else if (advice == MIME_MEM_BULK_WRITE && start == pa && end == pa + len &&
             len && len <= (512u << 10)) {
        /* Populate writable pages first. A read fault can install a shared zero
         * page that faults again when the guest writes the upload. */
        if (madvise(host, len, MADV_POPULATE_WRITE) == 0)
            mime_kvm_prefault(vm, pa, len);
    }
#endif
}

void mime_vm_raise_irq(MimeVm *vm, uint32_t bits)
{
    __atomic_fetch_or(&vm->shared->irq_pending, bits, __ATOMIC_SEQ_CST);
    uint64_t one = 1;
    if (write(vm->irq_fd, &one, sizeof(one)) < 0 && errno != EAGAIN)
        mime_error("cannot raise the guest interrupt: %s", strerror(errno));
}

void *mime_memory_monitor_main(void *arg); /* linux/memory.c */

/* KVM owns one joinable monitor per VM. Only start and stop take this
 * lock, so a second stop cannot pass a join still in progress. */
typedef struct MemoryMonitor {
    MimeVm *vm;
    pthread_t thread;
    struct MemoryMonitor *next;
} MemoryMonitor;

static pthread_mutex_t g_monitor_lock = PTHREAD_MUTEX_INITIALIZER;
static MemoryMonitor *g_monitors;

static MemoryMonitor **monitor_slot(MimeVm *vm)
{
    MemoryMonitor **slot = &g_monitors;
    while (*slot && (*slot)->vm != vm)
        slot = &(*slot)->next;
    return slot;
}

void mime_memory_monitor_start(MimeVm *vm)
{
    pthread_mutex_lock(&g_monitor_lock);
    pthread_mutex_lock(&vm->lock);
    int err = 0;
    if (!vm->stopping && !*monitor_slot(vm)) {
        MemoryMonitor *monitor = malloc(sizeof(*monitor));
        err = monitor ? pthread_create(&monitor->thread, nullptr, mime_memory_monitor_main, vm) : ENOMEM;
        if (!err) {
            monitor->vm = vm;
            monitor->next = g_monitors;
            g_monitors = monitor;
        } else {
            free(monitor);
        }
    }
    pthread_mutex_unlock(&vm->lock);
    pthread_mutex_unlock(&g_monitor_lock);
    if (err)
        mime_warn("cannot start memory monitor: %s", strerror(err));
}

static bool memory_monitor_stop(MimeVm *vm)
{
    pthread_mutex_lock(&g_monitor_lock);
    pthread_mutex_lock(&vm->lock);
    vm->stopping = true;
    pthread_cond_broadcast(&vm->vcpu_cond);
    pthread_mutex_unlock(&vm->lock);

    /* A poll already in progress may still need the window, shared page
     * and IRQ fd. Keep them live until the worker has finished. */
    MemoryMonitor **slot = monitor_slot(vm);
    MemoryMonitor *monitor = *slot;
    int err = 0;
    if (monitor) {
        err = pthread_join(monitor->thread, nullptr);
        if (!err) {
            *slot = monitor->next;
            free(monitor);
        }
    }
    pthread_mutex_unlock(&g_monitor_lock);
    if (err)
        mime_error("cannot join memory monitor: %s", strerror(err));
    return !err;
}

void mime_vm_shutdown(MimeVm *vm)
{
    if (!memory_monitor_stop(vm))
        return;

    /*
     * closes channels left open at power-off before driver teardown; otherwise driver threads may remain blocked on
     * GPU work and crash during process destruction.
     */
    mime_audio_close_all();
    mime_camera_close_all();
    mime_codec_close_all();
    mime_vk_close_all();
    mime_gpu_close_all();
}

void mime_vm_destroy(MimeVm *vm)
{
    if (!memory_monitor_stop(vm))
        return;
    if (!vm->vcpu_count && !vm->ram && !vm->pci && vm->irq_fd < 0 && vm->vm_fd < 0 && vm->kvm_fd < 0)
        return;
    for (uint32_t i = 0; i < vm->vcpu_count; i++) {
        if (vm->vcpus[i].thread)
            pthread_join(vm->vcpus[i].thread, nullptr);
    }
    mime_fs_close_all(vm);
    mime_bluetooth_close(vm);
    mime_net_close_all();
    mime_codec_close_all();
    for (uint32_t i = 0; i < vm->vcpu_count; i++) {
        if (vm->vcpus[i].run)
            munmap(vm->vcpus[i].run, (size_t)g_vcpu_mmap_size);
        if (vm->vcpus[i].fd > 0)
            close(vm->vcpus[i].fd);
    }
    vm->vcpu_count = 0;
    pthread_mutex_lock(&g_prefault_lock);
    if (g_prefault_fd >= 0) {
        close(g_prefault_fd);
        g_prefault_fd = -1;
    }
    g_prefault_supported = false;
    pthread_mutex_unlock(&g_prefault_lock);
    if (vm->irq_fd >= 0)
        close(vm->irq_fd);
    if (vm->vm_fd >= 0)
        close(vm->vm_fd);
    if (vm->kvm_fd >= 0)
        close(vm->kvm_fd);
    vm->irq_fd = vm->vm_fd = vm->kvm_fd = -1;
    if (vm->ram)
        munmap(vm->ram, vm->ram_size);
    vm->ram = nullptr;
    vm->boot = nullptr;
    vm->shared = nullptr;
    mime_pci_destroy(vm);
}

/* ------------------------------------------------------------------ vcpus */

static void dump_state(MimeVcpu *vcpu, const char *why);

void mime_vcpu_kick(MimeVcpu *vcpu)
{
    if (vcpu->run)
        __atomic_store_n(&vcpu->run->immediate_exit, 1, __ATOMIC_SEQ_CST);
    if (vcpu->thread)
        pthread_kill(vcpu->thread, KICK_SIGNAL);
}

struct MimeWake {
    int fd;
    uint16_t port;
    uint32_t number;
    bool in_kernel;
};

MimeWake *mime_wake_create_port(MimeVm *vm, uint16_t port, uint32_t number)
{
    MimeWake *wake = calloc(1, sizeof(*wake));
    if (!wake)
        return nullptr;
    wake->port = port;
    wake->number = number;
    wake->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake->fd < 0) {
        free(wake);
        return nullptr;
    }
    /* without it the write leaves kvm for handle_io, which wakes as well. */
    struct kvm_ioeventfd kick = {.datamatch = number, .addr = port, .len = 4, .fd = wake->fd,
                                 .flags = KVM_IOEVENTFD_FLAG_PIO | KVM_IOEVENTFD_FLAG_DATAMATCH};
    wake->in_kernel = ioctl(vm->vm_fd, KVM_IOEVENTFD, &kick) == 0;
    return wake;
}

MimeWake *mime_wake_create(MimeVm *vm, uint32_t number)
{
    return mime_wake_create_port(vm, MIME_VK_KICK_PORT, number);
}

void mime_wake_destroy(MimeVm *vm, MimeWake *wake)
{
    if (!wake)
        return;
    struct kvm_ioeventfd kick = {.datamatch = wake->number, .addr = wake->port, .len = 4, .fd = wake->fd,
                                 .flags = KVM_IOEVENTFD_FLAG_PIO | KVM_IOEVENTFD_FLAG_DATAMATCH |
                                          KVM_IOEVENTFD_FLAG_DEASSIGN};
    if (wake->in_kernel)
        ioctl(vm->vm_fd, KVM_IOEVENTFD, &kick);
    close(wake->fd);
    free(wake);
}

void mime_wake_signal(MimeWake *wake)
{
    uint64_t one = 1;
    /* a full counter is a wake that is already there. */
    if (write(wake->fd, &one, sizeof(one)) < 0 && errno != EAGAIN)
        mime_warn("a wake is lost: %s", strerror(errno));
}

bool mime_wake_wait(MimeWake *wake, uint32_t milliseconds)
{
    struct pollfd wait = {.fd = wake->fd, .events = POLLIN};
    uint64_t count;
    return poll(&wait, 1, (int)milliseconds) > 0 && read(wake->fd, &count, sizeof(count)) == sizeof(count);
}

static void capture_stop_snapshot(MimeVcpu *vcpu)
{
    struct kvm_regs regs;
    bool ok = ioctl(vcpu->fd, KVM_GET_REGS, &regs) == 0;
    uint64_t pc = ok ? regs.rip : 0;
    if (ok)
        mime_info("force-stop vcpu=%u pc=%#llx exits=%llu", vcpu->index,
                  (unsigned long long)pc, (unsigned long long)vcpu->exits_total);
    else
        mime_warn("force-stop vcpu=%u registers unavailable", vcpu->index);
    __atomic_store_n(&vcpu->stop_snapshot, ok ? MIME_SNAPSHOT_COMPLETE : MIME_SNAPSHOT_FAILED, __ATOMIC_RELEASE);
}

void mime_vcpu_request_dump(MimeVm *vm)
{
    g_dump_requested = true;
    for (uint32_t i = 0; i < vm->vcpu_count; i++)
        mime_vcpu_kick(&vm->vcpus[i]);
}

static void set_segment(struct kvm_segment *s, uint16_t selector, uint8_t type, bool code)
{
    memset(s, 0, sizeof(*s));
    s->base = 0;
    s->limit = 0xFFFFFFFF;
    s->selector = selector;
    s->type = type;
    s->present = 1;
    s->s = 1;
    s->g = 1;
    s->l = code;
    s->db = !code;
}

/* long mode with paging on the kernel's tables, as the loader built them. */
static bool setup_vcpu(MimeVcpu *vcpu)
{
    MimeVm *vm = vcpu->vm;
    struct kvm_cpuid2 *cpuid = calloc(1, sizeof(*cpuid) + g_cpuid->nent * sizeof(struct kvm_cpuid_entry2));
    memcpy(cpuid, g_cpuid, sizeof(*cpuid) + g_cpuid->nent * sizeof(struct kvm_cpuid_entry2));
    for (uint32_t i = 0; i < cpuid->nent; i++) {
        struct kvm_cpuid_entry2 *e = &cpuid->entries[i];
        if (e->function == 1)
            e->ebx = (e->ebx & 0x00FFFFFF) | vcpu->index << 24;
        if (e->function == 0xB || e->function == 0x1F)
            e->edx = vcpu->index;
    }
    int r = ioctl(vcpu->fd, KVM_SET_CPUID2, cpuid);
    free(cpuid);
    if (r != 0) {
        mime_error("KVM_SET_CPUID2 failed: %s", strerror(errno));
        return false;
    }

    struct kvm_sregs sregs;
    if (ioctl(vcpu->fd, KVM_GET_SREGS, &sregs) != 0)
        return false;
    set_segment(&sregs.cs, 0x10, 0xB, true);
    set_segment(&sregs.ds, 0x18, 0x3, false);
    sregs.es = sregs.ss = sregs.fs = sregs.gs = sregs.ds;
    memset(&sregs.tr, 0, sizeof(sregs.tr));
    sregs.tr.selector = 0x40;
    sregs.tr.limit = 0x67;
    sregs.tr.type = 0xB;
    sregs.tr.present = 1;
    memset(&sregs.ldt, 0, sizeof(sregs.ldt));
    sregs.ldt.type = 0x2;
    sregs.ldt.unusable = 1;
    sregs.gdt.base = 0;
    sregs.gdt.limit = 0;
    sregs.idt.base = 0;
    sregs.idt.limit = 0;
    sregs.cr0 = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_PG;
    sregs.cr3 = vm->boot->ttbr1_phys;
    sregs.cr4 = CR4_PAE | CR4_OSFXSR | CR4_OSXMMEXCPT;
    sregs.efer = EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE;
    /* the local apic is handed over enabled, in x2apic mode unless the host runs xapic mode without exits. */
    sregs.apic_base |= 1ull << 11;
    if (!g_xapic)
        sregs.apic_base |= 1ull << 10;
    if (ioctl(vcpu->fd, KVM_SET_SREGS, &sregs) != 0) {
        mime_error("KVM_SET_SREGS failed: %s", strerror(errno));
        return false;
    }

    /*
     * the guest's TSC runs with the host's, so both read the same clock: no offset at all. a value written
     * instead lands late by the time the write took, and kvm gives a processor written after another one was
     * made an offset of its own, so the processors of a guest read tens of microseconds apart.
     */
    bool same_tsc = false;
#ifdef KVM_VCPU_TSC_CTRL
    uint64_t tsc_offset = 0;
    struct kvm_device_attr tsc = {.group = KVM_VCPU_TSC_CTRL, .attr = KVM_VCPU_TSC_OFFSET, .addr = (uint64_t)&tsc_offset};
    same_tsc = ioctl(vcpu->fd, KVM_SET_DEVICE_ATTR, &tsc) == 0;
#endif
    if (!same_tsc) {
        struct kvm_msrs *msrs = calloc(1, sizeof(*msrs) + sizeof(struct kvm_msr_entry));
        msrs->nmsrs = 1;
        msrs->entries[0].index = MSR_IA32_TSC;
        msrs->entries[0].data = __rdtsc();
        ioctl(vcpu->fd, KVM_SET_MSRS, msrs);
        free(msrs);
    }
    struct kvm_msrs *extra = calloc(1, sizeof(*extra) + 2 * sizeof(struct kvm_msr_entry));
    if (extra) {
        if (g_intel) {
            /* vmx enabled outside smx and locked, as a real intel machine has it. */
            extra->entries[extra->nmsrs].index = 0x3A;
            extra->entries[extra->nmsrs++].data = 5;
        }
        uint64_t ucode = mime_host_microcode();
        if (ucode) {
            extra->entries[extra->nmsrs].index = 0x8B;
            extra->entries[extra->nmsrs++].data = ucode;
        }
        if (extra->nmsrs)
            ioctl(vcpu->fd, KVM_SET_MSRS, extra);
        free(extra);
    }
    return true;
}

static void set_entry_regs(MimeVcpu *vcpu, uint64_t pc, uint64_t arg, uint64_t sp)
{
    struct kvm_regs *regs = &vcpu->run->s.regs.regs;
    memset(regs, 0, sizeof(*regs));
    regs->rip = pc;
    regs->rsp = sp;
    regs->rcx = arg;
    regs->rflags = 0x2;
    vcpu->run->kvm_dirty_regs |= KVM_SYNC_X86_REGS;
}

static bool handle_io(MimeVcpu *vcpu)
{
    struct kvm_run *run = vcpu->run;
    if (run->io.direction != KVM_EXIT_IO_OUT || run->io.port != MIME_HC_PORT) {
        uint8_t *data = (uint8_t *)run + run->io.data_offset;
        /* a kick KVM did not take itself, see mime_wake_create. */
        if (run->io.direction == KVM_EXIT_IO_OUT && run->io.port == MIME_VK_KICK_PORT && run->io.size == 4) {
            for (uint32_t i = 0; i < run->io.count; i++, data += run->io.size) {
                uint32_t connection;
                memcpy(&connection, data, sizeof(connection));
                mime_vk_kick(connection);
            }
        } else if (run->io.direction == KVM_EXIT_IO_OUT && run->io.port == MIME_GPU_KICK_PORT && run->io.size == 4) {
            for (uint32_t i = 0; i < run->io.count; i++, data += run->io.size) {
                uint32_t channel;
                memcpy(&channel, data, sizeof(channel));
                mime_gpu_kick(channel);
            }
        } else {
            bool write = run->io.direction == KVM_EXIT_IO_OUT;
            /* a string instruction moves count elements through the one port. */
            for (uint32_t i = 0; i < run->io.count; i++, data += run->io.size)
                if (!mime_pci_io(vcpu->vm, run->io.port, run->io.size, write, data) && !write)
                    memset(data, 0xFF, run->io.size); /* other ports have nothing behind them: reads see all ones. */
        }
        return true;
    }
    struct kvm_regs *r = &run->s.regs.regs;
    uint64_t regs[8] = {r->rax, r->rdi, r->rsi, r->rdx, r->r10, r->r8, r->r9, 0};
    vcpu->exits_hvc[regs[0] & 63]++;
    uint64_t number = regs[0] & 255;
    uint64_t started = g_profiling ? __rdtsc() : 0;
    uint64_t wait_rip = r->rip, wait_rsp = r->rsp;
    mime_hcall_dispatch(vcpu, regs);
    if (number == 0xa) {
        vcpu->wait_rip = wait_rip;
        vcpu->wait_rsp = wait_rsp;
    }
    vcpu->hvc_calls[number]++;
    if (g_profiling)
        vcpu->hvc_ticks[number] += __rdtsc() - started;
    r->rax = regs[0];
    r->rdx = regs[1];
    run->kvm_dirty_regs |= KVM_SYNC_X86_REGS;
    return true;
}

static void *vcpu_main(void *arg)
{
    MimeVcpu *vcpu = arg;
    MimeVm *vm = vcpu->vm;
    mime_set_thread_name("mime-vcpu");

    vcpu->fd = ioctl(vm->vm_fd, KVM_CREATE_VCPU, (unsigned long)vcpu->index);
    if (vcpu->fd < 0) {
        mime_error("KVM_CREATE_VCPU failed: %s", strerror(errno));
        mime_vm_request_stop(vm, 1);
        return nullptr;
    }
    vcpu->run = mmap(nullptr, (size_t)g_vcpu_mmap_size, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu->fd, 0);
    if (vcpu->run == MAP_FAILED || !setup_vcpu(vcpu)) {
        vcpu->run = nullptr;
        mime_error("cannot set up vcpu %u", vcpu->index);
        mime_vm_request_stop(vm, 1);
        return nullptr;
    }
    vcpu->run->kvm_valid_regs = KVM_SYNC_X86_REGS | (vm->triple_event ? 0 : KVM_SYNC_X86_SREGS);
    /* KVM holds processors other than the first for an init and startup ipi pair; the guest starts them by hypercall. */
    struct kvm_mp_state runnable = {KVM_MP_STATE_RUNNABLE};
    if (ioctl(vcpu->fd, KVM_SET_MP_STATE, &runnable) != 0)
        mime_warn("vcpu %u stays halted: %s", vcpu->index, strerror(errno));
    if (vcpu->index == 0) {
        int khz = ioctl(vcpu->fd, KVM_GET_TSC_KHZ, 0);
        vm->tsc_hz = khz > 0 ? (uint64_t)khz * 1000 : 0;
        vm->boot->timer_frequency = vm->tsc_hz;
        vm->boot->idle_mwaitx = g_mwaitx;
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        vm->boot->boot_filetime = mime_unix_to_filetime(now);
        vm->boot->boot_counter = __rdtsc();
    }

    /* the boot CPU waits for all vCPUs to exist; secondary CPUs wait for the guest to start them. */
    pthread_mutex_lock(&vm->lock);
    vm->vcpus_created++;
    pthread_cond_broadcast(&vm->vcpu_cond);
    while (!vm->stopping && (vcpu->index == 0 ? vm->vcpus_created < vm->vcpu_count : !vcpu->started))
        pthread_cond_wait(&vm->vcpu_cond, &vm->lock);
    pthread_mutex_unlock(&vm->lock);
    if (vcpu->index == 0)
        set_entry_regs(vcpu, vm->kernel_entry, MIME_KVA_PHYSMAP + MIME_RAM_BASE + MIME_LAYOUT_BOOT_INFO,
                       vm->boot_stack_top);
    else
        set_entry_regs(vcpu, vcpu->start_pc, vcpu->start_x0, vcpu->start_sp);

    uint64_t prev_rip = vcpu->run->s.regs.regs.rip;
    uint64_t prev_rsp = vcpu->run->s.regs.regs.rsp;
    uint64_t prev_cr2 = vcpu->run->s.regs.sregs.cr2;
    uint64_t prev_cr3 = vcpu->run->s.regs.sregs.cr3;
    for (;;) {
        if (__atomic_load_n(&vcpu->stop_snapshot, __ATOMIC_ACQUIRE) == MIME_SNAPSHOT_REQUESTED)
            capture_stop_snapshot(vcpu);
        if (vm->stopping)
            break;
        prev_rip = vcpu->run->s.regs.regs.rip;
        prev_rsp = vcpu->run->s.regs.regs.rsp;
        if (!vm->triple_event) {
            prev_cr2 = vcpu->run->s.regs.sregs.cr2;
            prev_cr3 = vcpu->run->s.regs.sregs.cr3;
        }
        int r = ioctl(vcpu->fd, KVM_RUN, 0);
        vcpu->exits_total++;
        if (r != 0) {
            if (errno == EINTR || errno == EAGAIN) {
                vcpu->exits_intr++;
                __atomic_store_n(&vcpu->run->immediate_exit, 0, __ATOMIC_SEQ_CST);
                if (g_profiling)
                    profile_sample(vcpu);
                if (g_dump_requested) {
                    dump_state(vcpu, "state dump requested");
                    if (vcpu->index == 0)
                        mime_vk_dump_stats();
                    if (vcpu->index + 1 == vm->vcpu_count)
                        g_dump_requested = false;
                }
                continue;
            }
            if (errno == EFAULT && vcpu->run->exit_reason == KVM_EXIT_MEMORY_FAULT) {
                /* a file-window backing file was truncated, leaving no page at the guest address. */
                uint64_t gpa = vcpu->run->memory_fault.gpa;
                if (gpa >= MIME_WINDOW_BASE && gpa - MIME_WINDOW_BASE < MIME_WINDOW_SIZE && vm->window_host &&
                    mime_window_bus_fault(vm->window_host + (gpa - MIME_WINDOW_BASE))) {
                    mime_warn("vcpu %u: the page of a window at %#llx was gone, replaced by zeros", vcpu->index,
                              (unsigned long long)gpa);
                    continue;
                }
                mime_error("KVM_RUN failed: no memory behind %#llx (%llu bytes, flags %#llx)", (unsigned long long)gpa,
                           (unsigned long long)vcpu->run->memory_fault.size,
                           (unsigned long long)vcpu->run->memory_fault.flags);
            } else {
                mime_error("KVM_RUN failed: %s (exit reason %u)", strerror(errno), vcpu->run->exit_reason);
            }
            dump_state(vcpu, "KVM_RUN failed");
            mime_vm_request_stop(vm, 1);
            break;
        }
        switch (vcpu->run->exit_reason) {
        case KVM_EXIT_IO:
            vcpu->exits_io++;
            handle_io(vcpu);
            break;
        case KVM_EXIT_INTR:
            vcpu->exits_intr++;
            break;
        case KVM_EXIT_HLT:
            vcpu->exits_halt++;
            break;
        case KVM_EXIT_MMIO:
            if (mime_pci_mmio(vm, vcpu->run->mmio.phys_addr, vcpu->run->mmio.len, vcpu->run->mmio.is_write,
                              vcpu->run->mmio.data))
                break;
            if (!vcpu->run->mmio.is_write)
                memset(vcpu->run->mmio.data, 0xFF, sizeof(vcpu->run->mmio.data));
            dump_state(vcpu, "guest accessed unmapped physical memory");
            mime_daemon_guest_halted(vm, 3);
            mime_vm_request_stop(vm, 3);
            break;
        case KVM_EXIT_TRIPLE_FAULT:
        case KVM_EXIT_SHUTDOWN: {
            if (vm->triple_event) {
                struct kvm_sregs sregs = {};
                if (ioctl(vcpu->fd, KVM_GET_SREGS, &sregs) == 0) {
                    prev_cr2 = sregs.cr2;
                    prev_cr3 = sregs.cr3;
                }
            }
            uint8_t *xtrace = vm->ram + 0x2000 + (size_t)vcpu->index * 256;
            dump_state(vcpu, "guest triple fault");
            mime_error("  before the reset: rip %#llx rsp %#llx cr2 %#llx cr3 %#llx",
                       (unsigned long long)prev_rip, (unsigned long long)prev_rsp,
                       (unsigned long long)prev_cr2, (unsigned long long)prev_cr3);
            mime_error("  last lock wait: rip %#llx rsp %#llx", (unsigned long long)vcpu->wait_rip,
                       (unsigned long long)vcpu->wait_rsp);
            for (int slot = 0; slot < 4; slot++) {
                uint64_t *e = (uint64_t *)(xtrace + 8 + slot * 56);
                if (!e[0] && !e[1])
                    continue;
                mime_error("  exception %d: vector %llu rip %#llx rsp %#llx cr2 %#llx err %#llx", slot,
                           (unsigned long long)e[0], (unsigned long long)e[1], (unsigned long long)e[2],
                           (unsigned long long)e[3], (unsigned long long)e[4]);
            }
            mime_daemon_guest_halted(vm, 3);
            mime_vm_request_stop(vm, 3);
            break;
        }
        case KVM_EXIT_FAIL_ENTRY:
            mime_error("vcpu %u entry failed, reason %#llx", vcpu->index,
                       (unsigned long long)vcpu->run->fail_entry.hardware_entry_failure_reason);
            mime_vm_request_stop(vm, 1);
            break;
        case KVM_EXIT_INTERNAL_ERROR:
            dump_state(vcpu, "kvm internal error");
            mime_error("  suberror %u", vcpu->run->internal.suberror);
            mime_vm_request_stop(vm, 1);
            break;
        default:
            mime_error("unexpected vcpu exit reason %u", vcpu->run->exit_reason);
            mime_vm_request_stop(vm, 1);
            break;
        }
    }
    return nullptr;
}

bool mime_vcpu_start_secondary(MimeVm *vm, uint32_t index, uint64_t pc, uint64_t x0, uint64_t sp)
{
    if (index == 0 || index >= vm->vcpu_count)
        return false;
    MimeVcpu *vcpu = &vm->vcpus[index];
    pthread_mutex_lock(&vm->lock);
    bool ok = !vcpu->started;
    if (ok) {
        vcpu->start_pc = pc;
        vcpu->start_x0 = x0;
        vcpu->start_sp = sp;
        vcpu->started = true;
        pthread_cond_broadcast(&vm->vcpu_cond);
    }
    pthread_mutex_unlock(&vm->lock);
    return ok;
}

bool mime_vcpu_start(MimeVcpu *vcpu)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    int r = pthread_create(&vcpu->thread, &attr, vcpu_main, vcpu);
    pthread_attr_destroy(&attr);
    return r == 0;
}

static void *profile_thread(void *arg);
static sem_t g_profile_sem;

/*
 * uses a vCPU that never runs for KVM prefault ioctls because running CPUs hold their ioctl context. prefaulting
 * avoids first-read exits and page-cache lookups, 3 to 4 microseconds per page; Helium startup reads 30 thousand
 * such pages.
 */
void mime_kvm_prefault_open(MimeVm *vm)
{
    pthread_mutex_lock(&g_prefault_lock);
    g_prefault_supported = ioctl(vm->vm_fd, KVM_CHECK_EXTENSION, KVM_CAP_PRE_FAULT_MEMORY) > 0;
    if (g_prefault_supported)
        g_prefault_fd = ioctl(vm->vm_fd, KVM_CREATE_VCPU, (unsigned long)vm->vcpu_count);
    pthread_mutex_unlock(&g_prefault_lock);
}

/* maps [gpa, gpa + size) into the tables of the guest. false when KVM cannot. */
bool mime_kvm_prefault(MimeVm *vm, uint64_t gpa, uint64_t size)
{
    if (g_prefault_fd < 0)
        return false;
    /* One shared helper vCPU. Bound each turn and never spin on a stalled range. */
    while (size && !vm->stopping) {
        uint64_t step = MIME_MIN(size, 8ull << 20);
        struct kvm_pre_fault_memory range = {.gpa = gpa, .size = step};
        pthread_mutex_lock(&g_prefault_lock);
        while (range.size && !vm->stopping) {
            uint64_t before = range.size;
            if (ioctl(g_prefault_fd, KVM_PRE_FAULT_MEMORY, &range) != 0 && errno != EINTR && errno != EAGAIN)
                break;
            if (range.size >= before)
                break;
        }
        pthread_mutex_unlock(&g_prefault_lock);
        if (range.size)
            return false;
        gpa += step;
        size -= step;
    }
    return !size;
}

/* The vCPU serving the hypercall is outside KVM_RUN. */
bool mime_kvm_prefault_vcpu(MimeVcpu *vcpu, uint64_t gpa, uint64_t size)
{
    if (!g_prefault_supported)
        return false;
    struct kvm_pre_fault_memory range = {.gpa = gpa, .size = size};
    while (range.size && !vcpu->vm->stopping) {
        uint64_t remaining = range.size;
        if (ioctl(vcpu->fd, KVM_PRE_FAULT_MEMORY, &range) != 0 && errno != EINTR)
            return false;
        if (range.size >= remaining)
            return false;
    }
    return !range.size;
}

bool mime_vm_start(MimeVm *vm)
{
    pthread_t profiler;
    mime_kvm_prefault_open(vm);
    sem_init(&g_profile_sem, 0, 0);
    if (pthread_create(&profiler, nullptr, profile_thread, vm) == 0)
        pthread_detach(profiler);
    for (uint32_t i = 0; i < vm->vcpu_count; i++) {
        vm->vcpus[i].vm = vm;
        vm->vcpus[i].index = i;
        if (!mime_vcpu_start(&vm->vcpus[i]))
            return false;
    }
    return true;
}

/* ------------------------------------------------------------------ dumps */

/* walks the guest page tables of cr3; returns false for unmapped addresses. */
static bool guest_translate(MimeVm *vm, uint64_t cr3, uint64_t va, uint64_t *pa)
{
    uint64_t table = cr3 & 0x000FFFFFFFFFF000ull;
    for (int level = 0; level < 4; level++) {
        int shift = 39 - 9 * level;
        uint64_t *t = mime_vm_phys(vm, table, 4096);
        if (!t)
            return false;
        uint64_t e = t[(va >> shift) & 0x1FF];
        if (!(e & 1))
            return false;
        if (level == 3 || (level > 0 && (e & 0x80))) {
            uint64_t mask = (1ull << shift) - 1;
            *pa = (e & 0x000FFFFFFFFFF000ull & ~mask) | (va & mask);
            return true;
        }
        table = e & 0x000FFFFFFFFFF000ull;
    }
    return false;
}

static bool guest_read64(MimeVm *vm, uint64_t cr3, uint64_t va, uint64_t *value)
{
    uint64_t pa;
    if ((va & 7) || !guest_translate(vm, cr3, va, &pa))
        return false;
    uint64_t *p = mime_vm_phys(vm, pa, 8);
    if (!p)
        return false;
    *value = *p;
    return true;
}

static void dump_state(MimeVcpu *vcpu, const char *why)
{
    MimeVm *vm = vcpu->vm;
    struct kvm_regs regs;
    struct kvm_sregs sregs;
    if (ioctl(vcpu->fd, KVM_GET_REGS, &regs) != 0 || ioctl(vcpu->fd, KVM_GET_SREGS, &sregs) != 0) {
        mime_error("vcpu %u: %s, registers unavailable", vcpu->index, why);
        return;
    }
    mime_error("vcpu %u: %s", vcpu->index, why);
    mime_error("  exits %llu: io %llu, interrupted %llu, halt %llu", (unsigned long long)vcpu->exits_total,
               (unsigned long long)vcpu->exits_io, (unsigned long long)vcpu->exits_intr,
               (unsigned long long)vcpu->exits_halt);
    for (int i = 0; i < 256; i++)
        if (vcpu->hvc_calls[i])
            mime_error("  hypercall %#x: %llu calls, %llu us in the host", i, (unsigned long long)vcpu->hvc_calls[i],
                       (unsigned long long)(vm->tsc_hz ? vcpu->hvc_ticks[i] / (vm->tsc_hz / 1000000) : 0));
    mime_error("  rip %#llx rsp %#llx rflags %#llx cs %#x cr2 %#llx cr3 %#llx", (unsigned long long)regs.rip,
               (unsigned long long)regs.rsp, (unsigned long long)regs.rflags, sregs.cs.selector,
               (unsigned long long)sregs.cr2, (unsigned long long)sregs.cr3);
    mime_error("  rax %016llx rbx %016llx rcx %016llx rdx %016llx", (unsigned long long)regs.rax,
               (unsigned long long)regs.rbx, (unsigned long long)regs.rcx, (unsigned long long)regs.rdx);
    mime_error("  rsi %016llx rdi %016llx rbp %016llx r8  %016llx", (unsigned long long)regs.rsi,
               (unsigned long long)regs.rdi, (unsigned long long)regs.rbp, (unsigned long long)regs.r8);
    mime_error("  r9  %016llx r10 %016llx r11 %016llx r12 %016llx", (unsigned long long)regs.r9,
               (unsigned long long)regs.r10, (unsigned long long)regs.r11, (unsigned long long)regs.r12);
    mime_error("  r13 %016llx r14 %016llx r15 %016llx", (unsigned long long)regs.r13,
               (unsigned long long)regs.r14, (unsigned long long)regs.r15);
    /* the return addresses on the stack that point into the kernel, as the frame pointer is often omitted. */
    uint64_t sp = regs.rsp;
    int shown = 0;
    for (int i = 0; i < 512 && shown < 24; i++) {
        uint64_t v;
        if (!guest_read64(vm, sregs.cr3, sp + (uint64_t)i * 8, &v))
            break;
        if (v >= MIME_KVA_KERNEL && v < MIME_KVA_KERNEL + 0x100000000ull) {
            mime_error("  stack +%#x: %#llx", i * 8, (unsigned long long)v);
            shown++;
        }
    }
}

/* ------------------------------------------------------------------ profiling */

/*
 * kill -PROF starts sampling where the vcpus run, a second one stops and
 * logs the hottest addresses with their module.
 */
#define PROFILE_SLOTS 65536
#define PROFILE_VCPUS 64

typedef struct ProfileSample {
    uint64_t rip, cr3;
    uint32_t count;
} ProfileSample;

static ProfileSample *g_samples[PROFILE_VCPUS];

void mime_vcpu_toggle_profile(void) { sem_post(&g_profile_sem); }

static void profile_sample(MimeVcpu *vcpu)
{
    struct kvm_regs regs;
    struct kvm_sregs sregs;
    ProfileSample *table = vcpu->index < PROFILE_VCPUS ? g_samples[vcpu->index] : nullptr;
    if (!table || ioctl(vcpu->fd, KVM_GET_REGS, &regs) != 0 || ioctl(vcpu->fd, KVM_GET_SREGS, &sregs) != 0)
        return;
    /* kernel addresses are the same in every process. */
    uint64_t cr3 = regs.rip >> 63 ? 0 : sregs.cr3 & ~0xFFFull;
    /* a sample of the kernel lock's holder is kept apart, by what it holds the lock for: an odd value is no table. */
    MimeSharedPage *shared = vcpu->vm->shared;
    uint64_t owner_pa = shared ? shared->lock_owner_pa : 0;
    uint32_t *owner = owner_pa ? mime_vm_phys(vcpu->vm, owner_pa, 4) : nullptr;
    uint32_t *reason = owner ? mime_vm_phys(vcpu->vm, shared->lock_reason_pa, 4) : nullptr;
    if (reason && __atomic_load_n(owner, __ATOMIC_RELAXED) == vcpu->index)
        cr3 = (uint64_t)__atomic_load_n(reason, __ATOMIC_RELAXED) << 1 | 1;
    uint64_t h = (regs.rip * 0x9E3779B97F4A7C15ull) ^ cr3;
    for (uint32_t i = (uint32_t)(h >> 40) & (PROFILE_SLOTS - 1), n = 0; n < PROFILE_SLOTS / 2;
         i = (i + 1) & (PROFILE_SLOTS - 1), n++) {
        ProfileSample *e = &table[i];
        if (!e->count) {
            *e = (ProfileSample){regs.rip, cr3, 1};
            return;
        }
        if (e->rip == regs.rip && e->cr3 == cr3) {
            e->count++;
            return;
        }
    }
}

static bool guest_read(MimeVm *vm, uint64_t cr3, uint64_t va, void *out, size_t size)
{
    while (size) {
        uint64_t pa;
        size_t n = MIME_MIN(size, 4096 - (va & 4095));
        if (!guest_translate(vm, cr3, va, &pa))
            return false;
        void *p = mime_vm_phys(vm, pa, n);
        if (!p)
            return false;
        memcpy(out, p, n);
        out = (uint8_t *)out + n, va += n, size -= n;
    }
    return true;
}

/* the image holding a user address: its export name and base. */
static bool find_module(MimeVm *vm, uint64_t cr3, uint64_t rip, char *name, size_t size, uint64_t *base)
{
    for (uint64_t b = rip & ~0xFFFFull, n = 0; n < 4096; b -= 0x10000, n++) {
        uint16_t mz;
        uint32_t lfanew, pe, image_size, exports, name_rva;
        if (!guest_read(vm, cr3, b, &mz, 2) || mz != 0x5A4D)
            continue;
        if (!guest_read(vm, cr3, b + 0x3C, &lfanew, 4) || !guest_read(vm, cr3, b + lfanew, &pe, 4) ||
            pe != 0x4550)
            continue;
        if (!guest_read(vm, cr3, b + lfanew + 24 + 56, &image_size, 4) || rip >= b + image_size)
            return false;
        snprintf(name, size, "?");
        if (guest_read(vm, cr3, b + lfanew + 24 + 112, &exports, 4) && exports &&
            guest_read(vm, cr3, b + exports + 12, &name_rva, 4)) {
            guest_read(vm, cr3, b + name_rva, name, size - 1);
            name[size - 1] = 0;
        }
        *base = b;
        return true;
    }
    return false;
}

static int compare_samples(const void *a, const void *b)
{
    uint32_t x = ((const ProfileSample *)a)->count, y = ((const ProfileSample *)b)->count;
    return x < y ? 1 : x > y ? -1 : 0;
}

/* merges per-CPU address counts and sorts by frequency. */
#define PROFILE_MERGED (PROFILE_SLOTS * 4)

static size_t profile_merge(ProfileSample *all, uint64_t *total)
{
    ProfileSample *hash = calloc(PROFILE_MERGED, sizeof(*hash));
    size_t count = 0;
    *total = 0;
    if (!hash)
        return 0;
    for (uint32_t v = 0; v < PROFILE_VCPUS; v++)
        for (uint32_t i = 0; g_samples[v] && i < PROFILE_SLOTS; i++) {
            ProfileSample *e = &g_samples[v][i];
            if (!e->count)
                continue;
            *total += e->count;
            uint64_t h = (e->rip * 0x9E3779B97F4A7C15ull) ^ e->cr3;
            for (uint32_t k = (uint32_t)(h >> 40) & (PROFILE_MERGED - 1), n = 0; n < PROFILE_MERGED;
                 k = (k + 1) & (PROFILE_MERGED - 1), n++) {
                if (!hash[k].count) {
                    hash[k] = *e;
                    break;
                }
                if (hash[k].rip == e->rip && hash[k].cr3 == e->cr3) {
                    hash[k].count += e->count;
                    break;
                }
            }
        }
    for (size_t k = 0; k < PROFILE_MERGED; k++)
        if (hash[k].count)
            all[count++] = hash[k];
    free(hash);
    qsort(all, count, sizeof(*all), compare_samples);
    return count;
}

static void profile_report(MimeVm *vm)
{
    uint64_t total;
    ProfileSample *all = calloc(PROFILE_MERGED, sizeof(*all));
    if (!all)
        return;
    size_t count = profile_merge(all, &total);
    mime_error("profile: %llu samples", (unsigned long long)total);
    /* groups samples by module, combining kernel addresses. */
    struct {
        char name[40];
        uint64_t count;
    } modules[64] = {};
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        char name[64];
        uint64_t base;
        const char *who = "kernel";
        if (all[i].cr3 && !(all[i].cr3 & 1))
            who = find_module(vm, all[i].cr3, all[i].rip, name, sizeof(name), &base) ? name : "user, no module";
        size_t m = 0;
        while (m < used && strcmp(modules[m].name, who) != 0)
            m++;
        if (m == used && used < 64) {
            snprintf(modules[used].name, sizeof(modules[used].name), "%s", who);
            used++;
        }
        if (m < used)
            modules[m].count += all[i].count;
    }
    for (size_t m = 0; m < used; m++)
        if (modules[m].count * 1000 >= total)
            mime_error("profile module %5.2f%% %s", 100.0 * modules[m].count / (double)total, modules[m].name);
    /* the holder of the kernel lock: every address, since each is a small part of the whole. */
    size_t held = 0;
    for (size_t i = 0; i < count && held < 400; i++)
        if (all[i].cr3 & 1) {
            mime_error("profile held %6u %#llx for %u", all[i].count, (unsigned long long)all[i].rip,
                       (unsigned)(all[i].cr3 >> 1));
            held++;
        }
    /* all of them by where the code is, 16 MB at a time, since the lines above leave out the rare addresses. */
    struct {
        uint64_t area, count;
    } areas[32] = {};
    size_t area_count = 0;
    uint64_t held_total = 0;
    for (size_t i = 0; i < count; i++) {
        if (!(all[i].cr3 & 1))
            continue;
        held_total += all[i].count;
        size_t k = 0;
        while (k < area_count && areas[k].area != all[i].rip >> 24)
            k++;
        if (k == area_count && area_count < 32)
            areas[area_count++].area = all[i].rip >> 24;
        if (k < area_count)
            areas[k].count += all[i].count;
    }
    mime_error("profile held in all %llu", (unsigned long long)held_total);
    for (size_t k = 0; k < area_count; k++)
        mime_error("profile held area %#llx %llu", (unsigned long long)(areas[k].area << 24),
                   (unsigned long long)areas[k].count);
    for (size_t i = 0; i < count && i < 600; i++) {
        char name[64];
        uint64_t base;
        if (all[i].cr3 & 1)
            mime_error("profile %6u %5.2f%% %#llx", all[i].count, 100.0 * all[i].count / (double)total,
                       (unsigned long long)all[i].rip);
        else if (all[i].cr3 && find_module(vm, all[i].cr3, all[i].rip, name, sizeof(name), &base))
            mime_error("profile %6u %5.2f%% %s+%#llx", all[i].count, 100.0 * all[i].count / (double)total, name,
                       (unsigned long long)(all[i].rip - base));
        else
            mime_error("profile %6u %5.2f%% %#llx", all[i].count, 100.0 * all[i].count / (double)total,
                       (unsigned long long)all[i].rip);
    }
    free(all);
}

static void *profile_thread(void *arg)
{
    MimeVm *vm = arg;
    mime_set_thread_name("mime-profile");
    for (;;) {
        while (sem_wait(&g_profile_sem) != 0) {}
        for (uint32_t v = 0; v < vm->vcpu_count && v < PROFILE_VCPUS; v++)
            g_samples[v] = calloc(PROFILE_SLOTS, sizeof(ProfileSample));
        mime_error("profile: sampling");
        g_profiling = true;
        while (sem_trywait(&g_profile_sem) != 0) {
            usleep(250);
            for (uint32_t v = 0; v < vm->vcpu_count; v++)
                mime_vcpu_kick(&vm->vcpus[v]);
        }
        g_profiling = false;
        usleep(10000);
        profile_report(vm);
        for (uint32_t v = 0; v < PROFILE_VCPUS; v++) {
            free(g_samples[v]);
            g_samples[v] = nullptr;
        }
    }
    return nullptr;
}
