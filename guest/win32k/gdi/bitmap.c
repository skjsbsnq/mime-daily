/*
 * bitmaps: surfaces in every dib format, dib sections and the dib
 * transfer services.
 */
#include "../win32k.h"
#include <mime/win32/d3dkmthk.h>

static const RGBQUAD g_mono[2] = {{0, 0, 0, 0}, {255, 255, 255, 0}};

static LONG dib_stride(LONG width, UCHAR bpp)
{
    return ((width * bpp + 31) / 32) * 4;
}

/* device dependent bitmaps are word aligned like windows reports them. */
static LONG ddb_stride(LONG width, UCHAR bpp)
{
    return ((width * bpp + 15) / 16) * 2;
}

static void default_masks(SURFACE *s)
{
    if (s->Bpp == 16) {
        s->Masks[0] = 0x7C00;
        s->Masks[1] = 0x03E0;
        s->Masks[2] = 0x001F;
    } else if (s->Bpp == 32 || s->Bpp == 24) {
        s->Masks[0] = 0x00FF0000;
        s->Masks[1] = 0x0000FF00;
        s->Masks[2] = 0x000000FF;
    }
}

SURFACE *SurfaceCreate(LONG width, LONG height, UCHAR bpp, ULONG flags)
{
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768)
        return nullptr;
    SURFACE *s = W32Alloc(sizeof(SURFACE));
    if (!s)
        return nullptr;
    s->Width = width;
    s->Height = height;
    s->Bpp = bpp;
    s->Flags = (USHORT)flags;
    s->Stride = (flags & SURF_DEVICE) ? width * 4 : ddb_stride(width, bpp);
    if (bpp == 32 || (flags & SURF_DEVICE))
        s->Stride = width * 4;
    SIZE_T size = (SIZE_T)s->Stride * (SIZE_T)height;
    if (flags & SURF_CONTIGUOUS) {
        PHYSICAL_ADDRESS highest;
        highest.QuadPart = -1;
        /* Mime backs this with zeroed nonpaged pool, just like W32Alloc. */
        s->Bits = MmAllocateContiguousMemory(size, highest);
    } else if (!(flags & SURF_LAZY_BITS)) {
        s->Bits = W32Alloc(size);
    }
    if (!s->Bits && !(flags & SURF_LAZY_BITS)) {
        W32Free(s);
        return nullptr;
    }
    s->Flags |= SURF_OWNS_BITS;
    if (bpp == 1) {
        memcpy(s->Colors, g_mono, sizeof(g_mono));
        s->ColorCount = 2;
    }
    default_masks(s);
    s->Info.biSize = sizeof(BITMAPINFOHEADER);
    s->Info.biWidth = width;
    s->Info.biHeight = height;
    s->Info.biPlanes = 1;
    s->Info.biBitCount = bpp;
    return s;
}

/* a temporary surface over caller memory, typically dib bits captured from user mode. */
SURFACE *SurfaceWrap(LONG width, LONG height, UCHAR bpp, PVOID bits, LONG stride, const BITMAPINFO *info)
{
    SURFACE *s = W32Alloc(sizeof(SURFACE));
    if (!s)
        return nullptr;
    s->Width = width;
    s->Height = height;
    s->Bpp = bpp;
    s->Stride = stride;
    s->Bits = bits;
    default_masks(s);
    if (info) {
        s->Info = info->bmiHeader;
        if (bpp <= 8) {
            ULONG n = info->bmiHeader.biClrUsed ? info->bmiHeader.biClrUsed : 1u << bpp;
            if (n > 256)
                n = 256;
            memcpy(s->Colors, info->bmiColors, n * sizeof(RGBQUAD));
            s->ColorCount = (USHORT)n;
        } else if (info->bmiHeader.biCompression == BI_BITFIELDS) {
            memcpy(s->Masks, info->bmiColors, sizeof(s->Masks));
        }
    }
    return s;
}

BOOLEAN SurfaceEnsureBits(SURFACE *s)
{
    if (!s)
        return FALSE;
    if (s->Bits)
        return TRUE;
    if (!(s->Flags & SURF_LAZY_BITS) || s->Stride <= 0 || s->Height <= 0)
        return FALSE;
    s->Bits = W32Alloc((SIZE_T)s->Stride * (SIZE_T)s->Height);
    return s->Bits != nullptr;
}

void SurfaceDestroy(SURFACE *s)
{
    if (!s)
        return;
    if (s->Waits.Flink)
        RemoveEntryList(&s->Waits);
    if (s->Header.Handle)
        GdiFreeHandle(&s->Header);
    if ((s->Flags & SURF_OWNS_BITS) && s->Bits) {
        if (s->Flags & SURF_CONTIGUOUS)
            MmFreeContiguousMemory(s->Bits);
        else
            W32Free(s->Bits);
    } else if ((s->Flags & SURF_USER_BITS) && s->UserBits && !(s->Flags & SURF_FOREIGN)) {
        PKPROCESS state = nullptr;
        BOOLEAN attached = s->UserOwner && s->UserOwner != PsGetCurrentProcess();
        if (attached)
            KeStackAttachProcess((PRKPROCESS)s->UserOwner, &state);
        if (s->UserViewBase) {
            ZwUnmapViewOfSection(NtCurrentProcess(), s->UserViewBase);
        } else {
            PVOID base = s->UserBits;
            SIZE_T size = 0;
            ZwFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
        }
        if (attached)
            KeUnstackDetachProcess(&state);
        if (s->UserOwner)
            ObDereferenceObject(s->UserOwner);
    }
    W32Free(s);
}

/* the draw touched the part of r inside the clip, all of r without one. */
void SurfaceMarkDrawn(SURFACE *s, const RECT *r, const REGION *clip)
{
    RECT clipped, bounds = {0, 0, s->Width, s->Height};
    if (!RectIntersect(&clipped, r, &bounds))
        return;
    RECT dirty;
    RectUnion(&dirty, &s->Dirty, &clipped);
    SurfaceSetDirty(s, &dirty);
    if (ScreenHeldCount && s->Window) {
        RECT part;
        if (!clip)
            ScreenHeldDrawn(s, &clipped);
        for (ULONG i = 0; clip && i < clip->Count; i++)
            if (RectIntersect(&part, &clipped, &clip->Rects[i]))
                ScreenHeldDrawn(s, &part);
    }
    /* what a program draws into the screen is part of the screen. */
    if (s->Flags & SURF_VSCREEN)
        ScreenVirtualFlush(s, &clipped);
    else if (ScreenIsSurface(s))
        ScreenKeep(&clipped);
}

void SurfaceMarkDirty(SURFACE *s, const RECT *r)
{
    SurfaceMarkDrawn(s, r, nullptr);
}

SURFACE *SurfaceLookup(HBITMAP bitmap)
{
    return (SURFACE *)GdiLookup(bitmap, GDI_TYPE_BITMAP);
}

/* ------------------------------------------------------------------ pixel access */

