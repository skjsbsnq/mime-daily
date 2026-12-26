/* shared VM code: guest memory access, boot information and event queues. */
#include "vmm.h"
#include "boot_record.h"
#include "input_queue.h"

#include "../firmware.h"
#include <mime/firmware_view.h>
#include "../gpu/gpu.h"
#include "../identity.h"
#include "../locale.h"
#include "../microcode.h"
#include "../presenter_policy.h"
#include "../rom.h"
#include "../timer_policy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void *mime_vm_phys(MimeVm *vm, uint64_t pa, uint64_t len)
{
    if (pa < MIME_RAM_BASE)
        return nullptr;
    uint64_t off = pa - MIME_RAM_BASE;
    if (off > vm->ram_size || len > vm->ram_size - off)
        return nullptr;
    return vm->ram + off;
}

uint64_t mime_unix_to_filetime(struct timespec ts)
{
    return ((uint64_t)ts.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)ts.tv_nsec / 100;
}

/* parses machine.ini GUID text, such as 32C7-..., into 16 bytes in text order. */
static void parse_uuid(const char *text, uint8_t out[16])
{
    memset(out, 0, 16);
    uint32_t words[6] = {};
    if (sscanf(text, "%8x-%4x-%4x-%4x-%4x%8x", &words[0], &words[1], &words[2], &words[3], &words[4],
               &words[5]) == 6) {
        for (int i = 0; i < 4; i++)
            out[i] = (uint8_t)(words[0] >> (24 - 8 * i));
        for (int i = 0; i < 2; i++)
            out[4 + i] = (uint8_t)(words[1] >> (8 - 8 * i));
        for (int i = 0; i < 2; i++)
            out[6 + i] = (uint8_t)(words[2] >> (8 - 8 * i));
        for (int i = 0; i < 2; i++)
            out[8 + i] = (uint8_t)(words[3] >> (8 - 8 * i));
        for (int i = 0; i < 4; i++)
            out[10 + i] = (uint8_t)(words[4] >> (24 - 8 * i));
        for (int i = 0; i < 4; i++)
            out[14 + i] = (uint8_t)(words[5] >> (24 - 8 * i));
    }
}

static void fill_identity(MimeVm *vm)
{
    MimeBootInfo *boot = vm->boot;
    MimeIdentity id;
    mime_identity_load(vm->paths, &id);
    mime_strlcpy(boot->computer_name, id.computer_name, sizeof(boot->computer_name));
    mime_strlcpy(boot->user_name, id.user_name, sizeof(boot->user_name));
    memcpy(boot->user_sid, id.sid, sizeof(boot->user_sid));
    boot->volume_serial = id.volume_serial;
    boot->install_filetime = id.install_filetime;
    const MimeHardwareProfile *hw = mime_hardware_profile();
    mime_strlcpy(boot->cpu_name, hw->cpu_name, sizeof(boot->cpu_name));
    boot->cpu_mhz = hw->cpu_mhz;
    boot->cpu_platform = mime_host_platform();
    boot->cpu_midr = hw->cpu_midr;
    mime_strlcpy(boot->system_manufacturer, hw->manufacturer, sizeof(boot->system_manufacturer));
    mime_strlcpy(boot->system_product, hw->product, sizeof(boot->system_product));
    mime_strlcpy(boot->system_family, hw->family, sizeof(boot->system_family));
    mime_strlcpy(boot->system_sku, hw->sku, sizeof(boot->system_sku));
    mime_strlcpy(boot->bios_vendor, hw->bios_vendor, sizeof(boot->bios_vendor));
    mime_strlcpy(boot->bios_version, hw->bios_version, sizeof(boot->bios_version));
    mime_strlcpy(boot->bios_date, hw->bios_date, sizeof(boot->bios_date));
    mime_strlcpy(boot->system_serial, id.machine_serial, sizeof(boot->system_serial));
    parse_uuid(id.machine_uuid, boot->system_uuid);
    mime_host_volume_label(boot->host_volume_label, sizeof(boot->host_volume_label));
#if defined(__x86_64__)
    /* an arm64 machine shows the reference machine's adreno instead. */
    boot->gpu_count = mime_vk_gpus(vm->paths, boot->gpus, MIME_BOOT_GPUS);
    mime_host_gpu_pci(boot->gpus, boot->gpu_count);
#endif

    /* MIME_LOCALE overrides the installation language for one run. */
    MimeLocale locale;
    const char *forced = getenv("MIME_LOCALE");
    if (!(forced && forced[0] && mime_locale_find(forced, &locale)) && !mime_locale_find(id.locale, &locale))
        mime_locale_find("en-US", &locale);
    boot->locale_lcid = locale.lcid;
    boot->ansi_code_page = locale.ansi_code_page;
    boot->oem_code_page = locale.oem_code_page;
    mime_strlcpy(boot->locale_name, locale.name, sizeof(boot->locale_name));
}

