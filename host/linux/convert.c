/* host and Windows clipboard format conversion. */
#include "convert.h"

#include <png/deflate.h>
#include <png/png.h>

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_IMAGE_SIDE 16384
#define MAX_IMAGE_PIXELS (64u * 1024 * 1024)

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ text */

uint8_t *mime_conv_text_to_guest(const char *utf8, size_t len, size_t *out_size)
{
    if (!utf8 || !len)
        return nullptr;
    char *z = malloc(len + 1);
    uint16_t *raw = malloc((len + 1) * sizeof(uint16_t));
    uint16_t *text = malloc((len + 1) * 2 * sizeof(uint16_t));
    if (!z || !raw || !text) {
        free(z);
        free(raw);
        free(text);
        return nullptr;
    }
    memcpy(z, utf8, len);
    z[len] = 0;
    size_t n = mime_utf8_to_utf16(raw, len + 1, z);
    size_t chars = 0;
    for (size_t i = 0; i < n; i++) {
        if (raw[i] == '\n' && (i == 0 || raw[i - 1] != '\r'))
            text[chars++] = '\r';
        text[chars++] = raw[i];
    }
    free(z);
    free(raw);
    *out_size = chars * sizeof(uint16_t);
    return (uint8_t *)text;
}

char *mime_conv_text_from_guest(const uint16_t *text, size_t chars, size_t *out_len)
{
    size_t n = 0;
    while (n < chars && text[n])
        n++;
    uint16_t *copy = malloc((n ? n : 1) * sizeof(uint16_t));
    char *utf8 = malloc(n * 3 + 1);
    if (!copy || !utf8) {
        free(copy);
        free(utf8);
        return nullptr;
    }
    size_t kept = 0;
    for (size_t i = 0; i < n; i++)
        if (!(text[i] == '\r' && i + 1 < n && text[i + 1] == '\n'))
            copy[kept++] = text[i];
    *out_len = mime_utf16_to_utf8(utf8, n * 3 + 1, copy, kept);
    free(copy);
    return utf8;
}

/* ------------------------------------------------------------------ images */

#define BI_RGB 0
#define BI_BITFIELDS 3
#define BI_ALPHABITFIELDS 6

/* a device independent bitmap read as 0xAARRGGBB pixels, top row first. */
typedef struct Argb {
    uint32_t *pixels;
    int width, height;
    bool alpha; /* the bitmap says what its alpha is. */
} Argb;

/* DIB pixel offsets and layout. */
typedef struct DibLayout {
    uint32_t header;
    int width, height; /* height as the header has it. */
    uint32_t bits, compression;
    uint32_t mask[4];
    uint32_t colors;
    size_t palette;     /* offset of the color table. */
    size_t pixels;      /* offset of the first row. */
    size_t stride;
    bool has_alpha;
} DibLayout;

static bool dib_layout(const uint8_t *dib, size_t size, DibLayout *l)
{
    if (size < 40)
        return false;
    memset(l, 0, sizeof(*l));
    l->header = rd32(dib);
    if (l->header < 40 || l->header > size)
        return false;
    l->width = (int32_t)rd32(dib + 4);
    l->height = (int32_t)rd32(dib + 8);
    l->bits = rd16(dib + 14);
    l->compression = rd32(dib + 16);
    uint32_t used = rd32(dib + 32);
    if (rd16(dib + 12) != 1 || l->width <= 0 || l->height == 0 || l->width > MAX_IMAGE_SIDE ||
        (l->height > MAX_IMAGE_SIDE) || (l->height < -MAX_IMAGE_SIDE))
        return false;
    if ((uint64_t)l->width * (uint32_t)(l->height < 0 ? -l->height : l->height) > MAX_IMAGE_PIXELS)
        return false;
    if (l->bits != 1 && l->bits != 4 && l->bits != 8 && l->bits != 16 && l->bits != 24 && l->bits != 32)
        return false;
    if (l->compression != BI_RGB && l->compression != BI_BITFIELDS && l->compression != BI_ALPHABITFIELDS)
        return false;
    size_t at = l->header;
    bool fields = l->compression == BI_BITFIELDS || l->compression == BI_ALPHABITFIELDS;
    if (fields && (l->bits == 16 || l->bits == 32)) {
        if (l->header >= 52) {
            l->mask[0] = rd32(dib + 40);
            l->mask[1] = rd32(dib + 44);
            l->mask[2] = rd32(dib + 48);
            if (l->header >= 56)
                l->mask[3] = rd32(dib + 52);
        } else {
            size_t count = l->compression == BI_ALPHABITFIELDS ? 4 : 3;
            if (size < at + count * 4)
                return false;
            for (size_t i = 0; i < count; i++)
                l->mask[i] = rd32(dib + at + i * 4);
            at += count * 4;
        }
    } else if (l->bits == 16) {
        l->mask[0] = 0x7C00;
        l->mask[1] = 0x03E0;
        l->mask[2] = 0x001F;
    } else if (l->bits == 32) {
        l->mask[0] = 0x00FF0000;
        l->mask[1] = 0x0000FF00;
        l->mask[2] = 0x000000FF;
    }
    /* alpha is only believed when the header says where it lives. */
    l->has_alpha = l->mask[3] != 0 && (l->header >= 108 || l->compression == BI_ALPHABITFIELDS);
    l->colors = l->bits <= 8 ? (used ? used : 1u << l->bits) : used;
    if (l->colors > 256 && l->bits <= 8)
        return false;
    l->palette = at;
    at += (size_t)l->colors * 4;
    l->pixels = at;
    l->stride = (((size_t)l->width * l->bits + 31) / 32) * 4;
    size_t rows = (size_t)(l->height < 0 ? -l->height : l->height);
    if (l->pixels > size || size - l->pixels < l->stride * rows)
        return false;
    return true;
}

