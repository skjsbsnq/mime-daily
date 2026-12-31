#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

typedef struct UText UText;
typedef struct UBreakIterator UBreakIterator;
typedef UText *(__cdecl *UTEXT_OPEN_UTF8)(UText *, const char *, int64_t, int32_t *);
typedef void (__cdecl *UTEXT_CLOSE)(UText *);
typedef UBreakIterator *(__cdecl *UBRK_OPEN)(int32_t, const char *, const void *, int32_t, int32_t *);
typedef void (__cdecl *UBRK_SET_UTEXT)(UBreakIterator *, UText *, int32_t *);
typedef int32_t (__cdecl *UBRK_FIRST)(UBreakIterator *);
typedef int32_t (__cdecl *UBRK_NEXT)(UBreakIterator *);
typedef int32_t (__cdecl *UBRK_RULE_STATUS)(UBreakIterator *);
typedef void (__cdecl *UBRK_CLOSE)(UBreakIterator *);

static int s32_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void mainCRTStartup(void)
{
    WCHAR sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, RTL_NUMBER_OF(sys));
    WCHAR path[MAX_PATH];
    lstrcpyW(path, sys);
    lstrcatW(path, L"\\icu.dll");
    WIN32_FILE_ATTRIBUTE_DATA attr;
    check(GetFileAttributesExW(path, GetFileExInfoStandard, &attr), "System32\\icu.dll exists");

    /* A successful system probe makes CoreCLR require the full globalization API. */
    SetLastError(0);
    HMODULE probe = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    check(!probe && GetLastError() == ERROR_MOD_NOT_FOUND, "a bare system ICU probe allows NLS fallback");
    HMODULE icu = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    check(icu != nullptr, "System32\\icu.dll loads");
    SetLastError(0);
    probe = LoadLibraryExW(L"ICU.DLL", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    check(!probe && GetLastError() == ERROR_MOD_NOT_FOUND, "the line-break module cannot satisfy a later ICU probe");
    UTEXT_OPEN_UTF8 open_utf8 = icu ? (void *)GetProcAddress(icu, "utext_openUTF8") : nullptr;
    UTEXT_CLOSE close_text = icu ? (void *)GetProcAddress(icu, "utext_close") : nullptr;
    UBRK_OPEN open_brk = icu ? (void *)GetProcAddress(icu, "ubrk_open") : nullptr;
    UBRK_SET_UTEXT set_text = icu ? (void *)GetProcAddress(icu, "ubrk_setUText") : nullptr;
    UBRK_FIRST first = icu ? (void *)GetProcAddress(icu, "ubrk_first") : nullptr;
    UBRK_NEXT next = icu ? (void *)GetProcAddress(icu, "ubrk_next") : nullptr;
    UBRK_RULE_STATUS rule_status = icu ? (void *)GetProcAddress(icu, "ubrk_getRuleStatus") : nullptr;
    UBRK_CLOSE close_brk = icu ? (void *)GetProcAddress(icu, "ubrk_close") : nullptr;
    check(open_utf8 && close_text && open_brk && set_text && first && next && rule_status && close_brk,
          "line breaking exports are present");

    if (open_utf8 && close_text && open_brk && set_text && first && next && rule_status && close_brk) {
        int32_t status = 0;
        UBreakIterator *bi = open_brk(2, nullptr, nullptr, 0, &status);
        check(bi != nullptr && status <= 0, "ubrk_open for lines succeeds without text");
        const char *text = "Hello world\nsecond line\r\nthird";
        UText *ut = open_utf8(nullptr, text, -1, &status);
        check(ut != nullptr && status <= 0, "utext_openUTF8 accepts UTF-8 text");
        set_text(bi, ut, &status);
        check(status <= 0 && first(bi) == 0, "ubrk_first starts at zero");
        int32_t pos[16];
        BOOL hard[16];
        unsigned count = 0;
        int32_t p;
        while (count < RTL_NUMBER_OF(pos) && (p = next(bi)) != -1) {
            pos[count] = p;
            hard[count] = rule_status(bi) >= 100;
            count++;
        }
        static const int32_t expected[] = {6, 12, 19, 25, 30};
        BOOL same = count == 5;
        for (unsigned i = 0; same && i < count; i++)
            same = pos[i] == expected[i];
        check(same, "ASCII words break at spaces and hard newlines");
        BOOL hard_ok = count == 5 && !hard[0] && hard[1] && !hard[2] && hard[3] && !hard[4];
        check(hard_ok, "hard newline rule status is reported");

        set_text(bi, nullptr, &status);
        check(status == 1, "ubrk_setUText rejects a null text");
        status = 0;
        const char *cjk = "测试文本，换行。abc";
        UText *cut = open_utf8(nullptr, cjk, -1, &status);
        set_text(bi, cut, &status);
        first(bi);
        int32_t cpos[32];
        unsigned ccount = 0;
        while (ccount < RTL_NUMBER_OF(cpos) && (p = next(bi)) != -1)
            cpos[ccount++] = p;
        BOOL cjk_ok = ccount == 7;
        static const int32_t cjk_expected[] = {3, 6, 9, 15, 18, 24, 27};
        for (unsigned i = 0; cjk_ok && i < ccount; i++) {
            /* UTF-8 characters stay whole, and no break may precede a closing comma/full stop. */
            int32_t at = cpos[i];
            if (at != cjk_expected[i] || at <= 0 || at > (int32_t)lstrlenA(cjk))
                cjk_ok = FALSE;
            else if (at < (int32_t)lstrlenA(cjk) && ((unsigned char)cjk[at] & 0xc0) == 0x80)
                cjk_ok = FALSE;
        }
        check(cjk_ok, "CJK text breaks between characters without splitting before punctuation");
        close_text(cut);
        close_text(ut);
        close_brk(bi);
    }
    check(!failures, "ICU LINE BREAK REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
