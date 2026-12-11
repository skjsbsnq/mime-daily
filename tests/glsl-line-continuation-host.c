/* Link with the same host shader compiler objects as Mime; no VM or display. */
#include "gpu/shader.h"
#include <stdio.h>
#include <string.h>

static const char vertex[] =
    "#version 330\nlayout(location=0) in vec2 pos;\n"
    "void main(){gl_Position=vec4(pos,0,1);}\n";

static bool expect(const char *fragment, bool wanted, const char *name)
{
    MimeShaderResult result;
    bool ok = mime_shader_compile(vertex, strlen(vertex), fragment, strlen(fragment), nullptr, 0, &result);
    printf("%s %s\n", ok == wanted ? "PASS" : "FAIL", name);
    if (ok != wanted && result.info) {
        const MimeGpuProgramInfo *info = (const MimeGpuProgramInfo *)result.info;
        if (info->log_offset <= result.info_size && info->log_bytes <= result.info_size - info->log_offset)
            printf("%.*s", (int)info->log_bytes, (const char *)result.info + info->log_offset);
    }
    mime_shader_free(&result);
    return ok == wanted;
}

int main(void)
{
    bool ok = true;
    ok &= expect("#version 330\nlayout(location=0) out vec4 color;\n"
                 "#define MIX_COLOR(x) { \\\n (x) = clamp((x), vec4(0.0), vec4(1.0)); \\\n }\n"
                 "void main(){color=vec4(0.5); MIX_COLOR(color);}\n",
                 true, "GLSL 330 continues a function-like directive across LF");
    ok &= expect("#version 330\r\nlayout(location=0) out vec4 color;\r\n"
                 "#if __VERSION__ == 330 && \\\r\n 1\r\n"
                 "void main(){color=vec4(0.75);}\r\n"
                 "#else\r\n#error Unexpected source version\r\n#endif\r\n",
                 true, "GLSL 330 continues a conditional across CRLF");
    ok &= expect("#version 120\n#define MIX (vec4(0.1) \\\n+ vec4(0.2))\n"
                 "void main(){gl_FragColor=MIX;}\n",
                 true, "Legacy GLSL output and a continued object macro compile together");
    ok &= expect("#version 450 core\nlayout(location=0) out vec4 color;\n"
                 "void main(){color=vec4(1.0);}\n",
                 true, "Modern GLSL without splices still compiles");
    ok &= expect("#version 330\nlayout(location=0) out vec4 color;\n"
                 "#if 1 && \\\n 1\nvoid main(){color=vec4(1.0);}\n",
                 false, "Unterminated conditional still fails validation");
    return ok ? 0 : 1;
}
