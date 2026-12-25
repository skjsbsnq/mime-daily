/* Shared expectations for ClearUnorderedAccessView. First fill the entire
 * buffer with a sentinel, then keep guards on both sides of each subview.
 * Odd counts cross both the 4096-byte update and 64 KiB upload boundaries. */
enum { clear_count = 8195, clear_guard = 64 };

static const struct ClearFormat {
    DXGI_FORMAT format;
    UINT words;
} clear_formats[] = {
    {DXGI_FORMAT_R32G32_UINT, 2},
    {DXGI_FORMAT_R32G32B32_UINT, 3},
    {DXGI_FORMAT_R32G32B32A32_UINT, 4},
    {DXGI_FORMAT_R16G16B16A16_UNORM, 2},
    {DXGI_FORMAT_R32_TYPELESS, 1}, /* raw */
    {DXGI_FORMAT_UNKNOWN, 4},      /* structured */
};

static const UINT clear_colors[][4] = {
    {7, 7, 7, 7},
    {1, 1, 1, 2},
    {1, 1, 2, 1},
    {1, 2, 1, 2},
    {0x12345678, 0x12345678, 0x12345678, 0x12345678},
    {~0u, ~0u, ~0u, ~0u},
    {0, 0, 0, 0},
};

static const FLOAT clear_floats[][4] = {{-1, 1, 0, 2}, {1, 0, 1, 0.5f}};
static const UINT clear_packed[][2] = {{0xffff0000, 0xffff0000}, {0xffff, 0x8000ffff}};

static UINT expected_clear(const struct ClearFormat *f, UINT pass, UINT word)
{
    UINT index = word / f->words;
    if (index < clear_guard || index >= clear_count - clear_guard)
        pass = 0;
    if (f->format == DXGI_FORMAT_R16G16B16A16_UNORM) {
        if (!pass)
            return 0x00070007;
        return clear_packed[pass - 1][word % 2];
    }
    if (f->format == DXGI_FORMAT_UNKNOWN)
        return clear_colors[pass][0];
    return clear_colors[pass][word % f->words];
}
