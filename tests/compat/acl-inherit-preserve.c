/*
 * A protected DACL set from a merged list keeps the inherited ACEs the caller passed, and the two letter
 * SDDL aliases resolve through LookupAccountNameW, as the UU Remote installer relies on.
 */
#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>
#define PROTECTED_DACL_SECURITY_INFORMATION 0x80000000u
__declspec(dllimport) DWORD WINAPI GetNamedSecurityInfoW(LPCWSTR, int, DWORD, PSID *, PSID *, PACL *, PACL *,
                                                         PSECURITY_DESCRIPTOR *);
__declspec(dllimport) DWORD WINAPI SetNamedSecurityInfoW(LPWSTR, int, DWORD, PSID, PSID, PACL, PACL);
__declspec(dllimport) BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD,
                                                                                       PSECURITY_DESCRIPTOR *, PULONG);
__declspec(dllimport) BOOL WINAPI ConvertStringSidToSidW(LPCWSTR, PSID *);
__declspec(dllimport) BOOL WINAPI LookupAccountNameW(LPCWSTR, LPCWSTR, PSID, LPDWORD, LPWSTR, LPDWORD, int *);
__declspec(dllimport) DWORD WINAPI SetEntriesInAclW(ULONG, PVOID, PACL, PACL *);

typedef struct { struct TRUSTEE_W *pMultipleTrustee; DWORD MultipleTrusteeOperation, TrusteeForm, TrusteeType; void *ptstrName; } TRUSTEE_W;
typedef struct { DWORD grfAccessPermissions, grfAccessMode, grfInheritance; TRUSTEE_W Trustee; } EXPLICIT_ACCESS_W;