static UCHAR mask_shift(DWORD mask)
{
    return mask ? (UCHAR)__builtin_ctz(mask) : 0;
}

static ULONG expand_channel(DWORD value, DWORD mask)
{
    if (!mask)
        return 0;
    ULONG v = (value & mask) >> mask_shift(mask);
    ULONG bits = (ULONG)__builtin_popcount(mask);
    if (bits >= 8)
        return v >> (bits - 8);
    return (v * 255 + ((1u << bits) - 1) / 2) / ((1u << bits) - 1);
}

static DWORD pack_channel(ULONG v8, DWORD mask)
{
    if (!mask)
        return 0;
    ULONG bits = (ULONG)__builtin_popcount(mask);
    ULONG v = bits >= 8 ? v8 << (bits - 8) : (v8 * ((1u << bits) - 1) + 127) / 255;
    return (v << mask_shift(mask)) & mask;
}

static UCHAR nearest_color(const SURFACE *s, ULONG pixel)
{
    LONG r = (pixel >> 16) & 0xFF, g = (pixel >> 8) & 0xFF, b = pixel & 0xFF;
    ULONG best = 0, best_d = 0xFFFFFFFF;
    ULONG count = s->ColorCount ? s->ColorCount : (1u << s->Bpp);
    for (ULONG i = 0; i < count && i < 256; i++) {
        LONG dr = r - s->Colors[i].rgbRed, dg = g - s->Colors[i].rgbGreen, db = b - s->Colors[i].rgbBlue;
        ULONG d = (ULONG)(dr * dr + dg * dg + db * db);
        if (d < best_d) {
            best_d = d;
            best = i;
            if (!d)
                break;
        }
    }
    return (UCHAR)best;
}

ULONG SurfaceGetPixel(SURFACE *s, LONG x, LONG y)
{
    if (!s->Bits && !SurfaceEnsureBits(s))
        return 0;
    PUCHAR row = s->Bits + (LONG_PTR)y * s->Stride;
    switch (s->Bpp) {
    case 32:
        return ((PULONG)row)[x];
    case 24: {
        PUCHAR p = row + x * 3;
        return (ULONG)p[0] | (ULONG)p[1] << 8 | (ULONG)p[2] << 16;
    }
    case 16: {
        USHORT v = ((PUSHORT)row)[x];
        return expand_channel(v, s->Masks[0]) << 16 | expand_channel(v, s->Masks[1]) << 8 | expand_channel(v, s->Masks[2]);
    }
    case 8:
    case 4:
    case 1: {
        ULONG index;
        if (s->Bpp == 8)
            index = row[x];
        else if (s->Bpp == 4)
            index = (row[x >> 1] >> ((x & 1) ? 0 : 4)) & 0xF;
        else
            index = (row[x >> 3] >> (7 - (x & 7))) & 1;
        RGBQUAD q = s->Colors[index];
        return (ULONG)q.rgbBlue | (ULONG)q.rgbGreen << 8 | (ULONG)q.rgbRed << 16;
    }
    }
    return 0;
}

void SurfacePutPixel(SURFACE *s, LONG x, LONG y, ULONG pixel)
{
    if (!s->Bits && !SurfaceEnsureBits(s))
        return;
    PUCHAR row = s->Bits + (LONG_PTR)y * s->Stride;
    switch (s->Bpp) {
    case 32:
        ((PULONG)row)[x] = (s->Flags & SURF_DEVICE) ? pixel | 0xFF000000u : pixel;
        break;
    case 24: {
        PUCHAR p = row + x * 3;
        p[0] = (UCHAR)pixel;
        p[1] = (UCHAR)(pixel >> 8);
        p[2] = (UCHAR)(pixel >> 16);
        break;
    }
    case 16:
        ((PUSHORT)row)[x] = (USHORT)(pack_channel((pixel >> 16) & 0xFF, s->Masks[0]) |
                                     pack_channel((pixel >> 8) & 0xFF, s->Masks[1]) | pack_channel(pixel & 0xFF, s->Masks[2]));
        break;
    case 8:
        row[x] = nearest_color(s, pixel);
        break;
    case 4: {
        UCHAR v = nearest_color(s, pixel);
        if (x & 1)
            row[x >> 1] = (UCHAR)((row[x >> 1] & 0xF0) | v);
        else
            row[x >> 1] = (UCHAR)((row[x >> 1] & 0x0F) | (v << 4));
        break;
    }
    case 1: {
        UCHAR bit = (UCHAR)(0x80 >> (x & 7));
        if (nearest_color(s, pixel))
            row[x >> 3] |= bit;
        else
            row[x >> 3] &= (UCHAR)~bit;
        break;
    }
    }
}

/* ------------------------------------------------------------------ dib helpers */

typedef struct DIB_DESC {
    LONG Width;
    LONG Height; /* positive. */
    BOOLEAN TopDown;
    UCHAR Bpp;
    LONG Stride;
    ULONG Compression;
    ULONG Colors;
    ULONG HeaderSize; /* header plus color table or masks, in bytes. */
} DIB_DESC;

typedef struct MIME_BITMAPCOREHEADER {
    DWORD bcSize;
    WORD bcWidth;
    WORD bcHeight;
    WORD bcPlanes;
    WORD bcBitCount;
} MIME_BITMAPCOREHEADER;

/* allow_rle accepts the run length formats, only valid for a source: 8 or 4 bits, bottom up, sized by biSizeImage. */
static BOOLEAN describe_dib_rle(const BITMAPINFO *info, UINT usage, DIB_DESC *d, BOOLEAN allow_rle)
{
    const BITMAPINFOHEADER *h = &info->bmiHeader;
    if (usage > DIB_PAL_COLORS && usage != 2)
        return FALSE;
    if (h->biSize < sizeof(BITMAPINFOHEADER) && h->biSize != 12)
        return FALSE;
    if (h->biSize == 12) /* BITMAPCOREHEADER is not supported. */
        return FALSE;
    if (h->biWidth <= 0 || h->biHeight == 0 || h->biWidth > 32768 || h->biHeight > 32768 || h->biHeight < -32768)
        return FALSE;
    d->Width = h->biWidth;
    d->TopDown = h->biHeight < 0;
    d->Height = d->TopDown ? -h->biHeight : h->biHeight;
    WORD bpp = h->biBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return FALSE;
    if (h->biCompression == BI_BITFIELDS) {
        /* The masks follow a standard header or occupy its first 12 extension bytes. */
        if ((bpp != 16 && bpp != 32) ||
            (h->biSize != sizeof(*h) && h->biSize < sizeof(*h) + 3 * sizeof(DWORD)))
            return FALSE;
    } else if (h->biCompression != BI_RGB) {
        if (!allow_rle || d->TopDown || !h->biSizeImage ||
            !((h->biCompression == BI_RLE8 && bpp == 8) || (h->biCompression == BI_RLE4 && bpp == 4)))
            return FALSE;
    }
    d->Bpp = (UCHAR)bpp;
    d->Compression = h->biCompression;
    d->Stride = dib_stride(d->Width, d->Bpp);
    d->Colors = 0;
    if (d->Bpp <= 8 && usage != 2) {
        ULONG limit = 1u << d->Bpp;
        d->Colors = h->biClrUsed && h->biClrUsed < limit ? h->biClrUsed : limit;
    }
    d->HeaderSize = h->biSize + (d->Compression == BI_BITFIELDS && h->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0) +
                    d->Colors * (usage == DIB_PAL_COLORS ? 2 : 4);
    return TRUE;
}