static uint32_t scale_channel(uint32_t value, uint32_t mask)
{
    if (!mask)
        return 0;
    uint32_t shifted = value & mask;
    while (!(mask & 1)) {
        mask >>= 1;
        shifted >>= 1;
    }
    return mask == 255 ? shifted : (shifted * 255 + mask / 2) / mask;
}

/* rows_at is where the first row is when a file puts it further than right after the header and the colors. */
static bool dib_to_argb(const uint8_t *dib, size_t size, size_t rows_at, Argb *out)
{
    DibLayout l;
    if (!dib_layout(dib, size, &l))
        return false;
    if (rows_at > l.pixels) {
        size_t rows = (size_t)(l.height < 0 ? -l.height : l.height);
        if (rows_at > size || size - rows_at < l.stride * rows)
            return false;
        l.pixels = rows_at;
    }
    int height = l.height < 0 ? -l.height : l.height;
    uint32_t *pixels = malloc((size_t)l.width * (size_t)height * sizeof(uint32_t));
    if (!pixels)
        return false;
    for (int y = 0; y < height; y++) {
        /* a positive height stores the bottom row first. */
        const uint8_t *row = dib + l.pixels + (size_t)(l.height > 0 ? height - 1 - y : y) * l.stride;
        uint32_t *dst = pixels + (size_t)y * (size_t)l.width;
        for (int x = 0; x < l.width; x++) {
            uint32_t a = 255, r, g, b;
            switch (l.bits) {
            case 1:
            case 4:
            case 8: {
                uint32_t index;
                if (l.bits == 8)
                    index = row[x];
                else if (l.bits == 4)
                    index = (row[x / 2] >> ((x & 1) ? 0 : 4)) & 15;
                else
                    index = (row[x / 8] >> (7 - (x & 7))) & 1;
                if (index < l.colors) {
                    const uint8_t *c = dib + l.palette + (size_t)index * 4;
                    b = c[0];
                    g = c[1];
                    r = c[2];
                } else {
                    r = g = b = 0;
                }
                break;
            }
            case 16: {
                uint32_t v = rd16(row + (size_t)x * 2);
                r = scale_channel(v, l.mask[0]);
                g = scale_channel(v, l.mask[1]);
                b = scale_channel(v, l.mask[2]);
                break;
            }
            case 24:
                b = row[x * 3];
                g = row[x * 3 + 1];
                r = row[x * 3 + 2];
                break;
            default: {
                uint32_t v = rd32(row + (size_t)x * 4);
                r = scale_channel(v, l.mask[0]);
                g = scale_channel(v, l.mask[1]);
                b = scale_channel(v, l.mask[2]);
                if (l.has_alpha)
                    a = scale_channel(v, l.mask[3]);
                break;
            }
            }
            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    if (l.has_alpha) {
        /* a producer that names an alpha channel and leaves it empty means the bitmap to be opaque. */
        size_t count = (size_t)l.width * (size_t)height, i = 0;
        while (i < count && !(pixels[i] >> 24))
            i++;
        if (i == count)
            for (i = 0; i < count; i++)
                pixels[i] |= 0xFF000000;
    }
    out->pixels = pixels;
    out->width = l.width;
    out->height = height;
    out->alpha = l.has_alpha;
    return true;
}

static void *lib_alloc(void *ctx, size_t size)
{
    return malloc(size);
}

static void lib_free(void *ctx, void *p)
{
    free(p);
}

static const MimeAllocator g_alloc = {lib_alloc, lib_free, nullptr};

static uint32_t g_crc_table[256];
static pthread_once_t g_crc_once = PTHREAD_ONCE_INIT;

static void png_crc_table(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc_table[n] = c;
    }
}

static uint32_t png_crc(uint32_t crc, const uint8_t *data, size_t size)
{
    pthread_once(&g_crc_once, png_crc_table);
    crc = ~crc;
    for (size_t i = 0; i < size; i++)
        crc = g_crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint8_t *png_chunk(uint8_t *out, const char *type, const uint8_t *data, size_t size)
{
    wr32be(out, (uint32_t)size);
    memcpy(out + 4, type, 4);
    if (size)
        memcpy(out + 8, data, size);
    wr32be(out + 8 + size, png_crc(0, out + 4, size + 4));
    return out + 12 + size;
}

/* pixels of 0xAARRGGBB with straight alpha as a PNG file of eight bits a channel. */
static uint8_t *argb_to_png(uint32_t *pixels, int width, int height, size_t *out_size)
{
    size_t row = 1 + (size_t)width * 4, raw_size = row * (size_t)height;
    uint8_t *raw = malloc(raw_size);
    if (!raw)
        return nullptr;
    for (int y = 0; y < height; y++) {
        uint8_t *out = raw + (size_t)y * row;
        const uint32_t *in = pixels + (size_t)y * (size_t)width;
        *out++ = 0;
        for (int x = 0; x < width; x++, out += 4) {
            out[0] = (uint8_t)(in[x] >> 16);
            out[1] = (uint8_t)(in[x] >> 8);
            out[2] = (uint8_t)in[x];
            out[3] = (uint8_t)(in[x] >> 24);
        }
    }
    void *packed = nullptr;
    size_t packed_size = 0;
    int rc = mime_deflate_zlib(raw, raw_size, 4, &g_alloc, &packed, &packed_size);
    free(raw);
    if (rc != MIME_DEFLATE_OK || packed_size > UINT32_MAX)
        return nullptr;
    uint8_t *png = malloc(8 + 25 + 12 + packed_size + 12);
    if (png) {
        static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        uint8_t header[13] = {[8] = 8, [9] = 6};
        wr32be(header, (uint32_t)width);
        wr32be(header + 4, (uint32_t)height);
        memcpy(png, signature, 8);
        uint8_t *end = png_chunk(png + 8, "IHDR", header, sizeof(header));
        end = png_chunk(end, "IDAT", packed, packed_size);
        end = png_chunk(end, "IEND", nullptr, 0);
        *out_size = (size_t)(end - png);
    }
    free(packed);
    return png;
}

uint8_t *mime_conv_dib_to_png(const void *dib, size_t size, size_t *out_size)
{
    Argb a;
    if (!dib_to_argb(dib, size, 0, &a))
        return nullptr;
    uint8_t *png = argb_to_png(a.pixels, a.width, a.height, out_size);
    free(a.pixels);
    return png;
}

uint8_t *mime_conv_dib_to_bmp(const void *dib, size_t size, size_t *out_size)
{
    DibLayout l;
    if (!dib_layout(dib, size, &l))
        return nullptr;
    uint8_t *bmp = malloc(14 + size);
    if (!bmp)
        return nullptr;
    bmp[0] = 'B';
    bmp[1] = 'M';
    wr32(bmp + 2, (uint32_t)(14 + size));
    wr32(bmp + 6, 0);
    wr32(bmp + 10, (uint32_t)(14 + l.pixels));
    memcpy(bmp + 14, dib, size);
    *out_size = 14 + size;
    return bmp;
}

/* the pixels of a PNG or BMP file as 0xAARRGGBB, top row first. */
static bool decode_image(const void *file, size_t size, Argb *out)
{
    const uint8_t *bytes = file;
    /* a BMP file is a header of 14 bytes before the bytes of CF_DIB, which says where the rows are in the file. */
    if (size > 14 && bytes[0] == 'B' && bytes[1] == 'M') {
        uint32_t rows = rd32(bytes + 10);
        if (rows && (rows < 14 || rows > size))
            return false;
        return dib_to_argb(bytes + 14, size - 14, rows ? rows - 14 : 0, out);
    }
    MimePngInfo info;
    if (!mime_png_info(file, size, &info) || !info.width || !info.height || info.width > MAX_IMAGE_SIDE ||
        info.height > MAX_IMAGE_SIDE || (uint64_t)info.width * info.height > MAX_IMAGE_PIXELS)
        return false;
    /* the decoder writes blue, green, red and alpha bytes, which are these pixels on this host. */
    uint8_t *pixels = nullptr;
    if (mime_png_decode_alloc(file, size, &g_alloc, 0, &pixels, &info) != MIME_PNG_OK)
        return false;
    out->pixels = (uint32_t *)(void *)pixels;
    out->width = (int)info.width;
    out->height = (int)info.height;
    out->alpha = true;
    return true;
}

uint8_t *mime_conv_image_to_png(const void *file, size_t size, size_t *out_size)
{
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (size >= 8 && !memcmp(file, signature, 8)) {
        /* a PNG goes on as it is. */
        uint8_t *copy = malloc(size);
        if (copy) {
            memcpy(copy, file, size);
            *out_size = size;
        }
        return copy;
    }
    Argb a;
    if (!decode_image(file, size, &a))
        return nullptr;
    uint8_t *png = argb_to_png(a.pixels, a.width, a.height, out_size);
    free(a.pixels);
    return png;
}

uint8_t *mime_conv_image_to_dib(const void *file, size_t size, bool v5, size_t *out_size)
{
    Argb a;
    if (!decode_image(file, size, &a))
        return nullptr;
    size_t header = v5 ? 124 : 52;
    size_t stride = (size_t)a.width * 4;
    size_t total = header + stride * (size_t)a.height;
    uint8_t *dib = calloc(1, total);
    if (!dib) {
        free(a.pixels);
        return nullptr;
    }
    wr32(dib, v5 ? 124 : 40);
    wr32(dib + 4, (uint32_t)a.width);
    wr32(dib + 8, (uint32_t)a.height);
    wr16(dib + 12, 1);
    wr16(dib + 14, 32);
    wr32(dib + 16, BI_BITFIELDS);
    wr32(dib + 20, (uint32_t)(stride * (size_t)a.height));
    wr32(dib + 40, 0x00FF0000);
    wr32(dib + 44, 0x0000FF00);
    wr32(dib + 48, 0x000000FF);
    if (v5) {
        wr32(dib + 52, 0xFF000000);
        wr32(dib + 56, 0x73524742); /* LCS_sRGB. */
        wr32(dib + 108, 4);         /* LCS_GM_IMAGES */
    }
    /* the plain format stores three masks after its 40-byte header and composites transparency over white. */
    uint8_t *rows = dib + header;
    for (int y = 0; y < a.height; y++) {
        uint32_t *src = a.pixels + (size_t)(a.height - 1 - y) * (size_t)a.width;
        uint8_t *dst = rows + (size_t)y * stride;
        for (int x = 0; x < a.width; x++) {
            uint32_t p = src[x], alpha = p >> 24;
            uint32_t r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            if (!v5 && alpha != 255) {
                r = (r * alpha + 255 * (255 - alpha) + 127) / 255;
                g = (g * alpha + 255 * (255 - alpha) + 127) / 255;
                b = (b * alpha + 255 * (255 - alpha) + 127) / 255;
                alpha = 255;
            }
            dst[x * 4] = (uint8_t)b;
            dst[x * 4 + 1] = (uint8_t)g;
            dst[x * 4 + 2] = (uint8_t)r;
            dst[x * 4 + 3] = (uint8_t)alpha;
        }
    }
    free(a.pixels);
    *out_size = total;
    return dib;
}

/* ------------------------------------------------------------------ html */

#define START_MARK "<!--StartFragment-->"
#define END_MARK "<!--EndFragment-->"

static const char *find_text(const char *text, size_t size, const char *needle)
{
    size_t n = strlen(needle);
    if (n > size)
        return nullptr;
    for (size_t i = 0; i + n <= size; i++)
        if (!memcmp(text + i, needle, n))
            return text + i;
    return nullptr;
}

static const char *find_text_nocase(const char *text, size_t size, const char *needle)
{
    size_t n = strlen(needle);
    if (n > size)
        return nullptr;
    for (size_t i = 0; i + n <= size; i++)
        if (!strncasecmp(text + i, needle, n))
            return text + i;
    return nullptr;
}

uint8_t *mime_conv_html_to_guest(const void *html, size_t size, size_t *out_size)
{
    if (!html || !size)
        return nullptr;
    const uint8_t *in = html;
    char *owned = nullptr;
    const char *text = (const char *)in;
    size_t len = size;
    if (size >= 2 && ((in[0] == 0xFF && in[1] == 0xFE) || (in[0] == 0xFE && in[1] == 0xFF))) {
        /* UTF-16 with a byte order mark, as some host browsers copy. */
        bool big = in[0] == 0xFE;
        size_t chars = (size - 2) / 2;
        uint16_t *wide = malloc((chars + 1) * sizeof(uint16_t));
        owned = malloc(chars * 3 + 1);
        if (!wide || !owned) {
            free(wide);
            free(owned);
            return nullptr;
        }
        for (size_t i = 0; i < chars; i++)
            wide[i] = big ? (uint16_t)((in[2 + i * 2] << 8) | in[3 + i * 2]) : rd16(in + 2 + i * 2);
        len = mime_utf16_to_utf8(owned, chars * 3 + 1, wide, chars);
        free(wide);
        text = owned;
    } else if (size >= 3 && in[0] == 0xEF && in[1] == 0xBB && in[2] == 0xBF) {
        text += 3;
        len -= 3;
    }
    while (len && text[len - 1] == 0)
        len--;
#define HEADER 105
    static const char template[] = "Version:0.9\r\nStartHTML:%010d\r\nEndHTML:%010d\r\nStartFragment:%010d\r\n"
                                   "EndFragment:%010d\r\n";
    const char *start = find_text(text, len, START_MARK), *end = find_text(text, len, END_MARK);
    static const char prefix[] = "<html>\r\n<body>\r\n" START_MARK, suffix[] = END_MARK "\r\n</body>\r\n</html>";
    bool marked = start && end && start + strlen(START_MARK) <= end;
    size_t body = marked ? len : sizeof(prefix) - 1 + len + sizeof(suffix) - 1;
    uint8_t *out = malloc(HEADER + body + 1);
    if (!out) {
        free(owned);
        return nullptr;
    }
    int fragment_start, fragment_end;
    if (marked) {
        memcpy(out + HEADER, text, len);
        fragment_start = HEADER + (int)(start - text) + (int)strlen(START_MARK);
        fragment_end = HEADER + (int)(end - text);
    } else {
        memcpy(out + HEADER, prefix, sizeof(prefix) - 1);
        memcpy(out + HEADER + sizeof(prefix) - 1, text, len);
        memcpy(out + HEADER + sizeof(prefix) - 1 + len, suffix, sizeof(suffix) - 1);
        fragment_start = HEADER + (int)sizeof(prefix) - 1;
        fragment_end = fragment_start + (int)len;
    }
    char head[HEADER + 1];
    int written = snprintf(head, sizeof(head), template, HEADER, HEADER + (int)body, fragment_start, fragment_end);
    if (written != HEADER) {
        free(out);
        free(owned);
        return nullptr;
    }
    memcpy(out, head, HEADER);
    out[HEADER + body] = 0;
    *out_size = HEADER + body + 1;
    free(owned);
    return out;
}

/* the decimal value of a header field, -1 when it is missing. */
static long html_field(const char *data, size_t size, const char *key)
{
    size_t limit = size < 512 ? size : 512;
    const char *at = find_text(data, limit, key);
    if (!at)
        return -1;
    at += strlen(key);
    char *end;
    long value = strtol(at, &end, 10);
    return end == at ? -1 : value;
}

uint8_t *mime_conv_html_from_guest(const void *data, size_t size, size_t *out_size)
{
    const char *text = data;
    while (size && text[size - 1] == 0)
        size--;
    if (!size)
        return nullptr;
    long start_html = html_field(text, size, "StartHTML:"), end_html = html_field(text, size, "EndHTML:");
    long start_fragment = html_field(text, size, "StartFragment:"), end_fragment = html_field(text, size, "EndFragment:");
    const char *doc;
    size_t doc_size;
    if (start_html >= 0 && end_html > start_html && (size_t)end_html <= size) {
        doc = text + start_html;
        doc_size = (size_t)(end_html - start_html);
    } else if (start_fragment >= 0 && end_fragment > start_fragment && (size_t)end_fragment <= size) {
        doc = text + start_fragment;
        doc_size = (size_t)(end_fragment - start_fragment);
    } else {
        const char *lt = memchr(text, '<', size);
        doc = lt ? lt : text;
        doc_size = size - (size_t)(doc - text);
    }
    static const char meta[] = "<meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\">";
    const char *probe = doc;
    size_t left = doc_size;
    while (left && isspace((unsigned char)*probe)) {
        probe++;
        left--;
    }
    bool doctype = left >= 9 && !strncasecmp(probe, "<!doctype", 9);
    size_t scan = doc_size < 2048 ? doc_size : 2048;
    bool charset = find_text_nocase(doc, scan, "charset") != nullptr;
    size_t extra = doctype || charset ? 0 : sizeof(meta) - 1;
    uint8_t *out = malloc(extra + doc_size + 1);
    if (!out)
        return nullptr;
    memcpy(out, meta, extra);
    memcpy(out + extra, doc, doc_size);
    out[extra + doc_size] = 0;
    *out_size = extra + doc_size;
    return out;
}

/* ------------------------------------------------------------------ files and urls */

static int hex_digit(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool mime_conv_uri_to_path(const char *uri, size_t len, char *out, size_t size)
{
    if (len < 6 || strncasecmp(uri, "file:", 5))
        return false;
    const char *p = uri + 5;
    size_t left = len - 5;
    if (left >= 2 && p[0] == '/' && p[1] == '/') {
        p += 2;
        left -= 2;
        /* the authority is empty or this machine. */
        if (left >= 9 && !strncasecmp(p, "localhost", 9) && (left == 9 || p[9] == '/')) {
            p += 9;
            left -= 9;
        } else if (!left || *p != '/') {
            return false;
        }
    }
    if (!left || *p != '/')
        return false;
    size_t o = 0;
    for (size_t i = 0; i < left; i++) {
        int c = (unsigned char)p[i];
        if (c == '%' && i + 2 < left) {
            int hi = hex_digit((unsigned char)p[i + 1]), lo = hex_digit((unsigned char)p[i + 2]);
            if (hi >= 0 && lo >= 0) {
                c = hi * 16 + lo;
                i += 2;
            }
        } else if (c == '?' || c == '#') {
            break;
        }
        if (o + 1 >= size || c == 0)
            return false;
        out[o++] = (char)c;
    }
    out[o] = 0;
    return o > 0;
}

/* the lines of a URI list, without comments or empty lines. */
typedef struct Lines {
    const char *text;
    size_t len, at;
} Lines;

static bool next_line(Lines *l, const char **line, size_t *n)
{
    while (l->at < l->len) {
        size_t start = l->at;
        while (l->at < l->len && l->text[l->at] != '\n' && l->text[l->at] != '\r')
            l->at++;
        size_t end = l->at;
        while (l->at < l->len && (l->text[l->at] == '\n' || l->text[l->at] == '\r'))
            l->at++;
        if (end > start && l->text[start] != '#') {
            *line = l->text + start;
            *n = end - start;
            return true;
        }
    }
    return false;
}

uint8_t *mime_conv_uris_to_hdrop(const MimePaths *paths, const char *list, size_t len, size_t *out_size)
{
    size_t capacity = 20 + (len + 1) * 2 * sizeof(uint16_t) + 4;
    uint8_t *out = calloc(1, capacity);
    if (!out)
        return nullptr;
    wr32(out, 20);
    wr32(out + 16, 1);
    uint16_t *dst = (uint16_t *)(out + 20);
    size_t used = 0;
    Lines lines = {list, len, 0};
    const char *line;
    size_t n;
    int files = 0;
    while (next_line(&lines, &line, &n)) {
        char host[MIME_PATH_MAX], guest[MIME_PATH_MAX];
        if (!mime_conv_uri_to_path(line, n, host, sizeof(host)))
            continue;
        if (!mime_paths_to_guest(paths, host, guest, sizeof(guest)))
            continue;
        size_t chars = mime_utf8_to_utf16(dst + used, (capacity - 20) / 2 - used - 1, guest);
        dst[used + chars] = 0;
        used += chars + 1;
        files++;
    }
    if (!files) {
        free(out);
        return nullptr;
    }
    dst[used] = 0;
    *out_size = 20 + (used + 1) * sizeof(uint16_t);
    return out;
}

static bool uri_safe(unsigned char c)
{
    return isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
}

char *mime_conv_hdrop_to_uris(const MimePaths *paths, const void *data, size_t size, size_t *out_len)
{
    const uint8_t *in = data;
    if (size < 20)
        return nullptr;
    uint32_t offset = rd32(in);
    bool wide = rd32(in + 16) != 0;
    if (offset < 20 || offset >= size)
        return nullptr;
    size_t capacity = size * 9 + 64;
    char *out = malloc(capacity);
    if (!out)
        return nullptr;
    size_t o = 0;
    const uint8_t *p = in + offset, *end = in + size;
    int files = 0;
    while (p < end) {
        char guest[MIME_PATH_MAX], host[MIME_PATH_MAX];
        size_t chars = 0;
        if (wide) {
            size_t max = (size_t)(end - p) / 2;
            while (chars < max && rd16(p + chars * 2))
                chars++;
            if (!chars)
                break;
            uint16_t tmp[MIME_PATH_MAX];
            size_t copy = chars < MIME_PATH_MAX - 1 ? chars : MIME_PATH_MAX - 1;
            for (size_t i = 0; i < copy; i++)
                tmp[i] = rd16(p + i * 2);
            mime_utf16_to_utf8(guest, sizeof(guest), tmp, copy);
            p += (chars + 1) * 2;
        } else {
            while (p + chars < end && p[chars])
                chars++;
            if (!chars)
                break;
            size_t copy = chars < sizeof(guest) - 1 ? chars : sizeof(guest) - 1;
            memcpy(guest, p, copy);
            guest[copy] = 0;
            p += chars + 1;
        }
        if (!mime_paths_to_host(paths, guest, host, sizeof(host)))
            continue;
        memcpy(out + o, "file://", 7);
        o += 7;
        for (const char *c = host; *c && o + 4 < capacity; c++) {
            if (uri_safe((unsigned char)*c)) {
                out[o++] = *c;
            } else {
                o += (size_t)snprintf(out + o, 4, "%%%02X", (unsigned char)*c);
            }
        }
        out[o++] = '\r';
        out[o++] = '\n';
        files++;
    }
    if (!files) {
        free(out);
        return nullptr;
    }
    out[o] = 0;
    *out_len = o;
    return out;
}

uint8_t *mime_conv_uris_to_url(const char *list, size_t len, size_t *out_size)
{
    Lines lines = {list, len, 0};
    const char *line;
    size_t n;
    while (next_line(&lines, &line, &n)) {
        if (n >= 5 && !strncasecmp(line, "file:", 5))
            continue;
        /* a scheme first, as in a url. */
        size_t colon = 0;
        while (colon < n && (isalnum((unsigned char)line[colon]) || line[colon] == '+' || line[colon] == '-' ||
                             line[colon] == '.'))
            colon++;
        if (colon == 0 || colon >= n || line[colon] != ':')
            continue;
        char *z = malloc(n + 1);
        uint16_t *wide = malloc((n + 1) * sizeof(uint16_t));
        if (!z || !wide) {
            free(z);
            free(wide);
            return nullptr;
        }
        memcpy(z, line, n);
        z[n] = 0;
        size_t chars = mime_utf8_to_utf16(wide, n + 1, z);
        wide[chars] = 0;
        free(z);
        *out_size = (chars + 1) * sizeof(uint16_t);
        return (uint8_t *)wide;
    }
    return nullptr;
}

char *mime_conv_url_to_uris(const void *text, size_t size, bool wide, size_t *out_len)
{
    const uint8_t *in = text;
    size_t chars = 0;
    char *out;
    if (wide) {
        size_t max = size / 2;
        while (chars < max && rd16(in + chars * 2))
            chars++;
        if (!chars)
            return nullptr;
        uint16_t *tmp = malloc(chars * sizeof(uint16_t));
        out = malloc(chars * 3 + 3);
        if (!tmp || !out) {
            free(tmp);
            free(out);
            return nullptr;
        }
        for (size_t i = 0; i < chars; i++)
            tmp[i] = rd16(in + i * 2);
        *out_len = mime_utf16_to_utf8(out, chars * 3 + 1, tmp, chars);
        free(tmp);
    } else {
        while (chars < size && in[chars])
            chars++;
        if (!chars)
            return nullptr;
        out = malloc(chars + 3);
        if (!out)
            return nullptr;
        memcpy(out, in, chars);
        *out_len = chars;
    }
    out[(*out_len)++] = '\r';
    out[(*out_len)++] = '\n';
    out[*out_len] = 0;
    return out;
}

/* ------------------------------------------------------------------ kinds and types */

static const char *const k_text[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING"};
static const char *const k_png[] = {"image/png"};
static const char *const k_bmp[] = {"image/bmp", "image/x-bmp", "image/x-ms-bmp"};
#define MIME_HTML "text/html"
#define MIME_URIS "text/uri-list"
#define MIME_GNOME_FILES "x-special/gnome-copied-files"
#define MIME_KDE_CUT "application/x-kde-cutselection"
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static bool has_type(char *const *mimes, size_t count, const char *type)
{
    for (size_t i = 0; i < count; i++)
        if (!strcmp(mimes[i], type))
            return true;
    return false;
}

static const char *find_type(char *const *mimes, size_t count, const char *const *list, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (has_type(mimes, count, list[i]))
            return list[i];
    return nullptr;
}

uint32_t mime_conv_kinds(char *const *mimes, size_t count)
{
    uint32_t mask = 0;
    if (find_type(mimes, count, k_text, COUNT(k_text)))
        mask |= MIME_CLIP_TEXT;
    if (find_type(mimes, count, k_png, COUNT(k_png)) || find_type(mimes, count, k_bmp, COUNT(k_bmp)))
        mask |= MIME_CLIP_DIB | MIME_CLIP_DIBV5 | MIME_CLIP_PNG;
    if (has_type(mimes, count, MIME_HTML))
        mask |= MIME_CLIP_HTML;
    /* a list of URIs holds files, URLs or both: only reading it tells. */
    if (has_type(mimes, count, MIME_URIS))
        mask |= MIME_CLIP_HDROP | MIME_CLIP_URL;
    return mask;
}

uint32_t mime_conv_clipboard_kinds(char *const *mimes, size_t count)
{
    uint32_t mask = mime_conv_kinds(mimes, count);
    if (has_type(mimes, count, MIME_URIS) && (has_type(mimes, count, MIME_GNOME_FILES) || has_type(mimes, count, MIME_KDE_CUT)))
        mask |= MIME_CLIP_DROPEFFECT;
    return mask;
}

const char *mime_conv_read_type(uint32_t kind, char *const *mimes, size_t count)
{
    switch (kind) {
    case MIME_CLIP_DROPEFFECT:
        return has_type(mimes, count, MIME_GNOME_FILES)  ? MIME_GNOME_FILES
               : has_type(mimes, count, MIME_KDE_CUT) ? MIME_KDE_CUT
                                                          : nullptr;
    case MIME_CLIP_TEXT:
        return find_type(mimes, count, k_text, COUNT(k_text));
    case MIME_CLIP_DIB:
    case MIME_CLIP_DIBV5:
    case MIME_CLIP_PNG: {
        const char *image = find_type(mimes, count, k_png, COUNT(k_png));
        return image ? image : find_type(mimes, count, k_bmp, COUNT(k_bmp));
    }
    case MIME_CLIP_HTML:
        return has_type(mimes, count, MIME_HTML) ? MIME_HTML : nullptr;
    case MIME_CLIP_HDROP:
    case MIME_CLIP_URL:
        return has_type(mimes, count, MIME_URIS) ? MIME_URIS : nullptr;
    }
    return nullptr;
}

/*
 * GNOME prefixes URI lists with "copy", "cut" or "link"; KDE supplies "1" for cut and "0" for copy alongside the
 * list.
 */
static uint8_t *effect_to_guest(const void *raw, size_t size, size_t *out_size)
{
    const char *text = raw;
    uint32_t effect = 1; /* DROPEFFECT_COPY */
    if (size >= 1 && (text[0] == '0' || text[0] == '1') && (size == 1 || text[1] == '\n' || text[1] == '\r'))
        effect = text[0] == '1' ? 2 : 1;
    else if (size >= 3 && !strncmp(text, "cut", 3))
        effect = 2; /* DROPEFFECT_MOVE */
    else if (size >= 4 && !strncmp(text, "link", 4))
        effect = 4; /* DROPEFFECT_LINK */
    uint8_t *out = malloc(4);
    if (!out)
        return nullptr;
    wr32(out, effect);
    *out_size = 4;
    return out;
}

uint8_t *mime_conv_to_guest(uint32_t kind, const void *raw, size_t size, size_t *out_size)
{
    switch (kind) {
    case MIME_CLIP_DROPEFFECT:
        return effect_to_guest(raw, size, out_size);
    case MIME_CLIP_TEXT:
        return mime_conv_text_to_guest(raw, size, out_size);
    case MIME_CLIP_DIB:
    case MIME_CLIP_DIBV5:
        return mime_conv_image_to_dib(raw, size, kind == MIME_CLIP_DIBV5, out_size);
    case MIME_CLIP_PNG:
        return mime_conv_image_to_png(raw, size, out_size);
    case MIME_CLIP_HTML:
        return mime_conv_html_to_guest(raw, size, out_size);
    case MIME_CLIP_HDROP:
        return mime_conv_uris_to_hdrop(mime_daemon_paths(), raw, size, out_size);
    case MIME_CLIP_URL:
        return mime_conv_uris_to_url(raw, size, out_size);
    }
    return nullptr;
}

size_t mime_conv_offer_types(uint32_t kinds, const char **types)
{
    size_t n = 0;
    if (kinds & MIME_CLIP_TEXT) {
        types[n++] = k_text[0];
        types[n++] = k_text[1];
    }
    if (kinds & (MIME_CLIP_PNG | MIME_CLIP_DIB | MIME_CLIP_DIBV5)) {
        types[n++] = "image/png";
        types[n++] = "image/bmp";
    }
    if (kinds & MIME_CLIP_HTML)
        types[n++] = MIME_HTML;
    if (kinds & (MIME_CLIP_HDROP | MIME_CLIP_URL))
        types[n++] = MIME_URIS;
    if (kinds & MIME_CLIP_HDROP)
        types[n++] = MIME_GNOME_FILES;
    if ((kinds & MIME_CLIP_HDROP) && (kinds & MIME_CLIP_DROPEFFECT))
        types[n++] = MIME_KDE_CUT;
    return n;
}

uint32_t mime_conv_pick_kind(const char *mime, uint32_t offered)
{
    for (size_t i = 0; i < COUNT(k_text); i++)
        if (!strcmp(mime, k_text[i]))
            return offered & MIME_CLIP_TEXT;
    if (!strcmp(mime, "image/png"))
        return offered & MIME_CLIP_PNG ? MIME_CLIP_PNG : offered & MIME_CLIP_DIBV5 ? MIME_CLIP_DIBV5 : offered & MIME_CLIP_DIB;
    if (!strcmp(mime, "image/bmp"))
        return offered & MIME_CLIP_DIBV5 ? MIME_CLIP_DIBV5 : offered & MIME_CLIP_DIB ? MIME_CLIP_DIB : offered & MIME_CLIP_PNG;
    if (!strcmp(mime, MIME_HTML))
        return offered & MIME_CLIP_HTML;
    if (!strcmp(mime, MIME_URIS))
        return offered & MIME_CLIP_HDROP ? MIME_CLIP_HDROP : offered & MIME_CLIP_URL;
    if (!strcmp(mime, MIME_GNOME_FILES))
        return offered & MIME_CLIP_HDROP;
    if (!strcmp(mime, MIME_KDE_CUT))
        return offered & MIME_CLIP_DROPEFFECT;
    return 0;
}

bool mime_conv_needs_effect(const char *mime)
{
    return !strcmp(mime, MIME_GNOME_FILES);
}

uint8_t *mime_conv_from_guest(const char *mime, uint32_t kind, const void *raw, size_t size, uint32_t effect,
                              size_t *out_size)
{
    bool png = !strcmp(mime, "image/png"), bmp = !strcmp(mime, "image/bmp");
    uint8_t *out = nullptr;
    switch (kind) {
    case MIME_CLIP_DROPEFFECT: {
        /* "1" for a cut, "0" otherwise. */
        uint32_t value = size >= 4 ? rd32(raw) : 0;
        out = malloc(1);
        if (out) {
            out[0] = (value & 2) ? '1' : '0';
            *out_size = 1;
        }
        return out;
    }
    case MIME_CLIP_TEXT:
        return (uint8_t *)mime_conv_text_from_guest(raw, size / 2, out_size);
    case MIME_CLIP_PNG:
        if (png) {
            out = malloc(size);
            if (out) {
                memcpy(out, raw, size);
                *out_size = size;
            }
            return out;
        }
        if (bmp) {
            size_t dib_size;
            uint8_t *dib = mime_conv_image_to_dib(raw, size, true, &dib_size);
            if (dib) {
                out = mime_conv_dib_to_bmp(dib, dib_size, out_size);
                free(dib);
            }
        }
        return out;
    case MIME_CLIP_DIB:
    case MIME_CLIP_DIBV5:
        return png ? mime_conv_dib_to_png(raw, size, out_size) : bmp ? mime_conv_dib_to_bmp(raw, size, out_size) : nullptr;
    case MIME_CLIP_HTML:
        return mime_conv_html_from_guest(raw, size, out_size);
    case MIME_CLIP_HDROP: {
        char *uris = mime_conv_hdrop_to_uris(mime_daemon_paths(), raw, size, out_size);
        if (uris && !strcmp(mime, MIME_GNOME_FILES)) {
            /* "copy" or "cut", then one URI on each line without a line end after the last. */
            uint8_t *gnome = malloc(*out_size + 8);
            if (gnome) {
                size_t n = (effect & 2) ? 4 : 5;
                memcpy(gnome, (effect & 2) ? "cut\n" : "copy\n", n);
                for (size_t i = 0; i < *out_size; i++)
                    if (uris[i] != '\r')
                        gnome[n++] = (uint8_t)uris[i];
                while (n && gnome[n - 1] == '\n')
                    n--;
                free(uris);
                *out_size = n;
                return gnome;
            }
        }
        return (uint8_t *)uris;
    }
    case MIME_CLIP_URL:
        return (uint8_t *)mime_conv_url_to_uris(raw, size, true, out_size);
    }
    return nullptr;
}
