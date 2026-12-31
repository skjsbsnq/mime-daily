/* Regression for Batch 5B VFS deferred attribute-only handles, attribute+SD caching,
 * share-mode enforcement on deferred handles, concurrent-write invalidation, rename-by-id
 * fallback, kind mismatch checks, ACL epoch invalidation, and Z: host-drive access. */
#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>

#define PROTECTED_DACL_SECURITY_INFORMATION 0x80000000u

__declspec(dllimport) DWORD WINAPI SetNamedSecurityInfoW(LPWSTR, int, DWORD, PSID, PSID, PACL, PACL);
__declspec(dllimport) BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD,
                                                                                       PSECURITY_DESCRIPTOR *, PULONG);
__declspec(dllimport) BOOL WINAPI GetFileInformationByHandleEx(HANDLE, int, LPVOID, DWORD);

typedef struct _MY_FILE_BASIC_INFO {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    DWORD FileAttributes;
} MY_FILE_BASIC_INFO;

typedef struct _MY_FILE_STANDARD_INFO {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    DWORD NumberOfLinks;
    BOOLEAN DeletePending;
    BOOLEAN Directory;
} MY_FILE_STANDARD_INFO;

typedef struct _MY_FILE_ID_INFO {
    ULONGLONG VolumeSerialNumber;
    BYTE FileId[16];
} MY_FILE_ID_INFO;

static unsigned failures;

static void zero_mem(void *dst, SIZE_T n)
{
    volatile BYTE *p = (volatile BYTE *)dst;
    for (SIZE_T i = 0; i < n; i++)
        p[i] = 0;
}

static void out(const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, nullptr);
}

static void check(BOOL ok, const char *msg)
{
    out(ok ? "PASS " : "FAIL ");
    out(msg);
    out("\r\n");
    if (!ok)
        failures++;
}

static void copy(WCHAR *d, LPCWSTR s)
{
    while ((*d++ = *s++))
        ;
}

static void append(WCHAR *d, LPCWSTR s)
{
    while (*d)
        d++;
    copy(d, s);
}

static void warm_attr(LPCWSTR p)
{
    for (int i = 0; i < 4; i++)
        GetFileAttributesW(p);
}