/* the boot information at the start of RAM; the platform adds its timer and interrupt controller. */
bool mime_vm_init_boot(MimeVm *vm)
{
    vm->shared = (MimeSharedPage *)(vm->ram + MIME_LAYOUT_SHARED);
    vm->boot = (MimeBootInfo *)(vm->ram + MIME_LAYOUT_BOOT_INFO);
    mime_memory_publish(vm);
    MimeBootInfo *boot = vm->boot;
    boot->magic = MIME_BOOT_MAGIC;
    boot->version = MIME_ABI_VERSION;
    boot->size = sizeof(MimeBootInfo);
    boot->ram_base = MIME_RAM_BASE;
    boot->ram_size = vm->ram_size;
    boot->shared_phys = MIME_RAM_BASE + MIME_LAYOUT_SHARED;
    boot->boot_stack_phys = MIME_RAM_BASE + MIME_LAYOUT_BOOT_STACK;
    boot->boot_stack_size = MIME_LAYOUT_BOOT_STACK_SIZE;
    boot->exception_trace_phys = MIME_RAM_BASE + 0x2000;
    memset(vm->ram + 0x2000, 0, 0x4000);
    boot->cpu_count = vm->vcpu_count;
    boot->rom_phys = MIME_ROM_BASE;
    boot->rom_size = mime_rom_size();
#if defined(__x86_64__)
    boot->firmware_phys = 0;
    boot->firmware_size = 0;
    memset(boot->monitor_edid, 0, sizeof(boot->monitor_edid));
    boot->monitor_edid_size = 0;
    if (mime_firmware_load(vm->paths, (MimeFirmware **)&vm->firmware, &vm->firmware_size)) {
        if (vm->firmware_size <= MIME_FIRMWARE_MAX) {
            /* the guest reads it through the direct map, so it lives in the ram the loader keeps free. */
            memcpy(vm->ram + MIME_LAYOUT_FIRMWARE, vm->firmware, vm->firmware_size);
            boot->firmware_phys = MIME_RAM_BASE + MIME_LAYOUT_FIRMWARE;
            boot->firmware_size = (uint32_t)vm->firmware_size;
            const MimeFirmware *firmware = (const MimeFirmware *)(vm->ram + MIME_LAYOUT_FIRMWARE);
            static_assert(sizeof(boot->monitor_edid) == MIME_EDID_BLOCK);
            if (mime_firmware_edid_size(firmware)) {
                memcpy(boot->monitor_edid, (const uint8_t *)firmware + firmware->edid_offset, sizeof(boot->monitor_edid));
                boot->monitor_edid_size = sizeof(boot->monitor_edid);
            }
            mime_info("firmware: %zu bytes of this machine (cached host ACPI/SMBIOS)", vm->firmware_size);
        }
        free(vm->firmware);
        vm->firmware = nullptr;
        vm->firmware_size = 0;
    } else if (mime_firmware_require_strict()) {
        mime_error("the firmware of this machine was not saved, run `sudo mime up` or `sudo mime hw-capture`");
        return false;
    } else {
        mime_info("firmware: using fallback tables (run `sudo mime up` or `sudo mime hw-capture` to cache host ACPI/SMBIOS)");
    }
#endif
    mime_strlcpy(boot->system_root, "C:\\Windows", sizeof(boot->system_root));
    char feature_cache[MIME_PATH_MAX];
    mime_path_join(feature_cache, sizeof(feature_cache), vm->paths->cache, "features");
    mime_mkdir_p(feature_cache, 0755);
    mime_paths_to_guest(vm->paths, feature_cache, boot->feature_cache, sizeof(boot->feature_cache));
    char roots[MIME_PATH_MAX];
    mime_path_join(roots, sizeof(roots), vm->paths->cache, "roots.pem");
    if (access(roots, R_OK) == 0)
        mime_paths_to_guest(vm->paths, roots, boot->auth_roots, sizeof(boot->auth_roots));
    /* kernel options such as "trace-exceptions", for debugging the guest. */
    const char *kargs = getenv("MIME_KERNEL_ARGS");
    bool precise_timers = mime_timer_precise(vm->paths);
    if (!mime_timer_boot_args(boot->cmdline, sizeof(boot->cmdline), kargs, precise_timers)) {
        mime_error("kernel arguments are too long");
        return false;
    }
    mime_info("timer precision: %s", precise_timers || (kargs && strstr(kargs, "precisetimers"))
                                       ? "precise" : "compatible");
    vm->presenter_buffered = mime_presenter_buffered(vm->paths);
    mime_info("presenter buffering: %s", vm->presenter_buffered ? "expanded" : "standard");

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct tm tm;
    localtime_r(&now.tv_sec, &tm);
    boot->timezone_bias = (int32_t)(-tm.tm_gmtoff / 60);
    if (mime_host_time_zone(boot->timezone_name, sizeof(boot->timezone_name))) {
        const char *key = mime_windows_time_zone(boot->timezone_name);
        if (key)
            mime_strlcpy(boot->timezone_key, key, sizeof(boot->timezone_key));
    }
    vm->boot_stack_top = MIME_KVA_PHYSMAP + boot->boot_stack_phys + MIME_LAYOUT_BOOT_STACK_SIZE;
    fill_identity(vm);
    return true;
}

