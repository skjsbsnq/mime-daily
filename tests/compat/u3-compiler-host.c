/* Host sanitizer regression for U3 HLSL/DXBC/DXIL compiler paths. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hlsl/hlsl.h"
#include "dxbc/dxbc.h"
#include "dxil/dxil.h"

static void *host_alloc(void *ctx, size_t size) { (void)ctx; return malloc(size); }
static void host_free(void *ctx, void *p) { (void)ctx; free(p); }
static const MimeAllocator allocator = {host_alloc, host_free, NULL};

static int failures;
static void fatal(void *ctx) { (void)ctx; abort(); }

static void compile_hlsl(const char *source, uint32_t flags, void **out, size_t *out_size, int expect_ok)
{
    Hlsl *h = hlsl_new(&allocator, fatal, NULL);
    assert(h);
    HlslOptions options = {.source = source, .size = strlen(source), .name = "u3-test.hlsl",
                           .entry = "main", .target = "ps_5_0", .flags = flags};
    int r = hlsl_compile(h, &options);
    if (expect_ok) {
        assert(r == 0);
        const void *data = hlsl_output(h, out_size);
        assert(data && *out_size > 32 && dxbc_check(data, *out_size) == 0);
        *out = malloc(*out_size);
        assert(*out);
        memcpy(*out, data, *out_size);
    } else {
        assert(r != 0);
        size_t n = 0;
        const char *msg = hlsl_messages(h, &n);
        assert(msg && n > 0);
    }
    hlsl_delete(h);
}

static void test_hlsl_dxbc_direct_cb(void)
{
    static const char source[] =
        "cbuffer Data : register(b0) { float4 color; float4 extra[4]; };"
        "float4 main() : SV_Target { return color + extra[1]; }";
    void *dxbc = NULL;
    size_t size = 0;
    compile_hlsl(source, 0, &dxbc, &size, 1);

    DxbcCompileOptions options = {0};
    DxbcShaderInfo info = {0};
    assert(dxbc_compile(dxbc, size, &options, &info, &allocator) == 0);
    assert(info.spirv && info.spirv_words > 0);
    assert((info.cb_mask & 1u) != 0);
    assert(info.direct_cb_mask == 0);
    dxbc_free(&info, &allocator);

    memset(&options, 0, sizeof(options));
    options.direct_cb = 1;
    memset(&info, 0, sizeof(info));
    assert(dxbc_compile(dxbc, size, &options, &info, &allocator) == 0);
    assert(info.spirv && info.spirv_words > 0);
    assert((info.direct_cb_mask & 1u) != 0);
    dxbc_free(&info, &allocator);

    /* Truncated and bit-flipped containers must fail cleanly under sanitizers. */
    for (size_t cut = 0; cut < size; cut += 17) {
        memset(&info, 0, sizeof(info));
        int r = dxbc_compile(dxbc, cut, &options, &info, &allocator);
        if (r == 0)
            dxbc_free(&info, &allocator);
    }
    unsigned char *bad = malloc(size);
    assert(bad);
    memcpy(bad, dxbc, size);
    for (size_t i = 0; i < size; i += 13)
        bad[i] ^= 0x5au;
    memset(&info, 0, sizeof(info));
    int r = dxbc_compile(bad, size, &options, &info, &allocator);
    if (r == 0)
        dxbc_free(&info, &allocator);
    free(bad);
    free(dxbc);

    /* Invalid HLSL reports diagnostics instead of crashing. */
    void *unused = NULL;
    size_t unused_size = 0;
    compile_hlsl("float4 main( : SV_Target { return ; }", 0, &unused, &unused_size, 0);
}

static void test_dxil_malformed(void)
{
    static const unsigned char junk[] = {0x44, 0x58, 0x42, 0x43, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(!dxil_is(junk, sizeof(junk)));
    DxbcCompileOptions options = {0};
    for (size_t len = 0; len <= sizeof(junk); ++len) {
        DxbcShaderInfo info = {0};
        int r = dxil_compile(junk, len, &options, &info, &allocator);
        assert(r != 0);
        if (info.spirv)
            dxbc_free(&info, &allocator);
    }
    /* Declare a valid DXBC container carrying an empty DXIL chunk. */
    unsigned char container[64] = {0};
    memcpy(container, "DXBC", 4);
    container[20] = 1;
    unsigned char *decl = container + 20;
    (void)decl;
    DxbcShaderInfo info = {0};
    int r = dxil_compile(container, sizeof(container), &options, &info, &allocator);
    assert(r != 0);
    if (info.spirv)
        dxbc_free(&info, &allocator);
    assert(failures == 0);
}

int main(void)
{
    test_hlsl_dxbc_direct_cb();
    test_dxil_malformed();
    puts("u3-compiler-host: PASS");
    return 0;
}
