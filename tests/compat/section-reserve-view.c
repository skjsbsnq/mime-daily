#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>

typedef NTSTATUS(NTAPI *PFN_NtCreateSection)(PHANDLE, ACCESS_MASK, PVOID, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
typedef NTSTATUS(NTAPI *PFN_NtMapViewOfSection)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T,
                                                ULONG, ULONG, ULONG);
typedef NTSTATUS(NTAPI *PFN_NtClose)(HANDLE);
typedef LPVOID(WINAPI *PFN_VirtualAlloc2)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *PFN_MapViewOfFile3)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                          MEM_EXTENDED_PARAMETER *, ULONG);
typedef BOOL(WINAPI *PFN_UnmapViewOfFile2)(HANDLE, PVOID, ULONG);

#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif
#ifndef MEM_COALESCE_PLACEHOLDERS
#define MEM_COALESCE_PLACEHOLDERS 0x00000001
#endif

#ifndef SEC_RESERVE
#define SEC_RESERVE 0x04000000
#endif
#ifndef SEC_COMMIT
#define SEC_COMMIT 0x08000000
#endif
#ifndef STATUS_INVALID_VIEW_SIZE
#define STATUS_INVALID_VIEW_SIZE ((NTSTATUS)0xC000001FL)
#endif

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

void mainCRTStartup(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    PFN_NtCreateSection pNtCreateSection = (PFN_NtCreateSection)GetProcAddress(nt, "NtCreateSection");
    PFN_NtMapViewOfSection pNtMapViewOfSection = (PFN_NtMapViewOfSection)GetProcAddress(nt, "NtMapViewOfSection");
    PFN_NtClose pNtClose = (PFN_NtClose)GetProcAddress(nt, "NtClose");
    check(pNtCreateSection && pNtMapViewOfSection && pNtClose, "resolved ntdll section APIs");

    wchar_t dir[MAX_PATH], path[MAX_PATH];
    DWORD dlen = GetTempPathW(MAX_PATH, dir);
    check(dlen > 0 && dlen < MAX_PATH - 32, "GetTempPathW");
    lstrcpyW(path, dir);
    lstrcatW(path, L"sec-reserve-view.tmp");
    DeleteFileW(path);

    HANDLE hf = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hf != INVALID_HANDLE_VALUE, "CreateFileW temp file");

    BYTE init_buf[8192];
    for (unsigned i = 0; i < sizeof(init_buf); i++)
        init_buf[i] = (BYTE)((i & 0xFF) ^ 0x33);
    DWORD wr = 0;
    check(WriteFile(hf, init_buf, sizeof(init_buf), &wr, nullptr) && wr == sizeof(init_buf),
          "WriteFile initial 8 KiB");

    /* 1. SEC_RESERVE file section (MaximumSize=NULL -> 8 KiB) + MEM_RESERVE view of 128 KiB */
    HANDLE sec = nullptr;
    NTSTATUS st = pNtCreateSection(&sec, SECTION_MAP_READ | SECTION_MAP_WRITE, nullptr, nullptr, PAGE_READWRITE,
                                   SEC_RESERVE, hf);
    check(st == 0 && sec != nullptr, "NtCreateSection(SEC_RESERVE, NULL max, 8 KiB file)");

    PVOID base = nullptr;
    SIZE_T vs = 0x20000;
    st = pNtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &base, 0, 0, nullptr, &vs, 2 /* ViewUnmap */, MEM_RESERVE,
                             PAGE_READWRITE);
    check(st == 0 && base != nullptr && vs == 0x20000,
          "NtMapViewOfSection(MEM_RESERVE, 128 KiB > 8 KiB file)");

    if (st == 0 && base) {
        volatile BYTE *bytes = (volatile BYTE *)base;
        check(bytes[0] == init_buf[0] && bytes[4096] == init_buf[4096] && bytes[8191] == init_buf[8191],
              "Initial file pages in MEM_RESERVE view are readable");

        MEMORY_BASIC_INFORMATION mbi = {};
        check(VirtualQuery((BYTE *)base + 8192, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_RESERVE &&
                  mbi.Type == MEM_MAPPED,
              "Tail beyond initial file size reports MEM_RESERVE | MEM_MAPPED");

        /* 2. Extend file via WriteFile at offset 8192, commit via VirtualAlloc(MEM_COMMIT), and read */
        BYTE page2[4096];
        for (unsigned i = 0; i < sizeof(page2); i++)
            page2[i] = 0x5A;
        LARGE_INTEGER off = {.QuadPart = 8192};
        check(SetFilePointerEx(hf, off, nullptr, FILE_BEGIN) && WriteFile(hf, page2, sizeof(page2), &wr, nullptr) &&
                  wr == sizeof(page2),
              "Extend file with WriteFile at 8192");

        LPVOID c2 = VirtualAlloc((BYTE *)base + 8192, 4096, MEM_COMMIT, PAGE_READONLY);
        check(c2 == (BYTE *)base + 8192, "VirtualAlloc(MEM_COMMIT, PAGE_READONLY) on extended page");
        check(VirtualQuery((BYTE *)base + 8192, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT,
              "Committed tail page reports MEM_COMMIT");
        check(bytes[8192] == 0x5A && bytes[12287] == 0x5A,
              "Committed tail page reflects WriteFile growth");

        /* 3. Commit another page writable, write through view, flush, and read back from file handle */
        LPVOID c3 = VirtualAlloc((BYTE *)base + 12288, 4096, MEM_COMMIT, PAGE_READWRITE);
        check(c3 == (BYTE *)base + 12288, "VirtualAlloc(MEM_COMMIT, PAGE_READWRITE) on page 3");
        for (unsigned i = 0; i < 4096; i++)
            bytes[12288 + i] = 0x7C;
        check(FlushViewOfFile((BYTE *)base + 12288, 4096), "FlushViewOfFile on extended page");

        BYTE rb[4096] = {};
        DWORD rd = 0;
        off.QuadPart = 12288;
        check(SetFilePointerEx(hf, off, nullptr, FILE_BEGIN) && ReadFile(hf, rb, sizeof(rb), &rd, nullptr) &&
                  rd == sizeof(rb) && rb[0] == 0x7C && rb[4095] == 0x7C,
              "Write through committed extended view reaches file");

        UnmapViewOfFile(base);
    }
    if (sec)
        pNtClose(sec);

    /* 4. SEC_COMMIT without MEM_RESERVE must still fail with STATUS_INVALID_VIEW_SIZE when ViewSize > FileSize */
    HANDLE sec_commit = nullptr;
    st = pNtCreateSection(&sec_commit, SECTION_MAP_READ, nullptr, nullptr, PAGE_READONLY, SEC_COMMIT, hf);
    check(st == 0 && sec_commit != nullptr, "NtCreateSection(SEC_COMMIT) succeeds");
    if (sec_commit) {
        PVOID b2 = nullptr;
        SIZE_T vs2 = 0x20000;
        NTSTATUS st2 = pNtMapViewOfSection(sec_commit, (HANDLE)(LONG_PTR)-1, &b2, 0, 0, nullptr, &vs2, 2, 0, PAGE_READONLY);
        check(st2 == STATUS_INVALID_VIEW_SIZE, "SEC_COMMIT without MEM_RESERVE rejects ViewSize > SectionSize");
        if (b2)
            UnmapViewOfFile(b2);
        pNtClose(sec_commit);
    }

    /* 5. Pagefile SEC_RESERVE reserves until VirtualAlloc(MEM_COMMIT) */
    HANDLE psec = nullptr;
    LARGE_INTEGER pmax = {.QuadPart = 0x10000};
    st = pNtCreateSection(&psec, SECTION_MAP_READ | SECTION_MAP_WRITE, nullptr, &pmax, PAGE_READWRITE, SEC_RESERVE,
                          nullptr);
    check(st == 0 && psec != nullptr, "NtCreateSection(SEC_RESERVE, pagefile) succeeds");
    if (psec) {
        PVOID pb = nullptr;
        SIZE_T pvs = 0x10000;
        st = pNtMapViewOfSection(psec, (HANDLE)(LONG_PTR)-1, &pb, 0, 0, nullptr, &pvs, 2, 0, PAGE_READWRITE);
        check(st == 0 && pb != nullptr && pvs == 0x10000, "Map pagefile SEC_RESERVE succeeds");
        if (pb) {
            MEMORY_BASIC_INFORMATION mbi = {};
            check(VirtualQuery(pb, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_RESERVE,
                  "Pagefile SEC_RESERVE view initially MEM_RESERVE");
            check(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READWRITE) == pb,
                  "VirtualAlloc(MEM_COMMIT) commits pagefile SEC_RESERVE page");
            *(volatile DWORD *)pb = 0xDEADBEEFu;
            check(*(volatile DWORD *)pb == 0xDEADBEEFu, "Committed pagefile SEC_RESERVE page is writable");
            UnmapViewOfFile(pb);
        }
        pNtClose(psec);
    }

    /*
     * 6. A view that commits pages of a SEC_RESERVE pagefile section leaves them committed for the next view.
     *    ZGC on Windows commits its granule pagefile mappings through one view, unmaps it, then maps the
     *    committed granule into a placeholder with MapViewOfFile3. The section keeps both the committed state
     *    and the page contents, and the replacement view is writable at once.
     */
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    PFN_VirtualAlloc2 pVirtualAlloc2 = kb ? (PFN_VirtualAlloc2)GetProcAddress(kb, "VirtualAlloc2") : nullptr;
    PFN_MapViewOfFile3 pMapViewOfFile3 = kb ? (PFN_MapViewOfFile3)GetProcAddress(kb, "MapViewOfFile3") : nullptr;
    PFN_UnmapViewOfFile2 pUnmapViewOfFile2 = kb ? (PFN_UnmapViewOfFile2)GetProcAddress(kb, "UnmapViewOfFile2") : nullptr;
    check(pVirtualAlloc2 && pMapViewOfFile3 && pUnmapViewOfFile2, "resolved kernelbase placeholder APIs");

    HANDLE zsec = nullptr;
    LARGE_INTEGER zmax = {.QuadPart = 0x10000};
    st = pNtCreateSection(&zsec, SECTION_MAP_READ | SECTION_MAP_WRITE, nullptr, &zmax, PAGE_READWRITE, SEC_RESERVE,
                          nullptr);
    check(st == 0 && zsec != nullptr, "NtCreateSection(SEC_RESERVE, pagefile 64 KiB) for view handoff");
    if (zsec && st == 0) {
        MEMORY_BASIC_INFORMATION zinfo = {};
        /* commit the whole section through one view, the way ZGC commits a granule */
        PVOID tv = nullptr;
        SIZE_T tvs = 0x10000;
        st = pNtMapViewOfSection(zsec, (HANDLE)(LONG_PTR)-1, &tv, 0, 0, nullptr, &tvs, 2, 0, PAGE_NOACCESS);
        check(st == 0 && tv && VirtualQuery(tv, &zinfo, sizeof(zinfo)) && zinfo.State == MEM_RESERVE,
              "fresh pagefile SEC_RESERVE view starts reserved");
        if (st == 0 && tv) {
            LPVOID tc = pVirtualAlloc2 ? pVirtualAlloc2(GetCurrentProcess(), tv, 0x10000, MEM_COMMIT, PAGE_NOACCESS,
                                                        nullptr, 0)
                                       : nullptr;
            check(tc == tv, "VirtualAlloc2(MEM_COMMIT, PAGE_NOACCESS) commits the reserved view");
            check(VirtualQuery(tv, &zinfo, sizeof(zinfo)) && zinfo.State == MEM_COMMIT,
                  "committed view reports MEM_COMMIT before it is unmapped");
            UnmapViewOfFile(tv);
        }
        /* the next view of the section sees the committed pages and can write them at once */
        PVOID zv = nullptr;
        SIZE_T zvs = 0x10000;
        st = pNtMapViewOfSection(zsec, (HANDLE)(LONG_PTR)-1, &zv, 0, 0, nullptr, &zvs, 2, 0, PAGE_READWRITE);
        check(st == 0 && zv != nullptr, "second view of the SEC_RESERVE section maps");
        if (st == 0 && zv) {
            check(VirtualQuery(zv, &zinfo, sizeof(zinfo)) && zinfo.State == MEM_COMMIT,
                  "pages committed through the first view stay committed in the next view");
            volatile BYTE *zb = (volatile BYTE *)zv;
            for (unsigned i = 0; i < 0x10000; i++)
                zb[i] = (BYTE)(i * 7 + 3);
            BOOL ok = TRUE;
            for (unsigned i = 0; i < 0x10000; i++)
                ok = ok && zb[i] == (BYTE)(i * 7 + 3);
            check(ok, "a later view writes and reads back the committed reserved pages");
            UnmapViewOfFile(zv);
        }
        /* map it again to show the contents belong to the section, not to one view */
        PVOID z3 = nullptr;
        SIZE_T z3s = 0x10000;
        st = pNtMapViewOfSection(zsec, (HANDLE)(LONG_PTR)-1, &z3, 0, 0, nullptr, &z3s, 2, 0, PAGE_READONLY);
        if (st == 0 && z3) {
            volatile BYTE *zb = (volatile BYTE *)z3;
            BOOL ok = zb[0] == 3 && zb[4095] == (BYTE)((4095 * 7 + 3) & 0xFF) &&
                      zb[0xFFFF] == (BYTE)((0xFFFF * 7 + 3) & 0xFF);
            check(ok, "page contents committed in a SEC_RESERVE section outlive the view");
            UnmapViewOfFile(z3);
        } else {
            check(FALSE, "third view of the SEC_RESERVE section maps");
        }
        /* the ZGC sequence: placeholder range split into page placeholders, each replaced by a view of the
         * committed section, then written through the replacement views */
        PVOID ph = pVirtualAlloc2 ? pVirtualAlloc2(GetCurrentProcess(), nullptr, 0x10000,
                                                   MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)
                                  : nullptr;
        check(ph != nullptr, "reserve a 64 KiB placeholder range");
        if (ph) {
            BOOL split = TRUE;
            for (unsigned off = 0; off + 0x1000 < 0x10000; off += 0x1000)
                split = split && VirtualFree((BYTE *)ph + off, 0x1000, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
            check(split, "split the placeholder into page sized placeholders");
            BOOL replaced = TRUE;
            for (unsigned off = 0; off < 0x10000; off += 0x1000) {
                PVOID r = pMapViewOfFile3 ? pMapViewOfFile3(zsec, GetCurrentProcess(), (BYTE *)ph + off, off, 0x1000,
                                                            MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)
                                          : nullptr;
                replaced = replaced && r == (PVOID)((BYTE *)ph + off);
            }
            check(replaced, "MapViewOfFile3 replaces page placeholders with views of committed pages");
            check(VirtualQuery(ph, &zinfo, sizeof(zinfo)) && zinfo.State == MEM_COMMIT,
                  "replacement view reports MEM_COMMIT");
            volatile BYTE *pb = (volatile BYTE *)ph;
            BOOL ok = pb[0] == 3 && pb[4095] == (BYTE)((4095 * 7 + 3) & 0xFF);
            for (unsigned i = 0; i < 0x10000; i++)
                pb[i] = (BYTE)(i ^ 0xA5);
            for (unsigned i = 0; i < 0x10000; i++)
                ok = ok && pb[i] == (BYTE)(i ^ 0xA5);
            check(ok, "replacement views of committed pages are readable and writable at once");
            BOOL restored = TRUE;
            for (unsigned off = 0; off < 0x10000; off += 0x1000)
                restored = restored && pUnmapViewOfFile2 != nullptr &&
                           pUnmapViewOfFile2(GetCurrentProcess(), (BYTE *)ph + off, MEM_PRESERVE_PLACEHOLDER);
            check(restored, "UnmapViewOfFile2(MEM_PRESERVE_PLACEHOLDER) restores the page placeholders");
            check(VirtualFree(ph, 0x10000, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS),
                  "coalesce the restored placeholders");
            check(VirtualFree(ph, 0, MEM_RELEASE), "release the placeholder range");
        }
        pNtClose(zsec);
    }

    CloseHandle(hf);
    DeleteFileW(path);
    if (!failures)
        check(TRUE, "REGRESSION PASS section-reserve-view");
    ExitProcess(failures ? 1 : 0);
}
