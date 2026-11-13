#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>
#define PROTECTED_DACL_SECURITY_INFORMATION 0x80000000u
__declspec(dllimport) DWORD WINAPI GetNamedSecurityInfoW(LPCWSTR, int, DWORD, PSID *, PSID *, PACL *, PACL *,
                                                         PSECURITY_DESCRIPTOR *);
__declspec(dllimport) DWORD WINAPI SetNamedSecurityInfoW(LPWSTR, int, DWORD, PSID, PSID, PACL, PACL);
__declspec(dllimport) BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD,
                                                                                       PSECURITY_DESCRIPTOR *, PULONG);
__declspec(dllimport) BOOL WINAPI SetFileSecurityW(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR);
static unsigned fails;
static void out(const char *s) {
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void check(BOOL ok, const char *s) {
    out(ok ? "PASS " : "FAIL ");
    out(s);
    out("\r\n");
    if (!ok)
        fails++;
}
static void copy(WCHAR *d, const WCHAR *s) {
    while ((*d++ = *s++))
        ;
}
static void append(WCHAR *d, const WCHAR *s) {
    while (*d)
        d++;
    copy(d, s);
}
static void one(const WCHAR *root, const WCHAR *leaf, int mode) {
    BOOL slash = mode != 0;
    WCHAR child[MAX_PATH], spelling[MAX_PATH], grand[MAX_PATH], cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    copy(child, root);
    append(child, L"\\");
    append(child, leaf);
    check(CreateDirectoryW(child, 0), "create child with inherited DACL");
    PACL acl = 0;
    PSECURITY_DESCRIPTOR before = 0;
    DWORD e = GetNamedSecurityInfoW(child, 1, DACL_SECURITY_INFORMATION, 0, 0, &acl, 0, &before);
    check(e == 0 && acl && acl->AceCount > 0, "child initially has nonempty inherited ACL");
    if (e || !acl || !acl->AceCount)
        return;
    copy(spelling, child);
    if (mode == 1)
        for (WCHAR *p = spelling; *p; p++)
            if (*p == '\\')
                *p = '/';
    if (mode == 2) {
        out("CASE relative leaf\r\n");
        SetCurrentDirectoryW(root);
        copy(spelling, leaf);
    }
    if (mode == 3) {
        out("CASE trailing slash\r\n");
        append(spelling, L"/");
    }
    if (mode == 4) {
        out("CASE extended DOS path\r\n");
        copy(spelling, L"\\\\?\\");
        append(spelling, child);
    }
    e = SetNamedSecurityInfoW(spelling, 1, DACL_SECURITY_INFORMATION, 0, 0, acl, 0);
    SetCurrentDirectoryW(cwd);
    check(e == 0, slash ? "forward-slash SetNamedSecurityInfo succeeds" : "backslash SetNamedSecurityInfo succeeds");
    PACL after = 0;
    PSECURITY_DESCRIPTOR sd = 0;
    e = GetNamedSecurityInfoW(child, 1, DACL_SECURITY_INFORMATION, 0, 0, &after, 0, &sd);
    check(e == 0 && after && after->AceCount >= acl->AceCount,
          slash ? "forward-slash update preserves inherited rights" : "backslash update preserves inherited rights");
    copy(grand, child);
    append(grand, L"\\grandchild");
    BOOL made = CreateDirectoryW(grand, 0);
    check(made, slash ? "forward-slash update retains child creation" : "backslash update retains child creation");
    if (made)
        RemoveDirectoryW(grand);
    /* Restore only this disposable fixture's original ACL before cleanup, even on
     * failing builds. */
    ACL empty = {ACL_REVISION, 0, sizeof(ACL), 0, 0};
    check(SetNamedSecurityInfoW(child, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, 0, 0, &empty,
                                0) == 0,
          "set protected empty ACL in fixture");
    check(!CreateDirectoryW(grand, 0) && GetLastError() == 5, "protected empty ACL still denies access");
    check(SetFileSecurityW(child, DACL_SECURITY_INFORMATION, before), "restore fixture ACL");
    if (sd)
        LocalFree(sd);
    LocalFree(before);
    check(RemoveDirectoryW(child), "remove child fixture");
}
void mainCRTStartup(void) {
    WCHAR temp[MAX_PATH], root[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    if (!GetTempFileNameW(temp, L"acl", 0, root))
        ExitProcess(2);
    DeleteFileW(root);
    PSECURITY_DESCRIPTOR sd = 0;
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)",
                                                               1, &sd, 0),
          "build isolated parent descriptor");
    if (!sd)
        ExitProcess(2);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
    check(CreateDirectoryW(root, &sa), "create isolated ACL parent");
    PACL parent_acl = (PACL)((BYTE *)sd + ((SECURITY_DESCRIPTOR_RELATIVE *)sd)->Dacl);
    check(SetNamedSecurityInfoW(root, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, 0, 0,
                                parent_acl, 0) == 0,
          "set parent automatic-inheritance state");
    LocalFree(sd);
    one(root, L"backslash", 0);
    one(root, L"forwardslash", 1);
    one(root, L"relative", 2);
    one(root, L"trailing", 3);
    one(root, L"extended", 4);
    check(RemoveDirectoryW(root), "remove isolated ACL parent");
    out(fails ? "ACL PATH REGRESSION FAIL\r\n" : "ACL PATH REGRESSION PASS\r\n");
    ExitProcess(fails ? 1 : 0);
}
