#ifndef BATCH28_CHECK_H
#define BATCH28_CHECK_H
#include <mime/win32/winbase.h>

static void message(const char *s)
{
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &n, nullptr);
}

#define REQUIRE(expr) do { if (!(expr)) { message("FAIL " #expr "\r\n"); ExitProcess(1); } } while (0)

static void expect_result(LONG actual, LONG expected, const char *call)
{
    if (actual == expected)
        return;
    char code[] = " returned 0x00000000\r\n";
    for (UINT i = 0; i < 8; ++i)
        code[12 + i] = "0123456789abcdef"[((ULONG)actual >> (28 - 4 * i)) & 15];
    message("FAIL ");
    message(call);
    message(code);
    ExitProcess(1);
}
#define EXPECT(expr, value) expect_result((expr), (value), #expr)
#endif
