/* Compile modern compatibility shaders and rasterizer-provided fragment inputs. */
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    if (!ok)
        failures++;
}
static HMODULE ogl;
static void(WINAPI *source)(UINT, int, const char *const *, const int *);
static UINT(WINAPI *shader)(UINT);
static UINT(WINAPI *program)(void);
static void(WINAPI *compile)(UINT), (WINAPI * linkp)(UINT), (WINAPI * deletep)(UINT),
    (WINAPI * deletes)(UINT);
static void(WINAPI *attach)(UINT, UINT), (WINAPI * getp)(UINT, UINT, int *);
static void test_sources(const char *vs, const char *fs, BOOL expected, const char *label)
{
    UINT v = shader(0x8b31), f = shader(0x8b30), p = program();
    source(v, 1, &vs, 0);
    source(f, 1, &fs, 0);
    compile(v);
    compile(f);
    attach(p, v);
    attach(p, f);
    linkp(p);
    int ok = 0;
    getp(p, 0x8b82, &ok);
    check(!!ok == expected, label);
    deletep(p);
    deletes(v);
    deletes(f);
}
static void test(const char *fs, BOOL expected, const char *label)
{
    test_sources(
        "#version 450 compatibility\nlayout(location=0) in vec2 pos;void main(){gl_Position=vec4(pos,0,1);}",
        fs, expected, label);
}
void mainCRTStartup(void)
{
    ogl = LoadLibraryW(L"opengl32.dll");
#define LOAD(x, name) x = (void *)GetProcAddress(ogl, name)
    LOAD(source, "glShaderSource");
    LOAD(shader, "glCreateShader");
    LOAD(program, "glCreateProgram");
    LOAD(compile, "glCompileShader");
    LOAD(linkp, "glLinkProgram");
    LOAD(attach, "glAttachShader");
    LOAD(getp, "glGetProgramiv");
    LOAD(deletep, "glDeleteProgram");
    LOAD(deletes, "glDeleteShader");
    void *(WINAPI * create)(HDC) = (void *)GetProcAddress(ogl, "wglCreateContext");
    BOOL(WINAPI * current)(HDC, void *) = (void *)GetProcAddress(ogl, "wglMakeCurrent");
    BOOL(WINAPI * destroy)(void *) = (void *)GetProcAddress(ogl, "wglDeleteContext");
    check(source && shader && program && compile && linkp && attach && getp && deletep && deletes && create &&
              current && destroy,
          "OpenGL shader entry points");
    if (failures)
        ExitProcess(1);
    HWND h =
        CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, GetModuleHandleW(0), 0);
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = {};
    DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    check(SetPixelFormat(dc, 1, &pfd), "set rendering pixel format");
    void *rc = create(dc);
    check(rc && current(dc, rc), "create shader test context");
    if (failures)
        ExitProcess(1);
    test("#version 450 compatibility\nuniform sampler2D tex;layout(location=0) out vec4 color;void "
         "main(){color=texture2D(tex,vec2(.5));}",
         TRUE, "modern compatibility texture2D compiles");
    test("#version 150\nuniform sampler2D tex;layout(location=0) out vec4 color;"
         "vec4 pick(sampler2D sampler, vec2 coord){return texture(sampler,coord);}"
         "void main(){color=pick(tex,vec2(.5));}",
         TRUE, "desktop GLSL accepts sampler as an identifier");
    test("#version 450 core\nlayout(location=0) out vec4 color;void "
         "main(){color=vec4(float(gl_SampleMaskIn[0]));}",
         TRUE, "fragment sample mask needs no vertex output");
    test("#version 450 core\nin vec3 missing;layout(location=0) out vec4 color;void "
         "main(){color=vec4(missing,1);}",
         FALSE, "missing user varying still fails link validation");
    test_sources("#version 450 compatibility\nlayout(location=0) in vec2 pos;void "
                 "main(){gl_Position=vec4(pos,0,1);\n#ifdef "
                 "UNUSED_CLIP\ngl_ClipVertex=gl_ModelViewMatrix*gl_Vertex;\n#endif\n}",
                 "#version 450 core\nlayout(location=0) out vec4 color;void main(){color=vec4(1);}", TRUE,
                 "inactive compatibility branch does not reserve vertex attributes");
    test_sources("#version 120\nvoid main(){gl_Position=gl_ModelViewProjectionMatrix*gl_Vertex;}",
                 "#version 120\nvoid main(){gl_FragColor=vec4(1);}", TRUE,
                 "active compatibility builtins still compile");
    current(0, 0);
    destroy(rc);
    ReleaseDC(h, dc);
    DestroyWindow(h);
    check(!failures, "GLSL MODERN COMPAT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
