/* A GL integer64 query must not write beyond the pname's result width. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

#define GL_MAX_TEXTURE_IMAGE_UNITS 0x8872
#define GL_VIEWPORT 0x0BA2
#define GL_DEPTH_RANGE 0x0B70
#define GL_MODELVIEW_MATRIX 0x0BA6
#define GL_INVALID_ENUM 0x0500
#define GL_NO_ERROR 0

static void (WINAPI *get32)(UINT, int *);
static void (WINAPI *get64)(UINT, LONGLONG *);
static UINT (WINAPI *get_error)(void);
static unsigned failures;
static const LONGLONG canary = 0x13579bdf2468ace0LL;

static void check(BOOL ok, const char *label)
{
    DWORD done;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &done, NULL);
    WriteFile(out, label, lstrlenA(label), &done, NULL);
    WriteFile(out, "\r\n", 2, &done, NULL);
    failures += !ok;
}

static void width(UINT pname, unsigned count, const char *label)
{
    int expected[16] = {0};
    LONGLONG actual[18];
    get32(pname, expected);
    BOOL ok = get_error() == GL_NO_ERROR;
    for (unsigned i = 0; i < 18; ++i)
        actual[i] = canary;
    /* Allocate more than required, so even the old version is safe to test. */
    get64(pname, actual + 1);
    ok &= get_error() == GL_NO_ERROR && actual[0] == canary;
    for (unsigned i = 0; i < count; ++i)
        ok &= actual[i + 1] == expected[i];
    for (unsigned i = 1 + count; i < 18; ++i)
        ok &= actual[i] == canary;
    check(ok, label);
}

static BOOL leaves_output_untouched(UINT pname)
{
    LONGLONG output[18];
    for (unsigned i = 0; i < 18; ++i)
        output[i] = canary;
    get64(pname, output + 1);
    for (unsigned i = 0; i < 18; ++i)
        if (output[i] != canary)
            return FALSE;
    return TRUE;
}

void mainCRTStartup(void)
{
    HMODULE gl = LoadLibraryW(L"opengl32.dll");
    HANDLE (WINAPI *create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL (WINAPI *make_current)(HDC, HANDLE) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL (WINAPI *delete_context)(HANDLE) = (void *)GetProcAddress(gl, "wglDeleteContext");
    PROC (WINAPI *get_proc)(const char *) = (void *)GetProcAddress(gl, "wglGetProcAddress");
    get_error = (void *)GetProcAddress(gl, "glGetError");
    get32 = (void *)GetProcAddress(gl, "glGetIntegerv");
    if (!gl || !create || !make_current || !delete_context || !get_proc || !get_error || !get32) {
        check(FALSE, "OpenGL context and state entry points");
        ExitProcess(2);
    }
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(NULL),
                    .lpszClassName = L"GlStateQueryWidth"};
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"GL state query width regression", WS_OVERLAPPEDWINDOW,
                                  20, 20, 128, 128, NULL, NULL, wc.hInstance, NULL);
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = {0};
    if (!window || !dc || !DescribePixelFormat(dc, 1, sizeof(pfd), &pfd) || !SetPixelFormat(dc, 1, &pfd)) {
        check(FALSE, "WGL pixel format");
        ExitProcess(2);
    }
    HANDLE context = create(dc);
    if (!context || !make_current(dc, context)) {
        check(FALSE, "make WGL context current");
        ExitProcess(2);
    }
    get64 = (void *)get_proc("glGetInteger64v");
    if (!get64) {
        check(FALSE, "glGetInteger64v through wglGetProcAddress");
        ExitProcess(2);
    }
    width(GL_MAX_TEXTURE_IMAGE_UNITS, 1, "GL_MAX_TEXTURE_IMAGE_UNITS writes one 64-bit component");
    width(GL_DEPTH_RANGE, 2, "GL_DEPTH_RANGE writes two 64-bit components");
    width(GL_VIEWPORT, 4, "GL_VIEWPORT writes four 64-bit components");
    width(GL_MODELVIEW_MATRIX, 16, "GL_MODELVIEW_MATRIX writes all sixteen 64-bit components");
    BOOL untouched = leaves_output_untouched(0xffffffffu);
    check(get_error() == GL_INVALID_ENUM && untouched, "invalid pname sets GL_INVALID_ENUM without writing");
    check(make_current(NULL, NULL) && leaves_output_untouched(GL_MAX_TEXTURE_IMAGE_UNITS),
          "without a current context the output stays untouched");
    delete_context(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    ExitProcess(failures ? 1 : 0);
}