static BOOLEAN describe_dib(const BITMAPINFO *info, UINT usage, DIB_DESC *d)
{
    return describe_dib_rle(info, usage, d, FALSE);
}

static BITMAPINFO *capture_info(const BITMAPINFO *user, UINT usage, DIB_DESC *d, BOOLEAN allow_rle)
{
    BITMAPINFOHEADER h;
    ULONG size;
    if (!user || !NT_SUCCESS(MimeCopyFromUser(&size, user, sizeof(size))) || size < sizeof(h) || size > 4096)
        return nullptr;
    if (!NT_SUCCESS(MimeCopyFromUser(&h, user, sizeof(h))) || h.biSize != size)
        return nullptr;
    BITMAPINFO *info = W32Alloc(sizeof(BITMAPINFOHEADER) + 256 * sizeof(RGBQUAD) + 16);
    if (!info)
        return nullptr;
    info->bmiHeader = h;
    if (!describe_dib_rle(info, usage, d, allow_rle) ||
        d->HeaderSize < h.biSize || d->HeaderSize - h.biSize > 256 * sizeof(RGBQUAD)) {
        W32Free(info);
        return nullptr;
    }
    SIZE_T table = d->HeaderSize - h.biSize;
    if (table && !NT_SUCCESS(MimeCopyFromUser(info->bmiColors, (const UCHAR *)user + h.biSize, table))) {
        W32Free(info);
        return nullptr;
    }
    if (d->Compression == BI_BITFIELDS && h.biSize >= 52 &&
        !NT_SUCCESS(MimeCopyFromUser(info->bmiColors, (const UCHAR *)user + sizeof(BITMAPINFOHEADER), 12))) {
        W32Free(info);
        return nullptr;
    }
    info->bmiHeader.biClrUsed = d->Colors;
    if (usage == DIB_PAL_COLORS) {
        /* palette indices: map to the default palette, which starts with the static colors. */
        for (ULONG i = 0; i < d->Colors; i++)
            info->bmiColors[i] = (RGBQUAD){0, 0, 0, 0};
    }
    info->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    return info;
}

static SURFACE *wrap_dib_bits(const DIB_DESC *d, const BITMAPINFO *info, PVOID bits, ULONG lines, ULONG start)
{
    /* bits hold `lines` scanlines starting at scan `start` counted from the bottom. */
    LONG height = (LONG)lines;
    PUCHAR first;
    LONG stride;
    if (d->TopDown) {
        first = bits;
        stride = d->Stride;
    } else {
        first = (PUCHAR)bits + (SIZE_T)(height - 1) * (SIZE_T)d->Stride;
        stride = -d->Stride;
    }
    (void)start;
    return SurfaceWrap(d->Width, height, d->Bpp, first, stride, info);
}

/* ------------------------------------------------------------------ bitmap services */

HBITMAP NTAPI NtGdiCreateBitmap(int width, int height, UINT planes, UINT bpp, const void *bits)
{
    if (width <= 0 || height <= 0)
        return nullptr;
    /* measured on windows 11: the planes times the bits is the depth, 0 is 1, and more than 32 is refused. */
    bpp = planes > 32 || bpp > 32 ? 33 : planes * bpp;
    if (bpp > 32) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    UCHAR depth = bpp <= 1 ? 1 : bpp <= 4 ? 4 : bpp <= 8 ? 8 : bpp <= 16 ? 16 : bpp <= 24 ? 24 : 32;
    UserEnter();
    SURFACE *s = SurfaceCreate(width, height, depth, 0);
    HBITMAP h = nullptr;
    if (s && GdiCreateHandle(&s->Header, GDI_TYPE_BITMAP)) {
        h = (HBITMAP)s->Header.Handle;
        if (bits) {
            SIZE_T size = (SIZE_T)s->Stride * (SIZE_T)height;
            if (!NT_SUCCESS(MimeCopyFromUser(s->Bits, bits, size)))
                memset(s->Bits, 0, size);
        }
    } else if (s) {
        SurfaceDestroy(s);
    }
    UserLeave();
    return h;
}

HBITMAP NTAPI NtGdiCreateCompatibleBitmap(HDC hdc, int width, int height)
{
    if (width < 0 || height < 0)
        return nullptr;
    /* measured on windows 11: a size of 0 is the stock bitmap. */
    if (!width || !height)
        return GdiStockBitmap() ? (HBITMAP)GdiStockBitmap()->Header.Handle : nullptr;
    UserEnter();
    DC *dc = DcLookup(hdc);
    UCHAR bpp = 32;
    if (dc && dc->Surface && (dc->Flags & DC_MEMORY))
        bpp = dc->Surface->Bpp;
    SURFACE *s = dc ? SurfaceCreate(width, height, bpp, 0) : nullptr;
    HBITMAP h = nullptr;
    if (s && GdiCreateHandle(&s->Header, GDI_TYPE_BITMAP)) {
        h = (HBITMAP)s->Header.Handle;
        if (bpp <= 8 && dc->Surface) {
            memcpy(s->Colors, dc->Surface->Colors, sizeof(s->Colors));
            s->ColorCount = dc->Surface->ColorCount;
        }
    } else if (s) {
        SurfaceDestroy(s);
    }
    UserLeave();
    return h;
}

