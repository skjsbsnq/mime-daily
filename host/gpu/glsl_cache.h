#ifndef MIME_HOST_GPU_GLSL_CACHE_H
#define MIME_HOST_GPU_GLSL_CACHE_H

#include "shader.h"

typedef struct MimeGlslKey {
    uint64_t hash[2];
    uint32_t stages; /* Expected module mask, with compute in the vertex slot. */
} MimeGlslKey;

bool mime_glsl_cache_enabled(void);
MimeGlslKey mime_glsl_key(void);
void mime_glsl_key_add(MimeGlslKey *key, const void *data, size_t size);

/* Only raw translations belong here. A hit transfers independent, writable
 * allocations to the caller, released by mime_shader_free as on a miss. */
bool mime_glsl_cache_get(const MimeGlslKey *key, MimeShaderResult *out);
void mime_glsl_cache_put(const MimeGlslKey *key, const MimeShaderResult *r);

#endif