static unsigned fails;
static BOOL bytes_equal(const BYTE *x, const BYTE *y, DWORD n) { for (DWORD i = 0; i < n; i++) if (x[i] != y[i]) return FALSE; return TRUE; }
static BOOL sid_equal(PSID a, PSID b) {
    const BYTE *x = (const BYTE *)a, *y = (const BYTE *)b;
    if (!x || !y || x[0] != y[0] || x[1] != y[1] || !bytes_equal(x + 2, y + 2, 6)) return FALSE;
    return bytes_equal(x + 8, y + 8, (DWORD)x[1] * 4);
}
static BOOL weq(const WCHAR *a, const WCHAR *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void out(const char *s) {
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void check(BOOL ok, const char *s) {
    out(ok ? "PASS " : "FAIL ");
    out(s);
    out("\r\n");
    if (!ok) fails++;
}
static void copy(WCHAR *d, const WCHAR *s) { while ((*d++ = *s++)) ; }
static void append(WCHAR *d, const WCHAR *s) { while (*d) d++; copy(d, s); }
static BOOL has_sid(PACL acl, PSID sid, ACCESS_MASK mask) {
    if (!acl) return FALSE;
    const BYTE *ace = (const BYTE *)(acl + 1);
    for (WORD i = 0; i < acl->AceCount; i++, ace += *(const WORD *)(ace + 2)) {
        if ((ace[0] == 0 || ace[0] == 1) && *(const DWORD *)(ace + 4) == mask && sid_equal((PSID)(ace + 8), sid))
            return TRUE;
    }
    return FALSE;
}
static DWORD set_dacl(const WCHAR *path, const WCHAR *sddl, DWORD extra) {
    PSECURITY_DESCRIPTOR sd = 0;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, 1, &sd, 0)) return GetLastError();
    PACL acl = (PACL)((BYTE *)sd + ((SECURITY_DESCRIPTOR_RELATIVE *)sd)->Dacl);
    DWORD e = SetNamedSecurityInfoW((LPWSTR)path, 1, DACL_SECURITY_INFORMATION | extra, 0, 0, acl, 0);
    LocalFree(sd);
    return e;
}
static BOOL alias(const WCHAR *name, const WCHAR *expected, const WCHAR *domain) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD len = sizeof(sid), dlen = 64;
    WCHAR d[64];
    int use = 0;
    PSID wsid = 0;
    if (!LookupAccountNameW(0, name, (PSID)sid, &len, d, &dlen, &use)) return FALSE;
    if (!ConvertStringSidToSidW(expected, &wsid)) return FALSE;
    BOOL ok = sid_equal((PSID)sid, wsid) && weq(d, domain);
    LocalFree(wsid);
    return ok;
}
void mainCRTStartup(void) {
    check(alias(L"BU", L"S-1-5-32-545", L"BUILTIN"), "LookupAccountNameW BU resolves to BUILTIN\\Users");
    check(alias(L"AU", L"S-1-5-11", L"NT AUTHORITY"), "LookupAccountNameW AU resolves to Authenticated Users");
    check(alias(L"BA", L"S-1-5-32-544", L"BUILTIN"), "LookupAccountNameW BA resolves to BUILTIN\\Administrators");
    check(alias(L"SY", L"S-1-5-18", L"NT AUTHORITY"), "LookupAccountNameW SY resolves to SYSTEM");
    {
        BYTE sid[SECURITY_MAX_SID_SIZE]; WCHAR d[64]; DWORD len = sizeof(sid), dlen = 64; int use = 0;
        BOOL ok = !LookupAccountNameW(0, L"ZZ", (PSID)sid, &len, d, &dlen, &use) && GetLastError() == 1332;
        check(ok, "LookupAccountNameW unknown two letter alias is unmapped");
        len = sizeof(sid); dlen = 64;
        ok = !LookupAccountNameW(0, L"OTHER\\BU", (PSID)sid, &len, d, &dlen, &use);
        check(ok, "LookupAccountNameW alias with another domain is rejected");
    }

    WCHAR temp[MAX_PATH], root[MAX_PATH], bin[MAX_PATH], moved[MAX_PATH], sub[MAX_PATH], sub2[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    root[0] = 0; copy(root, temp); append(root, L"mime-acl-inherit-probe");
    DeleteFileW(root); RemoveDirectoryW(root);
    check(CreateDirectoryW(root, 0), "create fixture root");
    const WCHAR *parent_sddl = L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;AU)(A;OICI;0x1301bf;;;BU)";
    check(set_dacl(root, parent_sddl, PROTECTED_DACL_SECURITY_INFORMATION) == 0, "set fixture parent DACL");

    bin[0] = 0; copy(bin, root); append(bin, L"\\bin");
    moved[0] = 0; copy(moved, root); append(moved, L"\\bin-old");
    check(CreateDirectoryW(bin, 0), "create child inheriting parent DACL");
    PACL before = 0; PSECURITY_DESCRIPTOR bsd = 0;
    DWORD e = GetNamedSecurityInfoW(bin, 1, DACL_SECURITY_INFORMATION, 0, 0, &before, 0, &bsd);
    check(e == 0 && before && before->AceCount == 4, "child inherits four ACEs");

    PSID au = 0, bu = 0, sy = 0, ba = 0;
    ConvertStringSidToSidW(L"S-1-5-11", &au);
    ConvertStringSidToSidW(L"S-1-5-32-545", &bu);
    ConvertStringSidToSidW(L"S-1-5-18", &sy);
    ConvertStringSidToSidW(L"S-1-5-32-544", &ba);
    EXPLICIT_ACCESS_W entries[2] = {};
    WCHAR n_au[3] = L"AU", n_bu[3] = L"BU";
    entries[0].grfAccessPermissions = 0x1200a9;
    entries[0].grfAccessMode = 1; /* GRANT_ACCESS */
    entries[0].grfInheritance = 3; /* OI|CI */
    entries[0].Trustee.TrusteeForm = 1; /* TRUSTEE_IS_NAME */
    entries[0].Trustee.ptstrName = n_au;
    entries[1].grfAccessPermissions = 0x1200a9;
    entries[1].grfAccessMode = 1;
    entries[1].grfInheritance = 3;
    entries[1].Trustee.TrusteeForm = 1;
    entries[1].Trustee.ptstrName = n_bu;
    PACL merged = 0;
    e = before ? SetEntriesInAclW(2, entries, before, &merged) : 99;
    BOOL applied = FALSE;
    check(e == 0 && merged && merged->AceCount == 6, "SetEntriesInAclW resolves BU/AU names and merges");
    if (merged) {
        e = SetNamedSecurityInfoW(bin, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, 0, 0, merged, 0);
        check(e == 0, "apply protected merged DACL");
        applied = e == 0;
        PACL after = 0; PSECURITY_DESCRIPTOR asd = 0;
        e = GetNamedSecurityInfoW(bin, 1, DACL_SECURITY_INFORMATION, 0, 0, &after, 0, &asd);
        check(e == 0 && after && after->AceCount == 6, "protected DACL keeps inherited ACEs");
        check(after && has_sid(after, sy, 0x1f01ff) && has_sid(after, ba, 0x1f01ff) &&
              has_sid(after, au, 0x1200a9) && has_sid(after, bu, 0x1200a9),
              "system and administrator ACEs survive with the new read ACEs");
        if (asd) LocalFree(asd);
        LocalFree(merged);
    }
    if (bsd) LocalFree(bsd);
    LocalFree(before);

    SetLastError(0);
    BOOL renamed = MoveFileExW(bin, moved, 0);
    check(renamed && applied, "restricted child renames once admin ACEs are preserved");

    /* DisableFileInheritance style: set the queried effective DACL back as protected. */
    if (renamed) {
        sub[0] = 0; copy(sub, moved); append(sub, L"\\sub");
        sub2[0] = 0; copy(sub2, moved); append(sub2, L"\\sub-old");
        check(CreateDirectoryW(sub, 0), "create grandchild under restricted child");
        PACL g = 0; PSECURITY_DESCRIPTOR gsd = 0;
        e = GetNamedSecurityInfoW(sub, 1, DACL_SECURITY_INFORMATION, 0, 0, &g, 0, &gsd);
        WORD gc = e == 0 && g ? g->AceCount : 0;
        check(e == 0 && g && gc == 6, "grandchild inherits the six ACEs");
        if (e == 0 && g) {
            e = SetNamedSecurityInfoW(sub, 1, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, 0, 0, g, 0);
            check(e == 0, "protected set of the queried DACL succeeds");
            PACL g2 = 0; PSECURITY_DESCRIPTOR gsd2 = 0;
            e = GetNamedSecurityInfoW(sub, 1, DACL_SECURITY_INFORMATION, 0, 0, &g2, 0, &gsd2);
            check(e == 0 && g2 && g2->AceCount == gc && has_sid(g2, ba, 0x1f01ff),
                  "protected set keeps the queried inherited ACEs");
            if (gsd2) LocalFree(gsd2);
            if (g2) LocalFree(g2);
            SetLastError(0);
            BOOL moved_sub = MoveFileExW(sub, sub2, 0);
            check(moved_sub, "grandchild renames after protected set");
            if (moved_sub) { set_dacl(sub2, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION); RemoveDirectoryW(sub2); }
            else { set_dacl(sub, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION); RemoveDirectoryW(sub); }
        }
        if (gsd) LocalFree(gsd);
        if (g) LocalFree(g);
        set_dacl(moved, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION);
        RemoveDirectoryW(moved);
    } else {
        set_dacl(bin, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION);
        RemoveDirectoryW(bin);
    }
    set_dacl(root, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION);
    RemoveDirectoryW(root);
    out(fails ? "ACL INHERIT PRESERVE REGRESSION FAIL\r\n" : "ACL INHERIT PRESERVE REGRESSION PASS\r\n");
    ExitProcess(fails ? 1 : 0);
}