HBITMAP NTAPI NtGdiCreateDIBSection(HDC hdc, HANDLE section, DWORD offset, const BITMAPINFO *user_info, UINT usage,
                                     UINT header_size, ULONG flags, ULONG_PTR color_space, PVOID *bits_out)
{
    PVOID user = nullptr, view_base = nullptr;
    if (bits_out && !NT_SUCCESS(MimeCopyToUser(bits_out, &user, sizeof(user))))
        return nullptr;
    DIB_DESC d;
    BITMAPINFO *info = capture_info(user_info, usage, &d, FALSE);
    if (!info) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    SIZE_T size = (SIZE_T)d.Stride * (SIZE_T)d.Height;
    NTSTATUS status = STATUS_SUCCESS;
    if (section) {
        PVOID object = nullptr;
        ACCESS_MASK access = 0;
        status = offset & 3 ? STATUS_INVALID_PARAMETER :
            ObReferenceHandle(section, *MmSectionObjectType, KeGetPreviousMode(), &object, &access);
        if (NT_SUCCESS(status)) {
            if ((access & (SECTION_MAP_READ | SECTION_MAP_WRITE)) != (SECTION_MAP_READ | SECTION_MAP_WRITE)) {
                status = STATUS_ACCESS_DENIED;
            } else {
                SIZE_T view_size = size + (offset & 0xffff);
                status = MmMapWritableSection(object, PsGetCurrentProcess(), &view_base,
                                                   offset & ~0xffffull, &view_size);
                if (NT_SUCCESS(status))
                    user = (PUCHAR)view_base + (offset & 0xffff);
            }
            ObDereferenceObject(object);
        }
    } else {
        SIZE_T alloc = size;
        status = ZwAllocateVirtualMemory(NtCurrentProcess(), &user, 0, &alloc, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (!NT_SUCCESS(status)) {
        W32SetLastError(section ? ERROR_INVALID_PARAMETER : ERROR_NOT_ENOUGH_MEMORY);
        W32Free(info);
        return nullptr;
    }
    UserEnter();
    SURFACE *s = W32Alloc(sizeof(SURFACE));
    HBITMAP h = nullptr;
    if (s) {
        s->Width = d.Width;
        s->Height = d.Height;
        s->Bpp = d.Bpp;
        s->Flags = SURF_USER_BITS | (d.TopDown ? SURF_TOPDOWN : 0);
        s->UserBits = user;
        s->UserSize = size;
        s->UserViewBase = view_base;
        s->UserSection = section;
        s->UserSectionOffset = section ? offset : 0;
        s->Stride = d.TopDown ? d.Stride : -d.Stride;
        s->Bits = d.TopDown ? (PUCHAR)user : (PUCHAR)user + (SIZE_T)(d.Height - 1) * (SIZE_T)d.Stride;
        default_masks(s);
        s->Info = info->bmiHeader;
        s->Info.biSizeImage = (DWORD)size;
        if (d.Bpp <= 8) {
            /* measured on windows 11: the table is whole whatever biClrUsed says, black past the colors given. */
            memset(s->Colors, 0, sizeof(s->Colors));
            memcpy(s->Colors, info->bmiColors, d.Colors * sizeof(RGBQUAD));
            for (ULONG i = 0; i < d.Colors; i++)
                s->Colors[i].rgbReserved = 0;
            s->ColorCount = (USHORT)(1u << d.Bpp);
            s->Info.biClrUsed = 1u << d.Bpp;
        } else {
            s->Info.biClrUsed = 0;
            if (d.Compression == BI_BITFIELDS)
                memcpy(s->Masks, info->bmiColors, sizeof(s->Masks));
        }
        if (GdiCreateHandle(&s->Header, GDI_TYPE_BITMAP)) {
            h = (HBITMAP)s->Header.Handle;
            s->UserOwner = PsGetCurrentProcess();
            ObReferenceObject(s->UserOwner);
        } else {
            W32Free(s);
        }
    }
    UserLeave();
    W32Free(info);
    if (!h) {
        if (view_base) {
            ZwUnmapViewOfSection(NtCurrentProcess(), view_base);
        } else {
            SIZE_T zero = 0;
            ZwFreeVirtualMemory(NtCurrentProcess(), &user, &zero, MEM_RELEASE);
        }
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    if (bits_out && !NT_SUCCESS(MimeCopyToUser(bits_out, &user, sizeof(user)))) {
        NtGdiDeleteObjectApp(h);
        return nullptr;
    }
    return h;
}

/*
 * the color table of the bitmap a dc holds, NtGdiDoPalette 4 and 5. measured on windows 11: a dib section of 8 bits
 * a pixel or fewer has one, and a monochrome bitmap reads as black and white and takes no change. anything else is
 * an invalid handle. the reserved byte is not kept.
 */
ULONG NTAPI NtGdiDoPalette(HGDIOBJ object, WORD start, WORD count, PVOID user_entries, DWORD function, BOOL inbound)
{
    if ((function != MIME_PAL_GETDIBCOLORTABLE && function != MIME_PAL_SETDIBCOLORTABLE) || !user_entries || !count)
        return 0;
    BOOLEAN set = function == MIME_PAL_SETDIBCOLORTABLE;
    RGBQUAD entries[256];
    ULONG n = 0;
    BOOLEAN table = FALSE;
    UserEnter();
    DC *dc = DcLookup((HDC)object);
    SURFACE *s = dc ? dc->Surface : nullptr;
    BOOLEAN section = s && (s->Flags & SURF_USER_BITS) && s->Bpp <= 8;
    if (section || (s && s->Bpp == 1 && !set)) {
        table = TRUE;
        ULONG have = section ? s->ColorCount : 2;
        if (start < have)
            n = have - start < count ? have - start : count;
        if (!n) {
        } else if (!section) {
            static const RGBQUAD mono[2] = {{0, 0, 0, 0}, {0xFF, 0xFF, 0xFF, 0}};
            memcpy(entries, mono + start, n * sizeof(RGBQUAD));
        } else if (!set) {
            memcpy(entries, s->Colors + start, n * sizeof(RGBQUAD));
        } else if (NT_SUCCESS(MimeCopyFromUser(entries, user_entries, n * sizeof(RGBQUAD)))) {
            for (ULONG i = 0; i < n; i++)
                entries[i].rgbReserved = 0;
            memcpy(s->Colors + start, entries, n * sizeof(RGBQUAD));
            RECT all = {0, 0, s->Width, s->Height};
            SurfaceMarkDirty(s, &all);
        } else {
            n = 0;
        }
    }
    if (!table)
        W32SetLastError(ERROR_INVALID_HANDLE);
    UserLeave();
    if (n && !set && !NT_SUCCESS(MimeCopyToUser(user_entries, entries, n * sizeof(RGBQUAD))))
        n = 0;
    return n;
}

/* ------------------------------------------------------------------ dcs over caller memory */

/*
 * D3DKMTCreateDCFromMemory: a memory dc over the caller's memory, rows top down at the caller's pitch. ddraw draws
 * on its surfaces with gdi this way. the memory stays the caller's.
 */
NTSTATUS NTAPI NtGdiDdDDICreateDCFromMemory(D3DKMT_CREATEDCFROMMEMORY *user_desc)
{
    D3DKMT_CREATEDCFROMMEMORY d;
    if (!user_desc || !NT_SUCCESS(MimeCopyFromUser(&d, user_desc, sizeof(d))))
        return STATUS_INVALID_PARAMETER;
    UCHAR bpp;
    DWORD masks[3] = {};
    switch (d.Format) {
    case D3DDDIFMT_A8R8G8B8:
    case D3DDDIFMT_X8R8G8B8:
        bpp = 32;
        masks[0] = 0x00FF0000, masks[1] = 0x0000FF00, masks[2] = 0x000000FF;
        break;
    case D3DDDIFMT_R8G8B8:
        bpp = 24;
        masks[0] = 0x00FF0000, masks[1] = 0x0000FF00, masks[2] = 0x000000FF;
        break;
    case D3DDDIFMT_R5G6B5:
        bpp = 16;
        masks[0] = 0xF800, masks[1] = 0x07E0, masks[2] = 0x001F;
        break;
    case D3DDDIFMT_X1R5G5B5:
    case D3DDDIFMT_A1R5G5B5:
        bpp = 16;
        masks[0] = 0x7C00, masks[1] = 0x03E0, masks[2] = 0x001F;
        break;
    case D3DDDIFMT_P8:
        bpp = 8;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    if (!d.pMemory || !d.Width || !d.Height || d.Width > 32768 || d.Height > 32768 ||
        (ULONG64)d.Pitch < ((ULONG64)d.Width * bpp + 7) / 8 || (bpp == 8 && !d.pColorTable))
        return STATUS_INVALID_PARAMETER;
    PALETTEENTRY table[256];
    if (bpp == 8 && !NT_SUCCESS(MimeCopyFromUser(table, d.pColorTable, sizeof(table))))
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    NTSTATUS status = STATUS_NO_MEMORY;
    SURFACE *s = W32Alloc(sizeof(SURFACE));
    DC *dc = s ? DcCreate(DC_MEMORY) : nullptr;
    if (dc) {
        s->Width = (LONG)d.Width;
        s->Height = (LONG)d.Height;
        s->Bpp = bpp;
        s->Flags = SURF_USER_BITS | SURF_FOREIGN | SURF_TOPDOWN;
        s->UserBits = d.pMemory;
        s->UserSize = (SIZE_T)d.Pitch * d.Height;
        s->Stride = (LONG)d.Pitch;
        s->Bits = d.pMemory;
        memcpy(s->Masks, masks, sizeof(masks));
        s->Info = (BITMAPINFOHEADER){sizeof(BITMAPINFOHEADER), (LONG)d.Width, -(LONG)d.Height, 1, bpp,
                                     bpp == 16 ? BI_BITFIELDS : BI_RGB};
        s->Info.biSizeImage = (DWORD)s->UserSize;
        if (bpp == 8) {
            for (ULONG i = 0; i < 256; i++)
                s->Colors[i] = (RGBQUAD){table[i].peBlue, table[i].peGreen, table[i].peRed, 0};
            s->ColorCount = 256;
        }
        DC *ref = d.hDeviceDc ? DcLookup(d.hDeviceDc) : nullptr;
        if (ref) {
            dc->Dpi = ref->Dpi;
            dc->Awareness = ref->Awareness;
        }
        if (GdiCreateHandle(&s->Header, GDI_TYPE_BITMAP)) {
            DcSetSurface(dc, s);
            d.hDc = (HDC)dc->Header.Handle;
            d.hBitmap = s->Header.Handle;
            status = STATUS_SUCCESS;
        }
    }
    if (!NT_SUCCESS(status)) {
        if (dc)
            DcFree(dc);
        W32Free(s);
    }
    UserLeave();
    if (NT_SUCCESS(status) && !NT_SUCCESS(MimeCopyToUser(&user_desc->hDc, &d.hDc, sizeof(d.hDc) + sizeof(d.hBitmap))))
        status = STATUS_INVALID_PARAMETER;
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIDestroyDCFromMemory(const D3DKMT_DESTROYDCFROMMEMORY *user_desc)
{
    D3DKMT_DESTROYDCFROMMEMORY d;
    if (!user_desc || !NT_SUCCESS(MimeCopyFromUser(&d, user_desc, sizeof(d))))
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    DC *dc = DcLookup(d.hDc);
    SURFACE *s = SurfaceLookup(d.hBitmap);
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (dc && s && dc->Surface == s && (s->Flags & SURF_FOREIGN)) {
        GdiDeleteObject(&dc->Header);
        GdiDeleteObject(&s->Header);
        status = STATUS_SUCCESS;
    }
    UserLeave();
    return status;
}

/* At equal 24/32-bit depth GetPixel/PutPixel preserve all the color bytes,
 * including the high byte at 32 bpp. Never expose the source's row padding. */
static int get_rgb_bits(const SURFACE *s, const DIB_DESC *d, UINT start, UINT lines, PUCHAR bits)
{
    SIZE_T bytes = (SIZE_T)d->Stride * lines;
    SIZE_T row = (SIZE_T)d->Width * (d->Bpp / 8);
    LONG first = s->Height - (LONG)start - (d->TopDown ? (LONG)lines : 1);
    const UCHAR *src = s->Bits + (LONG_PTR)first * s->Stride;
    LONG_PTR step = d->TopDown ? s->Stride : -(LONG_PTR)s->Stride;
    BOOLEAN packed = row == (SIZE_T)d->Stride;
    UINT count = lines;
    if (packed && step == d->Stride) {
        row = bytes;
        count = 1;
    }

    /* Pool-owned pixels cannot alias a user buffer. Validate its entire
     * range before a bottom-up read starts writing individual rows. */
    if (packed && (s->Flags & SURF_OWNS_BITS) && !(s->Flags & SURF_USER_BITS)) {
        if ((ULONG_PTR)bits > MIME_USER_ADDRESS_LIMIT + 1 - bytes)
            return 0;
        for (UINT i = 0; i < count; i++)
            if (!NT_SUCCESS(MimeCopyToUser(bits + (SIZE_T)i * d->Stride, src + (LONG_PTR)i * step, row)))
                return 0;
        return (int)lines;
    }

    /* DIB sections can alias the destination through a second mapping.
     * Snapshot before writing anything. W32Alloc zeros any padding. */
    PUCHAR copy = W32Alloc(bytes);
    if (!copy)
        return 0;
    for (UINT i = 0; i < count; i++) {
        PUCHAR dst = copy + (SIZE_T)i * d->Stride;
        const UCHAR *from = src + (LONG_PTR)i * step;
        if (s->Flags & SURF_USER_BITS) {
            if (!NT_SUCCESS(MimeCopyFromUser(dst, from, row))) {
                W32Free(copy);
                return 0;
            }
        } else {
            memcpy(dst, from, row);
        }
    }
    int result = NT_SUCCESS(MimeCopyToUser(bits, copy, bytes)) ? (int)lines : 0;
    W32Free(copy);
    return result;
}

static void default_dib_table(UCHAR bpp, RGBQUAD *out)
{
    static const ULONG low[10] = {0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
                                  0xc0dcc0, 0xa6caf0};
    static const ULONG high[10] = {0xfffbf0, 0xa0a0a4, 0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff,
                                   0x00ffff, 0xffffff};
    static const ULONG vga[16] = {0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0x808080,
                                  0xc0c0c0, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff};
    ULONG n = 1u << bpp;
    for (ULONG i = 0; i < n && i < 256; i++) {
        ULONG v;
        if (bpp == 1)
            v = i ? 0xffffff : 0;
        else if (bpp == 4)
            v = vga[i];
        else if (i < 10)
            v = low[i];
        else if (i >= 246)
            v = high[i - 246];
        else
            v = (i % 8) * 0x20 << 16 | ((i / 8) % 8) * 0x20 << 8 | (i / 64) * 0x40;
        out[i] = (RGBQUAD){(BYTE)v, (BYTE)(v >> 8), (BYTE)(v >> 16), 0};
    }
}

int NTAPI NtGdiGetDIBitsInternal(HDC hdc, HBITMAP bitmap, UINT start, UINT lines, PVOID bits, BITMAPINFO *user_info,
                                 UINT usage, UINT max_bits, UINT max_info)
{
    UCHAR raw[124];
    ULONG size;
    /* Both limits are byte capacities. A header is always required, pixels only for a nonempty read. */
    if (!user_info || max_info < sizeof(size) || !NT_SUCCESS(MimeCopyFromUser(&size, user_info, sizeof(size))))
        return 0;
    BOOLEAN core = size == sizeof(MIME_BITMAPCOREHEADER);
    if (size > max_info || (!core && (size < sizeof(BITMAPINFOHEADER) || size > sizeof(raw))))
        return 0;
    if (!NT_SUCCESS(MimeCopyFromUser(raw, user_info, size)))
        return 0;
    BITMAPINFOHEADER h;
    if (core) {
        const MIME_BITMAPCOREHEADER *c = (const MIME_BITMAPCOREHEADER *)raw;
        if (c->bcSize != size)
            return 0;
        h = (BITMAPINFOHEADER){sizeof(BITMAPINFOHEADER), c->bcWidth, c->bcHeight, c->bcPlanes, c->bcBitCount, BI_RGB};
    } else {
        memcpy(&h, raw, sizeof(h));
        if (h.biSize != size)
            return 0;
    }
    if (!lines)
        bits = nullptr;
    UserEnter();
    SURFACE *s = SurfaceLookup(bitmap);
    if (!s || usage > DIB_PAL_COLORS) {
        UserLeave();
        return 0;
    }
    if (h.biBitCount == 0) {
        if (core) {
            MIME_BITMAPCOREHEADER out = {sizeof(MIME_BITMAPCOREHEADER), (WORD)s->Width, (WORD)s->Height, 1,
                                    s->Bpp >= 16 ? 24 : s->Bpp};
            UserLeave();
            return NT_SUCCESS(MimeCopyToUser(user_info, &out, sizeof(out))) ? 1 : 0;
        }
        memset(raw, 0, sizeof(BITMAPINFOHEADER));
        BITMAPINFOHEADER *out = (BITMAPINFOHEADER *)raw;
        *out = (BITMAPINFOHEADER){sizeof(BITMAPINFOHEADER), s->Width, s->Height, 1, s->Bpp};
        out->biCompression = s->Bpp == 16 || s->Bpp == 32 ? BI_BITFIELDS : BI_RGB;
        out->biSizeImage = (DWORD)((SIZE_T)dib_stride(s->Width, s->Bpp) * s->Height);
        out->biClrUsed = out->biClrImportant = s->Bpp <= 8 ? 1u << s->Bpp : 0;
        UserLeave();
        return NT_SUCCESS(MimeCopyToUser(user_info, raw, sizeof(BITMAPINFOHEADER))) ? 1 : 0;
    }
    DIB_DESC d;
    BITMAPINFO tmp_info;
    tmp_info.bmiHeader = h;
    tmp_info.bmiHeader.biClrUsed = 0;
    if (!describe_dib(&tmp_info, DIB_RGB_COLORS, &d)) {
        UserLeave();
        return 0;
    }
    if (!core) {
        memset(raw + sizeof(BITMAPINFOHEADER), 0, size - sizeof(BITMAPINFOHEADER));
        h.biSize = sizeof(BITMAPINFOHEADER);
        h.biPlanes = 1;
        if (h.biCompression == BI_RGB || h.biCompression == BI_BITFIELDS)
            h.biSizeImage = (DWORD)((SIZE_T)d.Stride * d.Height);
        h.biClrUsed = h.biClrImportant = 0;
        memcpy(raw, &h, sizeof(h));
    }
    union {
        DWORD Masks[3];
        RGBQUAD Quads[256];
        WORD Indices[256];
        RGBTRIPLE Triples[256];
    } table;
    SIZE_T table_size = 0;
    RGBQUAD out_colors[256];
    if (d.Compression == BI_BITFIELDS) {
        if (d.Bpp == 32)
            table.Masks[0] = 0xFF0000, table.Masks[1] = 0xFF00, table.Masks[2] = 0xFF;
        else if (s->Bpp == 16)
            memcpy(table.Masks, s->Masks, sizeof(table.Masks));
        else
            table.Masks[0] = 0x7C00, table.Masks[1] = 0x3E0, table.Masks[2] = 0x1F;
        table_size = sizeof(table.Masks);
    } else if (d.Bpp <= 8) {
        ULONG n = 1u << d.Bpp;
        if (s->Bpp > 8 || s->Bpp != d.Bpp)
            default_dib_table(d.Bpp, out_colors);
        else
            memcpy(out_colors, s->Colors, n * sizeof(RGBQUAD));
        for (ULONG i = 0; i < n; i++) {
            if (usage == DIB_PAL_COLORS)
                table.Indices[i] = (WORD)i;
            else if (core)
                table.Triples[i] = (RGBTRIPLE){out_colors[i].rgbBlue, out_colors[i].rgbGreen, out_colors[i].rgbRed};
            else
                table.Quads[i] = out_colors[i];
        }
        table_size = n * (usage == DIB_PAL_COLORS ? sizeof(WORD) : core ? sizeof(RGBTRIPLE) : sizeof(RGBQUAD));
    }
    /* The normalized table starts at 12 or 40, even for extended input headers. */
    SIZE_T table_offset = core ? sizeof(MIME_BITMAPCOREHEADER) : sizeof(BITMAPINFOHEADER);
    if (table_size > max_info - table_offset) {
        UserLeave();
        return 0;
    }
    int result = 0;
    if (!bits) {
        result = 1;
    } else if (start < (UINT)s->Height) {
        if (lines > (UINT)s->Height - start)
            lines = (UINT)s->Height - start;
        if (lines > (UINT)d.Height)
            lines = (UINT)d.Height;
        if ((ULONG64)d.Stride * lines > max_bits) {
            UserLeave();
            return 0;
        }
        if (lines && s->Bits && s->Bpp == d.Bpp && d.Width == s->Width && (d.Bpp == 32 || d.Bpp == 24) &&
            d.Compression == BI_RGB && !(s->Flags & SURF_FOREIGN)) {
            result = get_rgb_bits(s, &d, start, lines, bits);
        } else {
            LONG width = d.Width < s->Width ? d.Width : s->Width;
            PUCHAR buffer = W32Alloc((SIZE_T)d.Stride * lines);
            SURFACE *dst = buffer ? SurfaceWrap(d.Width, (LONG)lines, d.Bpp, buffer, d.Stride, nullptr) : nullptr;
        if (dst) {
            if (d.Bpp <= 8) {
                memcpy(dst->Colors, out_colors, (SIZE_T)(1u << d.Bpp) * sizeof(RGBQUAD));
                dst->ColorCount = (USHORT)(1u << d.Bpp);
            } else if (h.biCompression == BI_BITFIELDS) {
                memcpy(dst->Masks, table.Masks, sizeof(table.Masks));
            }
            /* scan `start` counts from the bottom; a bottom up buffer starts with it, a top down one ends with it. */
            for (UINT i = 0; i < lines; i++) {
                LONG src_y = s->Height - 1 - (LONG)(start + i);
                LONG dst_y = d.TopDown ? (LONG)(lines - 1 - i) : (LONG)i;
                for (LONG x = 0; x < width; x++)
                    SurfacePutPixel(dst, x, dst_y, SurfaceGetPixel(s, x, src_y));
            }
            if (NT_SUCCESS(MimeCopyToUser(bits, buffer, (SIZE_T)d.Stride * lines)))
                result = (int)lines;
        }
            W32Free(dst);
            W32Free(buffer);
        }
    }
    UserLeave();
    if (result && !core && !NT_SUCCESS(MimeCopyToUser(user_info, raw, size)))
        return 0;
    if (result && table_size && !NT_SUCCESS(MimeCopyToUser((PUCHAR)user_info + table_offset, &table, table_size)))
        return 0;
    return result;
}

/*
 * decodes run length coded rows into a 32 bit bottom up buffer. pixels a code covers get alpha 255, the others stay
 * 0, so blending the result leaves whatever a skip or an early end of line did not cover untouched, as drawing a
 * coded bitmap does. rows count from the bottom, like the codes. truncated or out of range codes stop the decoding
 * and keep what was drawn.
 */
static void decode_rle(const UCHAR *code, SIZE_T size, BOOLEAN four, LONG width, LONG height, const RGBQUAD *colors,
                       ULONG color_count, PULONG out)
{
    LONG x = 0, y = 0;
    SIZE_T i = 0;
    ULONG stride = (ULONG)width;
    while (i + 1 < size) {
        UCHAR count = code[i], value = code[i + 1];
        i += 2;
        if (count) {
            /* a run of one color, or in the 4 bit form of two colors in turn. */
            for (UCHAR n = 0; n < count; n++) {
                UCHAR index = four ? ((n & 1) ? (value & 15) : (value >> 4)) : value;
                if (x < width && y < height) {
                    RGBQUAD c = index < color_count ? colors[index] : (RGBQUAD){0, 0, 0, 0};
                    out[(ULONG)y * stride + (ULONG)x] = 0xFF000000u | (ULONG)c.rgbRed << 16 | (ULONG)c.rgbGreen << 8 |
                                                         c.rgbBlue;
                }
                x++;
            }
            continue;
        }
        if (value == 0) {
            x = 0;
            y++;
        } else if (value == 1) {
            return;
        } else if (value == 2) {
            if (i + 1 >= size)
                return;
            x += code[i];
            y += code[i + 1];
            i += 2;
        } else {
            /* absolute mode: value pixels follow, the bytes padded to a word. */
            SIZE_T bytes = four ? ((SIZE_T)value + 1) / 2 : value;
            if (i + bytes > size)
                bytes = size - i;
            for (UCHAR n = 0; n < value; n++) {
                SIZE_T at = four ? (SIZE_T)(n >> 1) : (SIZE_T)n;
                if (at >= bytes)
                    break;
                UCHAR index = four ? ((n & 1) ? (code[i + at] & 15) : (code[i + at] >> 4)) : code[i + at];
                if (x < width && y < height) {
                    RGBQUAD c = index < color_count ? colors[index] : (RGBQUAD){0, 0, 0, 0};
                    out[(ULONG)y * stride + (ULONG)x] = 0xFF000000u | (ULONG)c.rgbRed << 16 | (ULONG)c.rgbGreen << 8 |
                                                         c.rgbBlue;
                }
                x++;
            }
            i += bytes;
            if (bytes & 1)
                i++;
        }
        if (y >= height)
            return;
    }
}

/*
 * captures caller dib bits into a temporary kernel surface. a run length coded source comes back as 32 bits with
 * alpha and sets *rle: it has to be blended, not copied.
 */
static SURFACE *capture_dib(const void *bits, const BITMAPINFO *user_info, UINT usage, ULONG lines, PVOID *buffer,
                            BITMAPINFO **info_out, BOOLEAN *rle)
{
    DIB_DESC d;
    *rle = FALSE;
    BITMAPINFO *info = capture_info(user_info, usage, &d, TRUE);
    if (!info)
        return nullptr;
    if (d.Compression == BI_RLE8 || d.Compression == BI_RLE4) {
        SIZE_T size = info->bmiHeader.biSizeImage;
        SIZE_T pixels = (SIZE_T)d.Width * (SIZE_T)d.Height * sizeof(ULONG);
        PUCHAR code = size <= 0x4000000 ? W32Alloc(size) : nullptr;
        PULONG decoded = pixels <= 0x20000000 ? W32Alloc(pixels) : nullptr;
        if (!code || !decoded || !NT_SUCCESS(MimeCopyFromUser(code, bits, size))) {
            W32Free(code);
            W32Free(decoded);
            W32Free(info);
            return nullptr;
        }
        decode_rle(code, size, d.Compression == BI_RLE4, d.Width, d.Height, info->bmiColors, d.Colors, decoded);
        W32Free(code);
        DIB_DESC wide = d;
        wide.Bpp = 32;
        wide.Stride = d.Width * 4;
        wide.TopDown = FALSE;
        wide.Compression = BI_RGB;
        SURFACE *s = wrap_dib_bits(&wide, nullptr, decoded, (ULONG)d.Height, 0);
        if (!s) {
            W32Free(decoded);
            W32Free(info);
            return nullptr;
        }
        *buffer = decoded;
        *info_out = info;
        *rle = TRUE;
        return s;
    }
    if (lines == 0 || lines > (ULONG)d.Height)
        lines = (ULONG)d.Height;
    SIZE_T size = (SIZE_T)d.Stride * lines;
    PUCHAR copy = W32Alloc(size);
    if (!copy || !NT_SUCCESS(MimeCopyFromUser(copy, bits, size))) {
        W32Free(copy);
        W32Free(info);
        return nullptr;
    }
    SURFACE *s = wrap_dib_bits(&d, info, copy, lines, 0);
    if (!s) {
        W32Free(copy);
        W32Free(info);
        return nullptr;
    }
    *buffer = copy;
    *info_out = info;
    return s;
}

int NTAPI NtGdiSetDIBitsToDeviceInternal(HDC hdc, int x, int y, DWORD width, DWORD height, int src_x, int src_y,
                                         DWORD start, DWORD lines, const void *bits, const BITMAPINFO *info,
                                         UINT usage, UINT max_bits, UINT max_info, BOOL transform, HANDLE xform)
{
    PVOID buffer;
    BITMAPINFO *captured;
    BOOLEAN coded;
    SURFACE *src = capture_dib(bits, info, usage, lines, &buffer, &captured, &coded);
    if (!src)
        return 0;
    UserEnter();
    DC *dc = DcLookup(hdc);
    int result = 0;
    if (dc && dc->Surface) {
        /* src_y counts from the bottom of the full dib; this band starts at scan `start`. */
        LONG band_top = src->Height - 1 - ((LONG)src_y - (LONG)start) - (LONG)height + 1;
        LONG dx = x, dy = y;
        DcLogicalToSurface(dc, &dx, &dy);
        REGION clip;
        RgnInit(&clip);
        if (DcGetClip(dc, &clip)) {
            if (coded) {
                RECT to = {dx, dy, dx + (LONG)width, dy + (LONG)height};
                RECT from = {src_x, band_top, src_x + (LONG)width, band_top + (LONG)height};
                RECT bounds = {0, 0, src->Width, src->Height}, inside;
                if (RectIntersect(&inside, &from, &bounds) && inside.left == from.left && inside.right == from.right &&
                    inside.top == from.top && inside.bottom == from.bottom)
                    AlphaBlendSurface(dc->Surface, &clip, &to, src, &from, (BLENDFUNCTION){AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            } else {
                BltSurface(dc->Surface, &clip, dx, dy, (LONG)width, (LONG)height, src, src_x, band_top, SRCCOPY, dc);
            }
            RECT r = {dx, dy, dx + (LONG)width, dy + (LONG)height};
            dc->Flags |= DC_DREW;
            SurfaceMarkDrawn(dc->Surface, &r, &clip);
        }
        RgnFree(&clip);
        result = (int)(lines ? lines : (DWORD)src->Height);
    }
    UserLeave();
    W32Free(src);
    W32Free(buffer);
    W32Free(captured);
    return result;
}

int NTAPI NtGdiStretchDIBitsInternal(HDC hdc, int x, int y, int width, int height, int src_x, int src_y,
                                     int src_width, int src_height, const void *bits, const BITMAPINFO *info,
                                     UINT usage, DWORD rop, UINT max_info, UINT max_bits, HANDLE xform)
{
    PVOID buffer;
    BITMAPINFO *captured;
    BOOLEAN coded;
    SURFACE *src = capture_dib(bits, info, usage, 0, &buffer, &captured, &coded);
    if (!src)
        return 0;
    UserEnter();
    DC *dc = DcLookup(hdc);
    int result = 0;
    if (dc && dc->Surface) {
        LONG x0 = x, y0 = y, x1 = x + width, y1 = y + height;
        DcLogicalToSurface(dc, &x0, &y0);
        DcLogicalToSurface(dc, &x1, &y1);
        RECT dst_rect = {x0, y0, x1, y1};
        /* src_y is measured from the bottom of the dib. */
        RECT src_rect = {src_x, src->Height - src_y - src_height, src_x + src_width, src->Height - src_y};
        REGION clip;
        RgnInit(&clip);
        if (DcGetClip(dc, &clip)) {
            if (coded) {
                /* what the codes skip stays as it was, whatever the rop. a guess for the other rops. */
                if (src_rect.left >= 0 && src_rect.top >= 0 && src_rect.right <= src->Width &&
                    src_rect.bottom <= src->Height)
                    AlphaBlendSurface(dc->Surface, &clip, &dst_rect, src, &src_rect,
                                      (BLENDFUNCTION){AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            } else {
                StretchSurface(dc->Surface, &clip, &dst_rect, src, &src_rect, rop, dc->State.StretchMode);
            }
            RECT dirty = {W32Min(x0, x1), W32Min(y0, y1), W32Max(x0, x1), W32Max(y0, y1)};
            dc->Flags |= DC_DREW;
            SurfaceMarkDrawn(dc->Surface, &dirty, &clip);
        }
        RgnFree(&clip);
        result = src_height;
    }
    UserLeave();
    W32Free(src);
    W32Free(buffer);
    W32Free(captured);
    return result;
}

/* ------------------------------------------------------------------ device dependent bits */

/* rows are top-down and padded to 16 bits, the layout of CreateBitmap. */
LONG NTAPI NtGdiGetBitmapBits(HBITMAP bitmap, ULONG size, PUCHAR user_bits)
{
    UserEnter();
    SURFACE *s = SurfaceLookup(bitmap);
    LONG result = 0;
    PUCHAR copy = nullptr;
    if (s) {
        LONG row = ddb_stride(s->Width, s->Bpp);
        ULONG total = (ULONG)row * (ULONG)s->Height;
        if (!user_bits) {
            result = (LONG)total;
        } else if (s->Bits || SurfaceEnsureBits(s)) {
            ULONG n = size < total ? size : total;
            copy = n ? W32Alloc(n) : nullptr;
            if (copy) {
                LONG bytes = (s->Width * s->Bpp + 7) / 8;
                for (ULONG off = 0, y = 0; off < n; y++, off += (ULONG)row) {
                    ULONG chunk = n - off < (ULONG)row ? n - off : (ULONG)row;
                    memcpy(copy + off, s->Bits + (LONG_PTR)y * s->Stride, chunk < (ULONG)bytes ? chunk : (ULONG)bytes);
                }
                result = (LONG)n;
            }
        }
    }
    UserLeave();
    if (copy && !NT_SUCCESS(MimeCopyToUser(user_bits, copy, (SIZE_T)result)))
        result = 0;
    W32Free(copy);
    return result;
}

LONG NTAPI NtGdiSetBitmapBits(HBITMAP bitmap, ULONG size, const UCHAR *user_bits)
{
    if (!user_bits || !size || size > 256 * 1024 * 1024)
        return 0;
    PUCHAR copy = W32Alloc(size);
    if (!copy || !NT_SUCCESS(MimeCopyFromUser(copy, user_bits, size))) {
        W32Free(copy);
        return 0;
    }
    UserEnter();
    SURFACE *s = SurfaceLookup(bitmap);
    LONG result = 0;
    if (s && (s->Bits || SurfaceEnsureBits(s))) {
        LONG row = ddb_stride(s->Width, s->Bpp);
        ULONG total = (ULONG)row * (ULONG)s->Height;
        ULONG n = size < total ? size : total;
        LONG bytes = (s->Width * s->Bpp + 7) / 8;
        for (ULONG off = 0, y = 0; off < n; y++, off += (ULONG)row) {
            ULONG chunk = n - off < (ULONG)row ? n - off : (ULONG)row;
            memcpy(s->Bits + (LONG_PTR)y * s->Stride, copy + off, chunk < (ULONG)bytes ? chunk : (ULONG)bytes);
        }
        RECT all = {0, 0, s->Width, s->Height};
        SurfaceMarkDirty(s, &all);
        result = (LONG)n;
    }
    UserLeave();
    W32Free(copy);
    return result;
}
