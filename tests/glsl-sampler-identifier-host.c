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
    ok &= expect("#version 150\n"
                 "uniform sampler2D framebuf;\n"
                 "out vec4 frag_color;\n"
                 "vec4 textureBicubic(sampler2D sampler, vec2 texCoords) {\n"
                 "    vec2 texSize = textureSize(sampler, 0);\n"
                 "    vec2 invTexSize = 1.0 / texSize;\n"
                 "    texCoords = texCoords * texSize - 0.5;\n"
                 "    return texture(sampler, texCoords * invTexSize);\n"
                 "}\n"
                 "void main(){frag_color=textureBicubic(framebuf, vec2(0.5));}\n",
                 true, "GLSL 150 accepts sampler as a function parameter name");
    ok &= expect("#version 150\n"
                 "uniform sampler2DShadow shadow_map;\n"
                 "out vec4 frag_color;\n"
                 "float read_shadow(sampler2DShadow samplerShadow, vec3 coord) {\n"
                 "    return texture(samplerShadow, coord);\n"
                 "}\n"
                 "void main(){frag_color=vec4(read_shadow(shadow_map, vec3(0.5)));}\n",
                 true, "GLSL 150 accepts samplerShadow as a function parameter name");
    ok &= expect("#version 330\n"
                 "uniform sampler2D framebuf;\n"
                 "layout(location=0) out vec4 color;\n"
                 "vec4 pick(sampler2D sampler, vec2 coord) { return texture(sampler, coord); }\n"
                 "void main(){color=pick(framebuf, vec2(0.25));}\n",
                 true, "GLSL 330 accepts sampler as a function parameter name");
    ok &= expect("#version 330\n"
                 "uniform samplerBuffer buf;\n"
                 "layout(location=0) out vec4 color;\n"
                 "void main(){color=texelFetch(buf, 0);}\n",
                 true, "Texel-buffer shader rewriting still compiles");
    ok &= expect("#version 330\n"
                 "sampler s;\n"
                 "layout(location=0) out vec4 color;\n"
                 "void main(){color=vec4(1.0);}\n",
                 false, "Invalid sampler type declaration is still rejected");
    return ok ? 0 : 1;
}
