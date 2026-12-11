#include "image_trust.h"

/* The kernel and these locally linked images are embedded in the same
 * read-only ROM. Keep the grants scoped to the native kernel build targets
 * in CMakeLists.txt. A filesystem path alone conveys no authority. */
NTSTATUS SepReadRomDriver(PFILE_OBJECT file, BOOLEAN boot_companion, PUCHAR *bytes, PULONG size)
{
    static const UNICODE_STRING boot = RTL_CONSTANT_STRING(L"\\Windows\\System32\\win32k.sys");
    static const UNICODE_STRING drivers[] = {
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\fltmgr.sys"),
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\cng.sys"),
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\CLFS.SYS"),
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\tm.sys"),
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\winaccel.sys"),
#ifdef __x86_64__
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\drivers\\msrpc.sys"),
#endif
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\CI.dll"),
        RTL_CONSTANT_STRING(L"\\Windows\\System32\\symcryptk.dll"),
    };

    const MimeRomEntry *rom = IoGetRomFile(file);
    if (!rom)
        return STATUS_NOT_FOUND;
    const UNICODE_STRING *paths = boot_companion ? &boot : drivers;
    ULONG count = boot_companion ? 1 : RTL_NUMBER_OF(drivers);
    for (ULONG i = 0; i < count; i++) {
        if (rom != HalRomFind(paths[i].Buffer, paths[i].Length / sizeof(WCHAR)))
            continue;
        if (!rom->size || rom->size > (64u << 20) || rom->offset > HalBootInfo->rom_size ||
            rom->size > HalBootInfo->rom_size - rom->offset)
            return STATUS_INVALID_IMAGE_FORMAT;
        PUCHAR copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, rom->size, KI_TAG('M', 'm', 'L', 'd'));
        if (!copy)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(copy, HalPhysmap(HalRomPhysical(rom)), rom->size);
        *bytes = copy;
        *size = (ULONG)rom->size;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND;
}
