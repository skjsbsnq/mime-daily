#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    check(GetACP() == CP_UTF8 && GetOEMCP() == CP_UTF8,
          "activeCodePage manifest selects UTF-8 process code pages");

    WCHAR text[16] = {};
    static const char ascii[] = "hello";
    int n = MultiByteToWideChar(CP_ACP, MB_PRECOMPOSED | MB_ERR_INVALID_CHARS, ascii, -1, text, ARRAYSIZE(text));
    check(n == 6 && text[0] == L'h' && text[4] == L'o',
          "CP_ACP under UTF-8 manifest accepts CRT precomposed composition flag");

    SetLastError(0);
    check(!MultiByteToWideChar(CP_ACP, MB_PRECOMPOSED | MB_COMPOSITE, ascii, -1, text, ARRAYSIZE(text)) &&
              GetLastError() == ERROR_INVALID_FLAGS,
          "CP_ACP under UTF-8 manifest still rejects precomposed and composite together");

    SetLastError(0);
    check(!MultiByteToWideChar(CP_UTF8, MB_PRECOMPOSED, ascii, -1, text, ARRAYSIZE(text)) &&
              GetLastError() == ERROR_INVALID_FLAGS,
          "explicit CP_UTF8 rejects table composition flags");

    static const char e_acute[] = "\xC3\xA9";
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e_acute, 2, text, ARRAYSIZE(text));
    check(n == 1 && text[0] == 0x00E9, "explicit CP_UTF8 decodes valid UTF-8");

    SetLastError(0);
    check(!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xFF", 1, text, ARRAYSIZE(text)) &&
              GetLastError() == ERROR_NO_UNICODE_TRANSLATION,
          "explicit CP_UTF8 rejects invalid bytes with validation enabled");

    check(SetThreadLocale(LOCALE_INVARIANT), "set invariant thread locale");
    SetLastError(0);
    n = MultiByteToWideChar(CP_THREAD_ACP, MB_USEGLYPHCHARS, ascii, -1, text, ARRAYSIZE(text));
    check(n == 6 && text[0] == L'h',
          "CP_THREAD_ACP pseudo code page accepts table flag when resolving to UTF-8");

    static const WCHAR sample[] = L"hello";
    char narrow[16] = {};
    char default_char[2] = { '?', 0 };
    BOOL used_default = TRUE;
    SetLastError(0);
    n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, sample, -1, narrow, sizeof(narrow),
                            default_char, &used_default);
    check(n == 6 && lstrcmpA(narrow, "hello") == 0 && !used_default,
          "CP_ACP under UTF-8 manifest accepts and ignores table default/best-fit arguments");
    check(!WideCharToMultiByte(CP_UTF8, 0, sample, -1, narrow, sizeof(narrow), default_char, nullptr) &&
              GetLastError() == ERROR_INVALID_PARAMETER,
          "explicit CP_UTF8 still rejects a default character argument");
    SetLastError(0);
    check(!WideCharToMultiByte(CP_UTF8, WC_NO_BEST_FIT_CHARS, sample, -1, narrow, sizeof(narrow), nullptr,
                               nullptr) &&
              GetLastError() == ERROR_INVALID_FLAGS,
          "explicit CP_UTF8 still rejects table conversion flags");

    check(!failures, "U1 NLS UTF-8 REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
