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

static void test_utf8_boundaries(void)
{
    char bytes[68], out[68];
    WCHAR wide[68];
    BOOL ok = TRUE;
    for (int n = 1; n <= 65; n++) {
        for (int i = 0; i < n; i++)
            bytes[i] = (char)(i == n / 2 ? 0 : 'A' + i % 26);
        wide[n] = 0xdead;
        out[n] = '!';
        ok &= MultiByteToWideChar(CP_UTF8, 0, bytes, n, nullptr, 0) == n;
        ok &= MultiByteToWideChar(CP_UTF8, 0, bytes, n, wide, n) == n && wide[n] == 0xdead;
        ok &= WideCharToMultiByte(CP_UTF8, 0, wide, n, nullptr, 0, nullptr, nullptr) == n;
        ok &= WideCharToMultiByte(CP_UTF8, 0, wide, n, out, n, nullptr, nullptr) == n && out[n] == '!';
        for (int i = 0; i < n; i++)
            ok &= wide[i] == (WCHAR)bytes[i] && out[i] == bytes[i];
        if (n == 1)
            continue;
        out[n - 1] = '!';
        ok &= !WideCharToMultiByte(CP_UTF8, 0, wide, n, out, n - 1, nullptr, nullptr) &&
              GetLastError() == ERROR_INSUFFICIENT_BUFFER && out[n - 1] == '!';
        wide[n - 1] = 0xdead;
        ok &= !MultiByteToWideChar(CP_UTF8, 0, bytes, n, wide, n - 1) &&
              GetLastError() == ERROR_INSUFFICIENT_BUFFER && wide[n - 1] == 0xdead;
    }
    check(ok, "explicit lengths 1..65, embedded NUL, size queries, exact and short outputs");

    static const char invalid[][5] = {"\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                                      "\xe4\xb8", "\xf0\x9f\x98", "\x80", "\xff"};
    ok = TRUE;
    for (UINT i = 0; i < ARRAYSIZE(invalid); i++) {
        int n = lstrlenA(invalid[i]);
        ok &= !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, invalid[i], n, wide, 68) &&
              GetLastError() == ERROR_NO_UNICODE_TRANSLATION;
        ok &= MultiByteToWideChar(CP_UTF8, 0, invalid[i], n, wide, 68) > 0 && wide[0] == 0xfffd;
    }
    check(ok, "invalid and truncated UTF-8, strict and replacement modes");

    WCHAR pair[] = {0xd83d, 0xde00};
    out[3] = '!';
    wide[1] = 0xdead;
    check(WideCharToMultiByte(CP_UTF8, 0, pair, 2, nullptr, 0, nullptr, nullptr) == 4 &&
              !WideCharToMultiByte(CP_UTF8, 0, pair, 2, out, 3, nullptr, nullptr) &&
              GetLastError() == ERROR_INSUFFICIENT_BUFFER && out[3] == '!' &&
              WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, pair, 2, out, 4, nullptr, nullptr) == 4 &&
              MultiByteToWideChar(CP_UTF8, 0, out, 4, nullptr, 0) == 2 &&
              !MultiByteToWideChar(CP_UTF8, 0, out, 4, wide, 1) && GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
              wide[1] == 0xdead && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out, 4, wide, 2) == 2 &&
              wide[0] == pair[0] && wide[1] == pair[1], "surrogate pair at output boundary");
    for (int i = 0; i < 2; i++)
        check(!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, pair + i, 1, out, 4, nullptr, nullptr) &&
                  GetLastError() == ERROR_NO_UNICODE_TRANSLATION &&
                  WideCharToMultiByte(CP_UTF8, 0, pair + i, 1, out, 4, nullptr, nullptr) == 3 &&
                  (BYTE)out[0] == 0xef && (BYTE)out[1] == 0xbf && (BYTE)out[2] == 0xbd, "isolated surrogate");

    /* The public API rejects identical pointers. Preserve forward conversion
     * for overlapping ranges with output safely behind the unread input. */
    char *alias = (char *)wide;
    check(!MultiByteToWideChar(CP_UTF8, 0, alias, 4, wide, 4) && GetLastError() == ERROR_INVALID_PARAMETER &&
              !WideCharToMultiByte(CP_UTF8, 0, wide, 4, alias, 4, nullptr, nullptr) &&
              GetLastError() == ERROR_INVALID_PARAMETER, "identical input and output");
    for (int i = 0; i < 24; i++)
        alias[24 + i] = (char)('A' + i);
    ok = MultiByteToWideChar(CP_UTF8, 0, alias + 24, 24, wide, 24) == 24;
    for (int i = 0; i < 24; i++)
        ok &= wide[i] == 'A' + i;
    ok &= WideCharToMultiByte(CP_UTF8, 0, wide + 1, 23, alias, 23, nullptr, nullptr) == 23;
    for (int i = 0; i < 23; i++)
        ok &= alias[i] == 'B' + i;
    check(ok, "partially overlapping conversion buffers");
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

    test_utf8_boundaries();
    check(!failures, "U1 NLS UTF-8 REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