void mainCRTStartup(void)
{
    /* A relocated C: is a symlink on the host, not a reparse point in the guest. The
     * deferred open and the name recheck must agree on the root's file identity. */
    ULARGE_INTEGER available, total, free_bytes;
    check(GetDiskFreeSpaceExW(L"C:\\", &available, &total, &free_bytes) && total.QuadPart &&
              available.QuadPart <= free_bytes.QuadPart && free_bytes.QuadPart <= total.QuadPart,
          "GetDiskFreeSpaceExW opens the system volume root");
    DWORD sectors, bytes, free_clusters, clusters;
    check(GetDiskFreeSpaceW(L"C:\\", &sectors, &bytes, &free_clusters, &clusters) && sectors && bytes &&
              clusters && free_clusters <= clusters,
          "GetDiskFreeSpaceW reports the system volume geometry");

    WCHAR temp[MAX_PATH], root[MAX_PATH], f1[MAX_PATH], f2[MAX_PATH], f3[MAX_PATH], sub[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"v5b", 0, root))
        ExitProcess(2);
    DeleteFileW(root);
    check(CreateDirectoryW(root, nullptr), "create isolated temp directory");

    copy(f1, root); append(f1, L"\\alpha.txt");
    copy(f2, root); append(f2, L"\\beta.txt");
    copy(f3, root); append(f3, L"\\moved.txt");
    copy(sub, root); append(sub, L"\\subdir");
    check(CreateDirectoryW(sub, nullptr), "create subdir fixture");

    /* Create two regular files. */
    DWORD w = 0;
    HANDLE hw = CreateFileW(f1, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hw != INVALID_HANDLE_VALUE && WriteFile(hw, "hello-batch5b", 13, &w, nullptr) && w == 13,
          "create alpha.txt with 13 bytes");
    if (hw != INVALID_HANDLE_VALUE)
        CloseHandle(hw);

    hw = CreateFileW(f2, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hw != INVALID_HANDLE_VALUE && WriteFile(hw, "other", 5, &w, nullptr) && w == 5,
          "create beta.txt with 5 bytes");
    if (hw != INVALID_HANDLE_VALUE)
        CloseHandle(hw);

    /* Warm attribute cache (so directory gets watched), then exercise repeated deferred open+query+close. */
    warm_attr(f1);
    BOOL all_ok = TRUE;
    for (int i = 0; i < 8; i++) {
        HANDLE hd = CreateFileW(f1, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hd == INVALID_HANDLE_VALUE) {
            all_ok = FALSE;
            break;
        }
        BY_HANDLE_FILE_INFORMATION bi;
        MY_FILE_BASIC_INFO fb;
        MY_FILE_STANDARD_INFO fs;
        MY_FILE_ID_INFO fi;
        zero_mem(&bi, sizeof(bi));
        zero_mem(&fb, sizeof(fb));
        zero_mem(&fs, sizeof(fs));
        zero_mem(&fi, sizeof(fi));
        BOOL q1 = GetFileInformationByHandle(hd, &bi) && bi.nFileSizeLow == 13 && bi.nFileSizeHigh == 0;
        BOOL q2 = GetFileInformationByHandleEx(hd, 0 /* FileBasicInfo */, &fb, sizeof(fb));
        BOOL q3 = GetFileInformationByHandleEx(hd, 1 /* FileStandardInfo */, &fs, sizeof(fs)) &&
                  fs.EndOfFile.QuadPart == 13 && !fs.Directory;
        BOOL q4 = GetFileInformationByHandleEx(hd, 18 /* FileIdInfo */, &fi, sizeof(fi));
        CloseHandle(hd);
        if (!q1 || !q2 || !q3 || !q4) {
            all_ok = FALSE;
            break;
        }
    }
    check(all_ok, "repeated deferred attribute-only open and queries succeed with cached attr+SD");

    /* Deferred handle must hold a share count so MoveFileExW(REPLACE_EXISTING) onto it is refused. */
    HANDLE hd_hold = CreateFileW(f1, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hd_hold != INVALID_HANDLE_VALUE, "open deferred handle to hold target file");
    BOOL replaced_while_open = MoveFileExW(f2, f1, MOVEFILE_REPLACE_EXISTING);
    DWORD replace_err = GetLastError();
    check(!replaced_while_open && replace_err == ERROR_ACCESS_DENIED,
          "deferred handle blocks MoveFileExW(REPLACE_EXISTING) with ERROR_ACCESS_DENIED");

    /* Concurrent writer must invalidate deferred OpenInfoWatched so deferred handle sees new size. */
    HANDLE hw2 = CreateFileW(f1, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hw2 != INVALID_HANDLE_VALUE && WriteFile(hw2, "-more!", 6, &w, nullptr) && w == 6,
          "append 6 bytes while deferred handle is open");
    if (hw2 != INVALID_HANDLE_VALUE)
        CloseHandle(hw2);
    BY_HANDLE_FILE_INFORMATION bi_after;
    zero_mem(&bi_after, sizeof(bi_after));
    check(GetFileInformationByHandle(hd_hold, &bi_after) && bi_after.nFileSizeLow == 19,
          "deferred handle immediately sees size grown to 19 bytes");

    /* Rename file while deferred handle is still open; ensure_host by FileId must still resolve it. */
    check(MoveFileExW(f1, f3, 0), "rename alpha.txt to moved.txt while deferred handle open");
    BY_HANDLE_FILE_INFORMATION bi_moved;
    zero_mem(&bi_moved, sizeof(bi_moved));
    check(GetFileInformationByHandle(hd_hold, &bi_moved) && bi_moved.nFileSizeLow == 19,
          "deferred handle still queries attributes after file renamed (ensure_host by id)");
    CloseHandle(hd_hold);

    /* Now rename beta.txt over moved.txt after closing deferred handle: must succeed. */
    check(MoveFileExW(f2, f3, MOVEFILE_REPLACE_EXISTING), "MoveFileExW(REPLACE_EXISTING) succeeds after deferred handle closed");

    /* Kind checks on cached entries: directory vs non-directory. */
    warm_attr(sub);
    warm_attr(f3);
    HANDLE h_dir_ok = CreateFileW(sub, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    check(h_dir_ok != INVALID_HANDLE_VALUE, "deferred open on cached directory succeeds");
    if (h_dir_ok != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION bi_dir;
        zero_mem(&bi_dir, sizeof(bi_dir));
        check(GetFileInformationByHandle(h_dir_ok, &bi_dir) && (bi_dir.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY),
              "deferred directory handle reports FILE_ATTRIBUTE_DIRECTORY");
        CloseHandle(h_dir_ok);
    }
    /* Opening a cached directory WITHOUT FILE_FLAG_BACKUP_SEMANTICS (sets FILE_NON_DIRECTORY_FILE) must fail. */
    HANDLE h_dir_bad = CreateFileW(sub, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(h_dir_bad == INVALID_HANDLE_VALUE, "non-directory deferred open on cached directory fails");
    if (h_dir_bad != INVALID_HANDLE_VALUE)
        CloseHandle(h_dir_bad);

    /* Security descriptor epoch invalidation on cached deferred opens. */
    PSECURITY_DESCRIPTOR orig_sd = nullptr, deny_sd = nullptr;
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(
              L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", 1, &orig_sd, nullptr) &&
              ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:PAI", 1, &deny_sd, nullptr),
          "build allow and protected-empty descriptors");
    if (orig_sd && deny_sd) {
        /* Warm cached SD on f3 via deferred open. */
        HANDLE h1 = CreateFileW(f3, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(h1 != INVALID_HANDLE_VALUE, "warm cached SD on moved.txt");
        if (h1 != INVALID_HANDLE_VALUE)
            CloseHandle(h1);
        /* Set protected empty DACL on root and f3; bump MimeFsSecurityEpoch. */
        PACL empty_acl = (PACL)((BYTE *)deny_sd + ((SECURITY_DESCRIPTOR_RELATIVE *)deny_sd)->Dacl);
        PACL allow_acl = (PACL)((BYTE *)orig_sd + ((SECURITY_DESCRIPTOR_RELATIVE *)orig_sd)->Dacl);
        DWORD se = SetNamedSecurityInfoW(f3, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                         nullptr, nullptr, empty_acl, nullptr);
        check(se == 0, "apply protected empty DACL to moved.txt");
        /* Opening for GENERIC_READ must be denied; cached SD must NOT bypass security check. */
        HANDLE h_denied = CreateFileW(f3, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(h_denied == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED,
              "SD epoch invalidation denies GENERIC_READ after DACL tightened");
        if (h_denied != INVALID_HANDLE_VALUE)
            CloseHandle(h_denied);
        /* Restore allow DACL so cleanup succeeds. */
        check(SetNamedSecurityInfoW(f3, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, allow_acl, nullptr) == 0,
              "restore allow DACL on moved.txt");
    }
    if (orig_sd)
        LocalFree(orig_sd);
    if (deny_sd)
        LocalFree(deny_sd);

    /* Z: drive mapping check: Z:\ must exist as a directory and be enumerable with DIR_BATCH=64. */
    DWORD z_attr = GetFileAttributesW(L"Z:\\");
    check(z_attr != INVALID_FILE_ATTRIBUTES && (z_attr & FILE_ATTRIBUTE_DIRECTORY), "Z:\\ root is a valid directory");
    WIN32_FIND_DATAW fd;
    zero_mem(&fd, sizeof(fd));
    HANDLE hf = FindFirstFileW(L"Z:\\*", &fd);
    int z_count = 0;
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            z_count++;
        } while (z_count < 200 && FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    check(hf != INVALID_HANDLE_VALUE && z_count >= 3, "Z:\\* enumerates host root entries cleanly");

    /* Cleanup isolated fixtures. */
    check(DeleteFileW(f3), "delete moved.txt");
    check(RemoveDirectoryW(sub), "remove subdir");
    check(RemoveDirectoryW(root), "remove temp root");

    out(failures ? "VFS DEFERRED OPEN REGRESSION FAIL\r\n" : "VFS DEFERRED OPEN REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