void mime_vm_request_stop(MimeVm *vm, int exit_code)
{
    pthread_mutex_lock(&vm->lock);
    vm->stopping = true;
    vm->exit_code = exit_code;
    pthread_cond_broadcast(&vm->vcpu_cond);
    pthread_mutex_unlock(&vm->lock);
    for (uint32_t i = 0; i < vm->vcpu_count; i++)
        mime_vcpu_kick(&vm->vcpus[i]);
    if (exit_code)
        mime_boot_note(MIME_BOOT_FAILED, 0);
}

void mime_vm_queue_ctrl(MimeVm *vm, const void *msg, uint32_t size)
{
    MimeCtrlNode *node = mime_xmalloc(sizeof(MimeCtrlNode) + size);
    node->next = nullptr;
    node->size = size;
    memcpy(node->data, msg, size);
    pthread_mutex_lock(&vm->lock);
    if (vm->ctrl_tail)
        vm->ctrl_tail->next = node;
    else
        vm->ctrl_head = node;
    vm->ctrl_tail = node;
    pthread_mutex_unlock(&vm->lock);
    mime_vm_raise_irq(vm, MIME_IRQ_CTRL);
}

void mime_vm_queue_input(MimeVm *vm, const MimeInputEvent *ev)
{
    pthread_mutex_lock(&vm->lock);
    bool queued = mime_input_queue_push(vm->input, MIME_VMM_INPUT_QUEUE, &vm->input_head, &vm->input_tail, ev);
    pthread_mutex_unlock(&vm->lock);
    if (queued)
        mime_vm_raise_irq(vm, MIME_IRQ_INPUT);
}
