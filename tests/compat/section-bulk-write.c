#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static BYTE pattern(ULONG page, ULONG offset, BYTE seed)
{
    return (BYTE)((page * 37u + offset * 7u + seed) ^ (offset >> 8));
}

static BOOL fill_pages(volatile BYTE *base, ULONG pages, BYTE seed)
{
    for (ULONG page = 0; page < pages; page++) {
        volatile BYTE *p = base + (SIZE_T)page * 4096;
        for (ULONG off = 0; off < 4096; off += 64)
            p[off] = pattern(page, off, seed);
        for (ULONG off = 0; off < 4096; off += 64) {
            if (p[off] != pattern(page, off, seed))
                return FALSE;
        }
    }
    return TRUE;
}

static BOOL verify_pages(volatile BYTE *base, ULONG pages, BYTE seed)
{
    for (ULONG page = 0; page < pages; page++) {
        volatile BYTE *p = base + (SIZE_T)page * 4096;
        for (ULONG off = 0; off < 4096; off += 64) {
            if (p[off] != pattern(page, off, seed))
                return FALSE;
        }
    }
    return TRUE;
}

void mainCRTStartup(void)
{
    const ULONG pages = 128;
    const SIZE_T size = (SIZE_T)pages * 4096;

    /* private committed memory: bulk sequential writes take the batched fault path. */
    volatile BYTE *priv = (volatile BYTE *)VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(priv != nullptr, "VirtualAlloc private 512 KiB");
    if (priv) {
        check(fill_pages(priv, pages, 0x11), "private pages written and read back in sequence");
        check(verify_pages(priv, pages, 0x11), "private pages keep their contents");
        check(fill_pages(priv, pages, 0x5A), "private pages rewritten in sequence");
        check(verify_pages(priv, pages, 0x5A), "rewritten private pages keep their contents");
        VirtualFree((PVOID)priv, 0, MEM_RELEASE);
    }

    /* pagefile-backed SEC_COMMIT section: views share prototype pages filled by a producer. */
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)size, nullptr);
    check(mapping != nullptr, "CreateFileMappingW anonymous 512 KiB");
    if (mapping) {
        volatile BYTE *a = (volatile BYTE *)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
        volatile BYTE *b = (volatile BYTE *)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
        check(a && b, "map two views of the section");
        if (a && b) {
            check(fill_pages(a, pages, 0x23), "shared pages written and read back in sequence");
            check(verify_pages(a, pages, 0x23), "first view keeps its contents");
            check(verify_pages(b, pages, 0x23), "second view sees the pages filled by the first");
            /* writing through the other view after the first touched the pages stays coherent. */
            check(fill_pages(b, pages, 0x47), "second view rewrites the shared pages");
            check(verify_pages(a, pages, 0x47), "first view sees the rewrite");
        }
        if (a)
            UnmapViewOfFile((PVOID)a);
        if (b)
            UnmapViewOfFile((PVOID)b);
        CloseHandle(mapping);
    }

    if (!failures)
        check(TRUE, "REGRESSION PASS section-bulk-write");
    ExitProcess(failures ? 1 : 0);
}
