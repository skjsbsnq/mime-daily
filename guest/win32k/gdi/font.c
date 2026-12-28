/*
 * fonts: the face registry built from \SystemRoot\Fonts, logical font matching, realization at a pixel size and
 * the glyph cache.
 *
 * font files are large, so registration only reads the table directory and the name, OS/2 and head tables. a file
 * is loaded whole the first time one of its faces is realized.
 */
#include "font_private.h"
#include <mime/win32/winbase.h>

#define MAX_FACES 1024
#define FACES_PER_BLOCK 16
#define FONT_TAG W32_TAG('W', 'f', 'n', 't')

/* Allocate the face records as needed while keeping realized face pointers stable. */
static FONT_FACE *g_faces[MAX_FACES / FACES_PER_BLOCK];

static FONT_FACE *face_at(ULONG index)
{
    return &g_faces[index / FACES_PER_BLOCK][index % FACES_PER_BLOCK];
}
static ULONG g_face_count;
/* set once the kernel thread scanning the fonts directory is done. */
static KEVENT g_scanned;
static BOOLEAN g_scanning;
static LIST_ENTRY g_instances = {&g_instances, &g_instances};
LOGFONTW W32SystemFont;

static void *alloc_cb(void *ctx, size_t size)
{
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, FONT_TAG);
}

static void free_cb(void *ctx, void *p)
{
    ExFreePool(p);
}

const MimeAllocator FontAllocator = {alloc_cb, free_cb, nullptr};

/* ------------------------------------------------------------------ file access */

static HANDLE open_font_file(PCWSTR path)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, nullptr, 0, FILE_SHARE_READ, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, nullptr, 0)))
        return nullptr;
    return h;
}

static BOOLEAN read_at(HANDLE h, ULONG64 offset, PVOID buffer, ULONG length)
{
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;
    off.QuadPart = (LONGLONG)offset;
    NTSTATUS status = ZwReadFile(h, nullptr, nullptr, nullptr, &iosb, buffer, length, &off, nullptr);
    return NT_SUCCESS(status) && iosb.Information == length;
}

static ULONG64 file_size(HANDLE h)
{
    FILE_STANDARD_INFORMATION info;
    IO_STATUS_BLOCK iosb;
    if (!NT_SUCCESS(ZwQueryInformationFile(h, &iosb, &info, sizeof(info), FileStandardInformation)))
        return 0;
    return (ULONG64)info.EndOfFile.QuadPart;
}

/* font bytes come from an open file during registration, otherwise from memory. */
typedef struct FONT_SOURCE {
    HANDLE File;
    const UCHAR *Data;
    SIZE_T Size;
} FONT_SOURCE;

static BOOLEAN source_read(const FONT_SOURCE *src, ULONG64 offset, PVOID buffer, ULONG length)
{
    if (src->Data) {
        if (offset > src->Size || length > src->Size - offset)
            return FALSE;
        memcpy(buffer, src->Data + offset, length);
        return TRUE;
    }
    return read_at(src->File, offset, buffer, length);
}

static BOOLEAN load_file(FONT_FILE *f)
{
    if (f->Data)
        return TRUE;
    if (f->Failed || f->Memory)
        return FALSE;
    HANDLE h = open_font_file(f->Path);
    if (h) {
        const void *mapped = nullptr;
        SIZE_T mapped_size = 0;
        PVOID ref = nullptr;
        if (MimeMapReadOnlyFile(h, &mapped, &mapped_size, &ref) && mapped_size && mapped_size < 128 * 1024 * 1024) {
            f->Data = (PUCHAR)mapped;
            f->Size = mapped_size;
            f->WindowRef = ref;
            f->Mapped = TRUE;
        } else {
            MimeUnmapReadOnlyFile(ref);
            ULONG64 size = file_size(h);
            ULONG64 limit = (f->FaceCount > 1 ? 128ull : 64ull) << 20;
            if (size && size < limit) {
                f->Data = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, FONT_TAG);
                if (f->Data && read_at(h, 0, f->Data, (ULONG)size)) {
                    f->Size = size;
                } else if (f->Data) {
                    ExFreePool(f->Data);
                    f->Data = nullptr;
                }
            }
        }
        ZwClose(h);
    }
    if (!f->Data) {
        f->Failed = TRUE;
        W32Trace("win32k: cannot load font %ws\n", f->Path);
    }
    return f->Data != nullptr;
}

/* ------------------------------------------------------------------ registration */

static USHORT be16(const UCHAR *p)
{
    return (USHORT)(p[0] << 8 | p[1]);
}

static ULONG be32(const UCHAR *p)
{
    return (ULONG)p[0] << 24 | (ULONG)p[1] << 16 | (ULONG)p[2] << 8 | p[3];
}

/* copies a name record: localized=FALSE prefers English (0x0409), localized=TRUE picks distinct CJK/non-English. */
static BOOLEAN name_record_ex(const UCHAR *name, ULONG size, USHORT id, BOOLEAN localized, PWSTR out, ULONG chars)
{
    if (size < 6 || !chars)
        return FALSE;
    USHORT count = be16(name + 2), strings = be16(name + 4);
    LONG best = -1, best_score = -1;
    for (USHORT i = 0; i < count && 6u + (i + 1u) * 12u <= size; i++) {
        const UCHAR *r = name + 6 + i * 12;
        USHORT platform = be16(r), encoding = be16(r + 2), lang = be16(r + 4), nid = be16(r + 6);
        if (nid != id)
            continue;
        if (platform == 3) {
            if (encoding != 1 && encoding != 0 && encoding != 10 && encoding != 3)
                continue;
        } else if (platform == 0) {
            if (localized)
                continue;
        } else {
            continue;
        }
        LONG score = -1;
        if (!localized) {
            score = (platform == 3 ? 10 : 4) + (lang == 0x0409 ? 4 : 0) + (encoding != 3 ? 2 : 0);
        } else if (platform == 3 && lang != 0x0409 && (lang & 0x3FF) != 0x09) {
            score = (lang == 0x0804 ? 20 : (lang & 0x3FF) == 0x04 ? 15 : 10) + (encoding != 3 ? 2 : 0);
        }
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    if (best < 0)
        return FALSE;
    const UCHAR *r = name + 6 + best * 12;
    USHORT platform = be16(r), encoding = be16(r + 2);
    ULONG length = be16(r + 8), offset = be16(r + 10);
    if ((ULONG)strings + offset + length > size)
        return FALSE;
    if (platform == 3 && encoding == 3) {
        size_t total = mime_ttf_decode_cp936(name + strings + offset, length, (uint16_t *)out, chars - 1);
        ULONG n = (ULONG)(total < chars ? total : chars - 1);
        out[n] = 0;
        return n > 0;
    }
    ULONG n = length / 2;
    if (n >= chars)
        n = chars - 1;
    for (ULONG k = 0; k < n; k++)
        out[k] = be16(name + strings + offset + 2 * k);
    out[n] = 0;
    return n > 0;
}

static BOOLEAN name_record(const UCHAR *name, ULONG size, USHORT id, PWSTR out, ULONG chars)
{
    return name_record_ex(name, size, id, FALSE, out, chars);
}

typedef struct TABLE_REF {
    ULONG Offset;
    ULONG Length;
} TABLE_REF;

static BOOLEAN read_table(const FONT_SOURCE *src, const TABLE_REF *t, PUCHAR buffer, ULONG size)
{
    if (!t->Offset || t->Length < size)
        return FALSE;
    return source_read(src, t->Offset, buffer, size);
}

static void append_word(PWSTR to, ULONG room, PCWSTR word, ULONG chars)
{
    ULONG at = (ULONG)wcslen(to);
    if (at && at + 1 < room)
        to[at++] = L' ';
    for (ULONG i = 0; i < chars && at + 1 < room; i++)
        to[at++] = word[i];
    to[at] = 0;
}

/*
 * measured on windows 11 with Bahnschrift: each named instance of a variable font is a face of GDI. its style is the
 * name of the instance, its full name the family and that style, its weight the place on the weight axis. Regular
 * and Bold stay in the family, any other word of the style goes into the name of a family of its own.
 */
static void register_instances(FONT_FACE *base, const FONT_SOURCE *src, const TABLE_REF *fvar, const UCHAR *names,
                               ULONG names_size)
{
    UCHAR v[1024];
    if (!fvar->Offset || fvar->Length < 16 || fvar->Length > sizeof(v) || !source_read(src, fvar->Offset, v, fvar->Length))
        return;
    ULONG axes_at = be16(v + 4), axes = be16(v + 8), axis_size = be16(v + 10), count = be16(v + 12), size = be16(v + 14);
    ULONG first = axes_at + axes * axis_size;
    if (!axes || axes > MIME_TTF_MAX_AXES || axis_size < 20 || size < 4 + 4 * axes || first + count * size > fvar->Length)
        return;
    FONT_FACE model = *base;
    WCHAR family[LF_FACESIZE];
    wcscpy(family, model.Family);
    /* Keep the pre-existing default face and its localized aliases first. */
    BOOLEAN used = TRUE;
    for (ULONG i = 0; i < count; i++) {
        const UCHAR *rec = v + first + i * size;
        WCHAR style[LF_FACESIZE];
        if (!name_record(names, names_size, be16(rec), style, LF_FACESIZE) || !style[0])
            continue;
        FONT_FACE *face = base;
        if (used) {
            if (g_face_count >= MAX_FACES)
                return;
            FONT_FACE **block = &g_faces[g_face_count / FACES_PER_BLOCK];
            if (!*block && !(*block = W32Alloc(FACES_PER_BLOCK * sizeof(FONT_FACE))))
                return;
            face = face_at(g_face_count);
            *face = model;
        }
        face->Instance = (USHORT)(i + 1);
        wcscpy(face->Style, style);
        for (ULONG a = 0; a < axes; a++)
            if (be32(v + axes_at + a * axis_size) == 0x77676874) /* wght */
                face->Weight = (LONG)(((LONGLONG)(LONG)be32(rec + 4 + 4 * a) + 0x8000) >> 16);
        wcscpy(face->Family, family);
        wcscpy(face->FullName, family);
        append_word(face->FullName, LF_FULLFACESIZE, style, (ULONG)wcslen(style));
        /* Instance names are local to the face; never reuse the base full name
         * as an alias for every weight. Static CJK font aliases remain intact. */
        face->AltFullName[0] = 0;
        if (model.AltFamily[0]) {
            WCHAR localized_style[LF_FACESIZE];
            if (!name_record_ex(names, names_size, be16(rec), TRUE, localized_style, LF_FACESIZE))
                wcscpy(localized_style, style);
            wcscpy(face->AltFullName, model.AltFamily);
            append_word(face->AltFullName, LF_FULLFACESIZE, localized_style, (ULONG)wcslen(localized_style));
        }
        face->Italic = model.Italic;
        for (PCWSTR word = style; *word;) {
            ULONG n = 0;
            while (word[n] && word[n] != L' ')
                n++;
            BOOLEAN italic = n == 6 && !_wcsnicmp(word, L"Italic", 6);
            if (italic)
                face->Italic = TRUE;
            else if (!(n == 4 && !_wcsnicmp(word, L"Bold", 4)) && !(n == 7 && !_wcsnicmp(word, L"Regular", 7)))
            {
                append_word(face->Family, LF_FACESIZE, word, n);
                if (face->AltFamily[0])
                    append_word(face->AltFamily, LF_FACESIZE, word, n);
            }
            word += n;
            while (*word == L' ')
                word++;
        }
        if (used) {
            face->File->FaceCount++;
            g_face_count++;
        }
        used = TRUE;
    }
}

static void register_face(FONT_FILE *file, const FONT_SOURCE *src, ULONG64 dir_offset, ULONG face_index)
{
    UCHAR header[12];
    if (!source_read(src, dir_offset, header, sizeof(header)))
        return;
    ULONG version = be32(header);
    if (version != 0x00010000 && version != 0x4F54544F && version != 0x74727565)
        return;
    USHORT tables = be16(header + 4);
    if (tables > 64)
        return;
    UCHAR dir[64 * 16];
    if (!source_read(src, dir_offset + 12, dir, tables * 16u))
        return;
    TABLE_REF name = {0, 0}, os2 = {0, 0}, head = {0, 0}, hhea = {0, 0}, cmap = {0, 0}, post = {0, 0}, fvar = {0, 0};
    BOOLEAN glyf = FALSE, cff = FALSE, dsig = FALSE;
    for (USHORT i = 0; i < tables; i++) {
        const UCHAR *t = dir + i * 16;
        ULONG tag = be32(t);
        TABLE_REF ref = {be32(t + 8), be32(t + 12)};
        switch (tag) {
        case 0x6E616D65: /* name */
            name = ref;
            break;
        case 0x4F532F32: /* OS/2 */
            os2 = ref;
            break;
        case 0x68656164: /* head */
            head = ref;
            break;
        case 0x68686561: /* hhea */
            hhea = ref;
            break;
        case 0x636D6170: /* cmap */
            cmap = ref;
            break;
        case 0x706F7374: /* post */
            post = ref;
            break;
        case 0x44534947: /* DSIG */
            dsig = TRUE;
            break;
        case 0x66766172: /* fvar */
            fvar = ref;
            break;
        case 0x43464620: /* CFF */
            cff = TRUE;
            break;
        case 0x676C7966: /* glyf */
            glyf = TRUE;
            break;
        }
    }
    if (!name.Offset || !name.Length || name.Length > 512 * 1024 || (!glyf && !cff) || g_face_count >= MAX_FACES)
        return;
    UCHAR *names = ExAllocatePool2(POOL_FLAG_NON_PAGED, name.Length, FONT_TAG);
    if (!names)
        return;
    FONT_FACE **block = &g_faces[g_face_count / FACES_PER_BLOCK];
    if (!*block) {
        *block = W32Alloc(FACES_PER_BLOCK * sizeof(FONT_FACE));
        if (!*block) {
            ExFreePool(names);
            return;
        }
    }
    FONT_FACE *face = face_at(g_face_count);
    memset(face, 0, sizeof(*face));
    face->Signed = dsig;
    face->Postscript = cff && !glyf;
    if (source_read(src, name.Offset, names, name.Length) &&
        name_record(names, name.Length, 1, face->Family, LF_FACESIZE)) {
        if (name_record_ex(names, name.Length, 1, TRUE, face->AltFamily, LF_FACESIZE) &&
            !_wcsicmp(face->AltFamily, face->Family))
            face->AltFamily[0] = 0;
        if (!name_record(names, name.Length, 16, face->TypoFamily, LF_FACESIZE))
            wcscpy(face->TypoFamily, face->Family);
        if (name_record_ex(names, name.Length, 16, TRUE, face->AltTypoFamily, LF_FACESIZE) &&
            !_wcsicmp(face->AltTypoFamily, face->TypoFamily))
            face->AltTypoFamily[0] = 0;
        if (!face->AltTypoFamily[0] && face->AltFamily[0])
            wcscpy(face->AltTypoFamily, face->AltFamily);
        if (!name_record(names, name.Length, 4, face->FullName, LF_FULLFACESIZE))
            wcscpy(face->FullName, face->Family);
        if (name_record_ex(names, name.Length, 4, TRUE, face->AltFullName, LF_FULLFACESIZE) &&
            !_wcsicmp(face->AltFullName, face->FullName))
            face->AltFullName[0] = 0;
        if (!face->AltFullName[0] && face->AltFamily[0])
            wcscpy(face->AltFullName, face->AltFamily);
        if (!name_record(names, name.Length, 2, face->Style, LF_FACESIZE))
            wcscpy(face->Style, L"Regular");
        face->File = file;
        face->FaceIndex = face_index;
        face->DirOffset = (ULONG)dir_offset;
        face->Weight = FW_NORMAL;
        face->UnitsPerEm = 2048;
        UCHAR h[54];
        if (read_table(src, &head, h, sizeof(h))) {
            face->UnitsPerEm = be16(h + 18) ? be16(h + 18) : 2048;
            USHORT mac_style = be16(h + 44);
            face->Weight = (mac_style & 1) ? FW_BOLD : FW_NORMAL;
            face->Italic = (mac_style & 2) != 0;
        }
        LONG ascender = 0, descender = 0, gap = 0;
        UCHAR hh[36];
        if (read_table(src, &hhea, hh, sizeof(hh))) {
            ascender = (SHORT)be16(hh + 4);
            descender = (SHORT)be16(hh + 6);
            gap = (SHORT)be16(hh + 8);
            face->MaxAdvance = be16(hh + 10);
        }
        face->WinAscent = ascender;
        face->WinDescent = -descender;
        BOOLEAN family_known = FALSE;
        UCHAR o[96];
        memset(o, 0, sizeof(o));
        ULONG os2_size = os2.Length < sizeof(o) ? os2.Length : sizeof(o);
        if (os2_size >= 78 && read_table(src, &os2, o, os2_size)) {
            face->AvgWidth = (SHORT)be16(o + 2);
            face->Weight = be16(o + 4);
            face->Italic = (be16(o + 62) & 1) != 0;
            face->Fixed = o[32 + 3] == 9; /* panose proportion monospaced */
            family_known = TRUE;
            if (o[32] == 3)
                face->PitchFamily = FF_SCRIPT;
            else if (o[32] == 4 || (face->Postscript && o[32] == 5))
                face->PitchFamily = FF_DECORATIVE;
            else if (face->Postscript && (face->Fixed || o[33] < 2 || o[33] > 15))
                face->PitchFamily = FF_MODERN;
            else if (face->Fixed)
                face->PitchFamily = FF_MODERN;
            else if (o[33] >= 2 && o[33] <= 10)
                face->PitchFamily = FF_ROMAN;
            else if (o[33] >= 11 && o[33] <= 15)
                face->PitchFamily = FF_SWISS;
            face->WinAscent = be16(o + 74);
            face->WinDescent = be16(o + 76);
            for (int k = 0; k < 4; k++)
                face->Signature.fsUsb[k] = be32(o + 42 + 4 * k);
            if (be16(o) >= 1 && os2_size >= 86) {
                face->Signature.fsCsb[0] = be32(o + 78);
                face->Signature.fsCsb[1] = be32(o + 82);
            }
        }
        if (face->Postscript && face->Fixed)
            face->PitchFamily = FF_MODERN;
        if (!face->Signature.fsCsb[0])
            face->Signature.fsCsb[0] = 1; /* latin 1 */
        UCHAR pp[16];
        if (read_table(src, &post, pp, sizeof(pp)) && be32(pp + 12))
            face->Fixed = TRUE;
        if (!family_known)
            face->PitchFamily = face->Fixed ? FF_MODERN : FF_SWISS;
        LONG leading = gap + ascender - descender - (face->WinAscent + face->WinDescent);
        face->LineGap = leading > 0 ? leading : 0;
        /* a symbol face has a windows symbol cmap subtable. */
        UCHAR c[4 + 8 * 16];
        if (cmap.Offset && cmap.Length >= 4 && source_read(src, cmap.Offset, c, 4)) {
            USHORT n = be16(c + 2);
            if (n > 16)
                n = 16;
            if (cmap.Length >= 4u + 8u * n && source_read(src, cmap.Offset + 4, c + 4, 8u * n))
                for (USHORT k = 0; k < n; k++)
                    if (be16(c + 4 + 8 * k) == 3 && be16(c + 6 + 8 * k) == 0)
                        face->Symbol = TRUE;
        }
        if (face->Symbol)
            face->Signature.fsCsb[0] |= 0x80000000u;
        file->FaceCount++;
        g_face_count++;
        register_instances(face, src, &fvar, names, name.Length);
    }
    ExFreePool(names);
}

/* counts the fonts added, after which the characters of the linked fonts are looked up again: a font may come first. */
static ULONG g_font_generation;

static void register_raster(FONT_FILE *file, const FONT_SOURCE *src)
{
    SIZE_T size = src->Data ? src->Size : (SIZE_T)file_size(src->File);
    if (!size || size > 1024 * 1024)
        return;
    UCHAR *data = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, FONT_TAG);
    if (!data)
        return;
    ULONG offsets[32], sizes[32];
    ULONG count = source_read(src, 0, data, (ULONG)size) ? FntList(data, size, offsets, sizes, 32) : 0;
    for (ULONG i = 0; i < count && g_face_count < MAX_FACES; i++) {
        FONT_FACE **block=&g_faces[g_face_count/FACES_PER_BLOCK];
        if(!*block && !(*block=W32Alloc(FACES_PER_BLOCK*sizeof(FONT_FACE)))) break;
        FONT_FACE *face = face_at(g_face_count);
        memset(face, 0, sizeof(*face));
        if (!FntRead(data + offsets[i], sizes[i], &face->Fnt))
            continue;
        const FNT_INFO *fnt = &face->Fnt;
        for (ULONG c = 0; fnt->Face[c]; c++)
            face->Family[c] = (UCHAR)fnt->Face[c];
        wcscpy(face->TypoFamily, face->Family);
        wcscpy(face->FullName, face->Family);
        wcscpy(face->Style, fnt->Weight >= FW_SEMIBOLD ? (fnt->Italic ? L"Bold Italic" : L"Bold")
                            : fnt->Italic              ? L"Italic"
                                                       : L"Regular");
        face->File = file;
        face->FaceIndex = i;
        face->DirOffset = offsets[i];
        face->Raster = TRUE;
        face->Weight = fnt->Weight ? fnt->Weight : FW_NORMAL;
        face->Italic = fnt->Italic != 0;
        /* the low bit of the pitch is set for a font of variable pitch, as in TEXTMETRIC. */
        face->Fixed = !(fnt->PitchAndFamily & 1);
        face->PitchFamily = fnt->PitchAndFamily & 0xF0;
        face->Symbol = fnt->CharSet == SYMBOL_CHARSET;
        face->UnitsPerEm = fnt->PixHeight;
        face->WinAscent = fnt->Ascent;
        face->WinDescent = fnt->PixHeight - fnt->Ascent;
        face->AvgWidth = fnt->AvgWidth;
        face->MaxAdvance = fnt->MaxWidth;
        face->LineGap = fnt->ExternalLeading;

        /* a raster face has no font signature, GetTextCharsetInfo gives it zeros. */
        file->FaceCount++;
        g_face_count++;
    }
    ExFreePool(data);
}

static void register_source(FONT_FILE *file, const FONT_SOURCE *src)
{
    UCHAR header[12];
    g_font_generation++;
    file->FirstFace = g_face_count;
    if (!source_read(src, 0, header, sizeof(header)))
        return;
    if(header[0]=='M' && header[1]=='Z') {
        register_raster(file,src);
    } else if (be32(header) == 0x74746366) { /* ttcf */
        ULONG count = be32(header + 8);
        UCHAR offsets[64][4];
        if (count > RTL_NUMBER_OF(offsets))
            count = RTL_NUMBER_OF(offsets);
        if (source_read(src, 12, offsets, count * 4))
            for (ULONG i = 0; i < count; i++)
                register_face(file, src, be32(offsets[i]), i);
    } else {
        register_face(file, src, 0, 0);
    }
}

/* boot does not wait for the fonts directory scan, so this waits for it. */
static void wait_scanned(void)
{
    if (g_scanning)
        KeWaitForSingleObject(&g_scanned, Executive, KernelMode, FALSE, nullptr);
}

/* returns the number of faces added. */
static ULONG register_file(PCWSTR path, HANDLE owner, BOOLEAN hidden)
{
    if (wcslen(path) >= MAX_PATH)
        return 0;
    HANDLE h = open_font_file(path);
    if (!h)
        return 0;
    FONT_FILE *file = W32Alloc(sizeof(FONT_FILE));
    if (!file) {
        ZwClose(h);
        return 0;
    }
    wcscpy(file->Path, path);
    file->OwnerPid = owner;
    file->Hidden = hidden;
    const void *mapped = nullptr;
    SIZE_T mapped_size = 0;
    PVOID ref = nullptr;
    FONT_SOURCE src = {h, nullptr, 0};
    if (MimeMapReadOnlyFile(h, &mapped, &mapped_size, &ref) && mapped_size) {
        src.File = nullptr;
        src.Data = mapped;
        src.Size = mapped_size;
    }
    register_source(file, &src);
    MimeUnmapReadOnlyFile(ref);
    ZwClose(h);
    ULONG added = file->FaceCount;
    if (!added)
        W32Free(file);
    return added;
}

ULONG FontRegisterFile(PCWSTR path, HANDLE owner, BOOLEAN hidden)
{
    wait_scanned();
    return register_file(path, owner, hidden);
}

/* the data is copied into the kernel. */
ULONG FontRegisterMemory(PVOID data, SIZE_T size, HANDLE owner, FONT_FILE **out)
{
    *out = nullptr;
    wait_scanned();
    if (!size)
        return 0;
    FONT_FILE *file = W32Alloc(sizeof(FONT_FILE));
    if (!file)
        return 0;
    file->Data = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, FONT_TAG);
    if (!file->Data) {
        W32Free(file);
        return 0;
    }
    memcpy(file->Data, data, size);
    file->Size = size;
    file->Memory = TRUE;
    file->Hidden = TRUE;
    file->OwnerPid = owner;
    FONT_SOURCE src = {nullptr, file->Data, size};
    register_source(file, &src);
    if (!file->FaceCount) {
        ExFreePool(file->Data);
        W32Free(file);
        return 0;
    }
    *out = file;
    return file->FaceCount;
}

ULONG FontFaceCount(void)
{
    wait_scanned();
    return g_face_count;
}

FONT_FACE *FontFaceAt(ULONG index)
{
    wait_scanned();
    return index < g_face_count ? face_at(index) : nullptr;
}

BOOLEAN FontFaceVisible(FONT_FACE *f)
{
    if (f->File->Removed)
        return FALSE;
    return !f->File->OwnerPid || f->File->OwnerPid == PsGetCurrentProcessId();
}

/* private fonts die with their process; realized instances keep the data alive. */
void FontReleaseProcess(HANDLE pid)
{
    /* directory faces have no owner, and no process can have added its own before they are read. */
    if (g_scanning && !KeReadStateEvent(&g_scanned))
        return;
    for (ULONG i = 0; i < g_face_count; i++) {
        FONT_FILE *f = face_at(i)->File;
        if (f->OwnerPid == pid)
            f->Removed = TRUE;
    }
}

static BOOLEAN has_suffix(PCWSTR name, ULONG chars, PCWSTR suffix)
{
    ULONG n = (ULONG)wcslen(suffix);
    return chars >= n && !_wcsnicmp(name + chars - n, suffix, n);
}

static void scan_fonts(void)
{
    UNICODE_STRING dir_name = RTL_CONSTANT_STRING(L"\\SystemRoot\\Fonts");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &dir_name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    HANDLE dir;
    NTSTATUS status = ZwCreateFile(&dir, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb, nullptr, 0,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                   FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    if (!NT_SUCCESS(status)) {
        W32Trace("win32k: cannot open the fonts directory: %08x\n", status);
        return;
    }
    UCHAR *buffer = W32Alloc(16384);
    BOOLEAN restart = TRUE;
    while (buffer) {
        status = ZwQueryDirectoryFile(dir, nullptr, nullptr, nullptr, &iosb, buffer, 16384, FileDirectoryInformation, FALSE,
                                      nullptr, restart);
        restart = FALSE;
        if (!NT_SUCCESS(status))
            break;
        FILE_DIRECTORY_INFORMATION *info = (FILE_DIRECTORY_INFORMATION *)buffer;
        for (;;) {
            ULONG chars = info->FileNameLength / sizeof(WCHAR);
            if (has_suffix(info->FileName, chars, L".ttf") || has_suffix(info->FileName, chars, L".ttc") ||
                has_suffix(info->FileName, chars, L".otf") || has_suffix(info->FileName, chars, L".fon") ||
                has_suffix(info->FileName, chars, L".fnt")) {
                WCHAR path[MAX_PATH];
                wcscpy(path, L"\\SystemRoot\\Fonts\\");
                ULONG base = (ULONG)wcslen(path);
                if (base + chars < MAX_PATH) {
                    memcpy(path + base, info->FileName, chars * sizeof(WCHAR));
                    path[base + chars] = 0;
                    register_file(path, nullptr, FALSE);
                }
            }
            if (!info->NextEntryOffset)
                break;
            info = (FILE_DIRECTORY_INFORMATION *)((UCHAR *)info + info->NextEntryOffset);
        }
    }
    W32Free(buffer);
    ZwClose(dir);
    W32Trace("win32k: %u font faces registered\n", g_face_count);
}

static void NTAPI scan_thread(PVOID context)
{
    scan_fonts();
    KeSetEvent(&g_scanned, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/*
 * scanning the fonts directory takes 20 milliseconds, a fifth of boot, and nothing needs the faces before a window
 * is drawn, so a thread does it while boot goes on.
 */
void FontInitialize(void)
{
    KeInitializeEvent(&g_scanned, NotificationEvent, FALSE);
    HANDLE thread;
    g_scanning = TRUE;
    if (NT_SUCCESS(PsCreateSystemThread(&thread, 0, nullptr, nullptr, nullptr, scan_thread, nullptr))) {
        ZwClose(thread);
        return;
    }
    g_scanning = FALSE;
    scan_fonts();
}

/* ------------------------------------------------------------------ table access */

BOOLEAN FontReadTable(FONT_FACE *f, ULONG tag, ULONG offset, PVOID buffer, ULONG size, ULONG *table_size)
{
    if(f->Raster) return FALSE;
    FONT_FILE *file = f->File;
    HANDLE h = nullptr;
    PVOID ref = nullptr;
    FONT_SOURCE src = {nullptr, file->Data, file->Size};
    if (!file->Data) {
        h = open_font_file(file->Path);
        if (!h)
            return FALSE;
        const void *mapped = nullptr;
        SIZE_T mapped_size = 0;
        if (MimeMapReadOnlyFile(h, &mapped, &mapped_size, &ref) && mapped_size) {
            src.Data = mapped;
            src.Size = mapped_size;
        } else {
            src.File = h;
            src.Size = (SIZE_T)file_size(h);
        }
    }
    BOOLEAN ok = FALSE;
    ULONG start = 0, length = 0;
    if (tag == 0) {
        /* the whole face: for a ttc collection, starting at the face's own table directory. */
        start = f->DirOffset;
        length = (ULONG)(src.Size - f->DirOffset);
        ok = src.Size > f->DirOffset;
    } else if (tag == 0x74746366) {
        UCHAR head[4];
        if (source_read(&src, 0, head, 4) && be32(head) == 0x74746366) {
            start = 0;
            length = (ULONG)src.Size;
            ok = TRUE;
        }
    } else {
        UCHAR header[12];
        UCHAR dir[64 * 16];
        if (source_read(&src, f->DirOffset, header, sizeof(header))) {
            USHORT tables = be16(header + 4);
            if (tables <= 64 && source_read(&src, f->DirOffset + 12, dir, tables * 16u))
                for (USHORT i = 0; i < tables; i++)
                    if (be32(dir + i * 16) == tag) {
                        start = be32(dir + i * 16 + 8);
                        length = be32(dir + i * 16 + 12);
                        ok = (ULONG64)start + length <= src.Size;
                        break;
                    }
        }
    }
    if (ok && table_size)
        *table_size = length;
    if (ok && buffer && size) {
        if (offset >= length || size > length - offset)
            ok = FALSE;
        else
            ok = source_read(&src, (ULONG64)start + offset, buffer, size);
    }
    MimeUnmapReadOnlyFile(ref);
    if (h)
        ZwClose(h);
    return ok;
}

/* ------------------------------------------------------------------ matching */

/* the FontSubstitutes registry key of windows, plus bitmap faces mapped to outline ones. */
static const MIME_FONT_SUBSTITUTE g_substitutes[] = {MIME_FONT_SUBSTITUTES};

static PCWSTR substitute(PCWSTR name)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_substitutes); i++)
        if (!_wcsicmp(name, g_substitutes[i].From))
            return g_substitutes[i].To;
    return name;
}

static BOOLEAN lookup_reg_substitute(PCWSTR name, PWSTR out)
{
    if (!name || !name[0])
        return FALSE;
    UNICODE_STRING key_path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &key_path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    HANDLE hkey = nullptr;
    if (!NT_SUCCESS(ZwOpenKey(&hkey, KEY_QUERY_VALUE, &oa)))
        return FALSE;
    UNICODE_STRING val_name;
    RtlInitUnicodeString(&val_name, name);
    struct {
        ULONG TitleIndex;
        ULONG Type;
        ULONG DataLength;
        WCHAR Data[LF_FACESIZE * 2];
    } info;
    ULONG result_len = 0;
    BOOLEAN ok = FALSE;
    if (NT_SUCCESS(ZwQueryValueKey(hkey, &val_name, 2 /* KeyValuePartialInformation */, &info, sizeof(info),
                                    &result_len))) {
        if (info.Type == REG_SZ && info.DataLength <= sizeof(info.Data)) {
            const WCHAR *s = info.Data;
            ULONG max_chars = info.DataLength / sizeof(WCHAR);
            ULONG n = 0;
            while (n < max_chars && n + 1 < LF_FACESIZE && s[n] && s[n] != L',') {
                out[n] = s[n];
                n++;
            }
            out[n] = 0;
            ok = n > 0;
        }
    }
    ZwClose(hkey);
    return ok;
}

static BOOLEAN has_cjk_hint(PCWSTR s, BYTE charset)
{
    if (charset == GB2312_CHARSET || charset == CHINESEBIG5_CHARSET)
        return TRUE;
    if (!s)
        return FALSE;
    for (const WCHAR *p = s; *p; p++)
        if ((*p >= 0x4E00 && *p <= 0x9FFF) || (*p >= 0x3400 && *p <= 0x4DBF))
            return TRUE;
    return wcsstr(s, L"GB2312") != nullptr || wcsstr(s, L"gb2312") != nullptr;
}

static BOOLEAN contains_substr_ci(PCWSTR hay, PCWSTR needle)
{
    ULONG n = (ULONG)wcslen(needle);
    if (!n)
        return FALSE;
    for (const WCHAR *p = hay; *p; p++)
        if (!_wcsnicmp(p, needle, n))
            return TRUE;
    return FALSE;
}

/* the best face of a family for the weight and slant asked for, null when the family has none. without a name, the
 * best of the faces the process added for itself. */
static LONG abs_of(LONG v)
{
    return v < 0 ? -v : v;
}

typedef struct RASTER_FIT {
    LONG Penalty;
    LONG Kx, Ky;
    BOOLEAN SimBold;
} RASTER_FIT;

/* the cell for a positive height, the character for a negative one, and 16 for none. */
static LONG raster_wish(const LOGFONTW *lf)
{
    return lf->lfHeight < 0 ? -lf->lfHeight : lf->lfHeight ? lf->lfHeight : 16;
}

static LONG raster_height(const FONT_FACE *f, const LOGFONTW *lf)
{
    return lf->lfHeight < 0 ? f->Fnt.PixHeight - f->Fnt.InternalLeading : f->Fnt.PixHeight;
}

/* the System of vgasys.fon, the face the mapper falls back to, which its height never rules out. */
static BOOLEAN raster_emergency(const FONT_FACE *f)
{
    ULONG n = (ULONG)wcslen(f->File->Path);
    return n >= 10 && !_wcsicmp(f->File->Path + n - 10, L"vgasys.fon");
}

static BOOLEAN raster_fit(const FONT_FACE *f, const LOGFONTW *lf, RASTER_FIT *fit)
{
    const FNT_INFO *fnt = &f->Fnt;
    LONG penalty = 0;
    BOOLEAN variable = (fnt->PitchAndFamily & 1) != 0;
    UCHAR pitch = lf->lfPitchAndFamily & 3;
    if (pitch == FIXED_PITCH && variable)
        penalty += 15000;
    else if (pitch == VARIABLE_PITCH && !variable)
        penalty += 350;
    else if (pitch == DEFAULT_PITCH && !variable)
        penalty += 1;
    /* a family not asked for is taken for swiss, against the family of the face. */
    UCHAR face_family = fnt->PitchAndFamily & 0x70, family = lf->lfPitchAndFamily & 0x70;
    if (!family)
        family = lf->lfCharSet == SYMBOL_CHARSET ? face_family : face_family ? FF_SWISS : 0;
    if (family != face_family)
        penalty += !face_family ? 8000 : 9000 + ((family > FF_MODERN) != (face_family > FF_MODERN) ? 50 : 0);
    /* a charset asked for rules out a face of another, the default one costs a little against ansi. */
    if (lf->lfCharSet != DEFAULT_CHARSET && lf->lfCharSet != fnt->CharSet)
        return FALSE;
    if (lf->lfCharSet == DEFAULT_CHARSET && fnt->CharSet != ANSI_CHARSET)
        penalty += 2;
    LONG wish = raster_wish(lf), height = raster_height(f, lf), ky = 1, cost = 0;
    if (height > 0 && height < wish && wish > 7 * height / 4) {
        ky = W32Min((wish + height / 4) / height, 8);
        if (ky > 1) {
            if (ky + 2 >= height)
                return FALSE;
            height *= ky;
            cost = (20 * ky) | (5 * (ky - 1));
        }
    }
    cost += height > wish ? 150 * (height - wish + 4) : 150 * (wish - height);
    penalty += cost;
    if (cost >= 10000 && !raster_emergency(f))
        return FALSE;
    if (lf->lfItalic)
        penalty += f->Italic ? 0 : 1;
    else if (f->Italic)
        penalty += 4;
    LONG weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL, d = f->Weight - weight;
    fit->SimBold = FALSE;
    if (d < 0) {
        d = -d;
        if (d > 150 && f->Weight<FW_BOLD) {
            fit->SimBold = TRUE;
            d -= 120;
        }
    }
    penalty += (73 * d) >> 8;
    /* the width asked for, or else the aspect of the face against the square pixels of the display. */
    LONG kx = 1, avg = fnt->AvgWidth;
    if (lf->lfWidth) {
        LONG want = lf->lfWidth < 0 ? -lf->lfWidth : lf->lfWidth, extra = 0;
        if (avg && want > avg)
            kx = W32Min((want - (avg + 1) / 2) / avg + 1, 5);
        if (kx > 1)
            extra = (kx - 1) | (20 * kx);
        penalty += 50 * abs_of(want - avg * kx) + extra;
    } else if (fnt->VertRes) {
        LONG aspect = 100 * fnt->HorizRes / fnt->VertRes, extra = 0;
        BOOLEAN square = fnt->HorizRes == fnt->VertRes;
        if (square && ky > 1) {
            kx = W32Min(ky, 5);
            extra = 20 * kx;
        } else if (!square && 100 > (3 * (aspect / ky)) >> 1) {
            if (!(aspect / ky))
                return FALSE;
            kx = W32Min(100 / (aspect / ky), 5);
            extra = 20 * kx;
        }
        if (!square || kx != ky)
            extra += 30 * abs_of(100 - kx * aspect / ky);
        penalty += extra;
    }
    if (kx > 1 || ky > 1) {
        penalty += 50;
        if (kx > ky)
            penalty += 4 * (ky == 1 ? 100 * kx : (100 * kx + ky / 2) / ky);
        else if (kx < ky)
            penalty += 4 * (kx == 1 ? 100 * ky : (100 * ky + kx / 2) / kx);
    }
    fit->Penalty = penalty;
    fit->Kx = kx;
    fit->Ky = ky;
    return TRUE;
}

static FONT_FACE *raster_best(PCWSTR family,const LOGFONTW *lf)
{
    FONT_FACE *best=nullptr;LONG score=0;
    for(ULONG i=0;i<g_face_count;i++) {
        FONT_FACE *f=face_at(i);RASTER_FIT fit;
        if(f->Raster && FontFaceVisible(f) && !_wcsicmp(f->Family,family) && raster_fit(f,lf,&fit) &&
           (!best || fit.Penalty<score)) {best=f;score=fit.Penalty;}
    }
    return best;
}

/*
 * the FontMapper key of windows: when the face asked for is not there, bGetFaceName takes the bitmap face of the
 * kind of font asked for when it has the very size, else the TrueType one. the value is the ansi charset, 0x8000 for
 * a fixed pitch, 0x4000 for roman, 0x1000 for the first bitmap face and 0x800 for the second.
 */
static const struct {
    USHORT Key;
    PCWSTR Face;
} g_font_mapper[] = {
    {0x0000, L"Arial"},         {0x8800, L"Courier"},     {0x8000, L"Courier New"}, {0x9000, L"Fixedsys"},
    {0x8080, L"MS Gothic"},     {0x0080, L"MS PGothic"},  {0x1000, L"MS Sans Serif"}, {0x5000, L"MS Serif"},
    {0x8086, L"NSimSun"},       {0x0086, L"SimSun"},      {0x0800, L"Small Fonts"}, {0x4002, L"Symbol"},
    {0x4000, L"Times New Roman"}, {0x0002, L"Wingdings"},
};

static PCWSTR mapper_face(USHORT key)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_font_mapper); i++)
        if (g_font_mapper[i].Key == key)
            return g_font_mapper[i].Face;
    return nullptr;
}

/* MAPPER::bFindBitmapFont: a size of the family of just the height asked for, and of the width when one is asked. */
static BOOLEAN bitmap_exact(PCWSTR family, const LOGFONTW *lf)
{
    LONG wish = raster_wish(lf);
    for (ULONG i = 0; i < g_face_count; i++) {
        FONT_FACE *f = face_at(i);
        if (!f->Raster || !FontFaceVisible(f) || _wcsicmp(f->Family, family))
            continue;
        LONG height = raster_height(f, lf);
        if ((height == wish || (wish == 2 && height == 3)) && (!lf->lfWidth || lf->lfWidth == f->Fnt.AvgWidth))
            return TRUE;
    }
    return FALSE;
}

static FONT_FACE *match_family(PCWSTR name, LONG weight, BOOLEAN italic);

static FONT_FACE *mapper_default(const LOGFONTW *lf)
{
    UCHAR charset = lf->lfCharSet == DEFAULT_CHARSET ? ANSI_CHARSET : lf->lfCharSet;
    UCHAR pitch = lf->lfPitchAndFamily & 3, family = lf->lfPitchAndFamily & 0x70;
    USHORT key = charset;
    if (pitch == FIXED_PITCH || (pitch == DEFAULT_PITCH && family == FF_MODERN))
        key |= 0x8000;
    if (family == FF_ROMAN)
        key |= 0x4000;
    if (charset == ANSI_CHARSET && lf->lfEscapement % 900 == 0 && lf->lfWeight != FW_NORMAL && lf->lfWeight != FW_BOLD) {
        static const USHORT bitmaps[] = {0x1000, 0x800};
        for (ULONG i = 0; i < RTL_NUMBER_OF(bitmaps); i++) {
            PCWSTR face = mapper_face(key | bitmaps[i]);
            FONT_FACE *f = face && bitmap_exact(face, lf) ? raster_best(face, lf) : nullptr;
            if (f)
                return f;
        }
    }
    PCWSTR face = mapper_face(key);
    FONT_FACE *f = face ? match_family(face, lf->lfWeight ? lf->lfWeight : FW_NORMAL, lf->lfItalic != 0) : nullptr;
    return f && f->Raster ? raster_best(face, lf) : f;
}


static FONT_FACE *match_family(PCWSTR name, LONG weight, BOOLEAN italic)
{
    FONT_FACE *best = nullptr;
    LONG best_score = 0x7fffffff;
    /* Exact/localized family and full names precede typographic aliases. */
    for (int typographic = 0; typographic < 2 && !best; typographic++) {
        for (ULONG i = 0; i < g_face_count; i++) {
            FONT_FACE *f = face_at(i);
            if (!FontFaceVisible(f)) continue;
            if (!name) {
                if (!f->File->OwnerPid || f->File->Hidden || f->Symbol) continue;
            } else if (typographic ?
                       _wcsicmp(f->TypoFamily,name) && (!f->AltTypoFamily[0] || _wcsicmp(f->AltTypoFamily,name)) :
                       _wcsicmp(f->Family,name) && _wcsicmp(f->FullName,name) &&
                       !(f->Instance && (!_wcsicmp(f->TypoFamily,name) ||
                         (f->AltTypoFamily[0] && !_wcsicmp(f->AltTypoFamily,name)))) &&
                       (!f->AltFamily[0] || _wcsicmp(f->AltFamily,name)) &&
                       (!f->AltFullName[0] || _wcsicmp(f->AltFullName,name))) continue;
            LONG score=f->Weight-weight;
            if (score<0) {score=-score;if(score>150 && f->Weight<FW_BOLD) score-=120;}
            if (!!f->Italic != italic) score+=1000;
            BOOLEAN first = score == best_score && best &&
                (f->Instance && best->Instance && f->File==best->File ? f->Instance<best->Instance :
                 _wcsicmp(f->FullName,best->FullName)<0);
            if (score<best_score || first) {
                best_score=score;best=f;
            }
        }
        if (!name) break;
    }
    return best;
}

/*
 * a face that is not installed is stood in for by the generic family the request names, then by a face the process
 * added for itself, then by whatever is installed. the face is never given the name asked.
 */
FONT_FACE *FontMatchFace(const LOGFONTW *lf)
{
    wait_scanned();
    LONG weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL;
    BOOLEAN italic = lf->lfItalic != 0;
    PCWSTR raw = lf->lfFaceName[0] == L'@' ? lf->lfFaceName + 1 : lf->lfFaceName;
    PCWSTR chosen = raw;
    /* Installed bitmap families take precedence over their outline stand-ins. */
    if (raw[0] && !_wcsicmp(raw,L"System") && (lf->lfPitchAndFamily & 3) == FIXED_PITCH &&
        match_family(L"Fixedsys",weight,italic)) chosen=L"Fixedsys";
    FONT_FACE *best = chosen[0] ? match_family(chosen,weight,italic) : nullptr;
    BOOLEAN substituted = FALSE;
    if (!best && chosen[0]) {
        PCWSTR fallback=substitute(chosen);
        substituted=fallback!=chosen;
        best=match_family(fallback,weight,italic);
    }
    if (!best && raw[0]) {
        WCHAR reg_sub[LF_FACESIZE];
        if (lookup_reg_substitute(raw, reg_sub)) {
            best = match_family(substitute(reg_sub), weight, italic);
            substituted = TRUE;
        }
    }
    if (best && best->Symbol && lf->lfCharSet != DEFAULT_CHARSET && lf->lfCharSet != SYMBOL_CHARSET &&
        _wcsicmp(best->Family,L"Symbol")) best=nullptr;
    if (lf->lfCharSet == SYMBOL_CHARSET && (!best || !best->Symbol) && !substituted) {
        FONT_FACE *symbol=match_family((lf->lfPitchAndFamily & 0xf0)==FF_ROMAN ? L"Symbol" : L"Wingdings",weight,italic);
        if (symbol && symbol->Symbol) best=symbol;
    }
    if(best && best->Raster) best=raster_best(best->Family,lf);
    if (!best && has_cjk_hint(raw, lf->lfCharSet)) {
        if (contains_substr_ci(raw, L"仿") || contains_substr_ci(raw, L"FangSong")) {
            best = match_family(L"FangSong", weight, italic);
            if (!best)
                best = match_family(L"HYSWLongFangSong", weight, italic);
        } else if (contains_substr_ci(raw, L"楷") || contains_substr_ci(raw, L"Kai")) {
            best = match_family(L"KaiTi", weight, italic);
        } else if (contains_substr_ci(raw, L"黑") || contains_substr_ci(raw, L"Hei")) {
            best = match_family(L"SimHei", weight, italic);
            if (!best)
                best = match_family(L"Microsoft YaHei", weight, italic);
        }
        static const PCWSTR cjk_fallbacks[] = {L"SimSun", L"FangSong", L"Microsoft YaHei", L"Microsoft YaHei UI"};
        for (ULONG i = 0; !best && i < RTL_NUMBER_OF(cjk_fallbacks); i++)
            best = match_family(cjk_fallbacks[i], weight, italic);
    }
    if (!best) best = mapper_default(lf);
    if (!best) {
        PCWSTR generic = (lf->lfPitchAndFamily & 3) == FIXED_PITCH || (lf->lfPitchAndFamily & 0xF0) == FF_MODERN
                             ? L"Consolas"
                             : (lf->lfPitchAndFamily & 0xF0) == FF_ROMAN ? L"Times New Roman" : L"Segoe UI";
        best = match_family(generic, weight, italic);
    }
    if (!best)
        best = match_family(nullptr, weight, italic);
    for (ULONG i = 0; !best && i < g_face_count; i++)
        if (FontFaceVisible(face_at(i)))
            best = face_at(i);
    return best;
}

BOOLEAN FontLoadFace(FONT_FACE *f)
{
    if (f->Loaded)
        return TRUE;
    if (!load_file(f->File))
        return FALSE;
    if(f->Raster) { f->Loaded=f->File->Size >= (SIZE_T)f->DirOffset+f->Fnt.Size;return f->Loaded; }
    if (!mime_ttf_open(&f->Ttf, f->File->Data, f->File->Size, f->FaceIndex))
        return FALSE;
    if (f->Instance && !mime_ttf_set_instance(&f->Ttf, &FontAllocator, f->Instance - 1u))
        return FALSE;
    mime_ttf_metrics(&f->Ttf, &f->Metrics);
    f->Loaded = TRUE;
    return TRUE;
}

static LONG round_f(float v)
{
    return (LONG)(v >= 0 ? v + 0.5f : v - 0.5f);
}

/* a 16.16 product rounded to the nearest, a half away from zero. */
LONG FontFixMul(LONG a, LONG b)
{
    int64_t p = (int64_t)a * b;
    return p < 0 ? -(LONG)((-p + 0x8000) >> 16) : (LONG)((p + 0x8000) >> 16);
}

static void compute_metrics(FONT_INSTANCE *fi, const LOGFONTW *lf)
{
    FONT_FACE *face = fi->Face;
    const MimeTtfMetrics *m = &face->Metrics;
    TEXTMETRICW *tm = &fi->Metrics;
    memset(tm, 0, sizeof(*tm));
    LONG ascent = round_f((float)m->win_ascent * fi->ScaleY);
    LONG descent = round_f((float)m->win_descent * fi->ScaleY);
    /* fonts with a VDMX table say the ascent and descent they need at the size. */
    int y_max, y_min;
    if (fi->CellAscent >= 0) { ascent=fi->CellAscent;descent=fi->CellDescent; }
    else if (fi->ScaleX == fi->ScaleY && mime_ttf_vdmx(&face->Ttf, 1, 1, fi->EmPixels, &y_max, &y_min) && y_max >= 0 &&
        y_min <= 0) {
        ascent = y_max;
        descent = -y_min;
    }
    tm->tmAscent = ascent;
    tm->tmDescent = descent;
    tm->tmHeight = ascent + descent;
    tm->tmInternalLeading = tm->tmHeight - (fi->CellScale ? FontFixMul(fi->CellScale,m->units_per_em) : fi->EmPixels);
    if (tm->tmInternalLeading < 0)
        tm->tmInternalLeading = 0;
    LONG gap = m->line_gap + m->ascender - m->descender - (m->win_ascent + m->win_descent);
    tm->tmExternalLeading = gap > 0 ? round_f((float)gap * fi->ScaleY) : 0;
    tm->tmAveCharWidth = round_f((float)m->avg_char_width * fi->ScaleX);
    tm->tmMaxCharWidth = round_f((float)(m->x_max-m->x_min) * fi->ScaleX);
    if (fi->ScaleX == fi->ScaleY) {
        tm->tmAveCharWidth=FontFixMul(fi->Scale16,m->avg_char_width);
        tm->tmMaxCharWidth=FontFixMul(fi->Scale16,m->x_max-m->x_min);
    }
    if (fi->SimBold) { tm->tmAveCharWidth++;tm->tmMaxCharWidth++; }
    tm->tmWeight = fi->SimBold ? FW_BOLD : face->Weight;
    tm->tmOverhang = 0;
    tm->tmDigitizedAspectX = 96;
    tm->tmDigitizedAspectY = 96;
    tm->tmFirstChar = 0x1E;
    tm->tmLastChar = 0xFFFC;
    tm->tmDefaultChar = 0x1F;
    tm->tmBreakChar = 0x20;
    tm->tmItalic = fi->Italic || face->Italic ? 255 : 0;
    tm->tmUnderlined = fi->Underline ? 255 : 0;
    tm->tmStruckOut = fi->StrikeOut ? 255 : 0;
    /* TMPF_FIXED_PITCH is inverted: it is set for variable pitch fonts. */
    tm->tmPitchAndFamily = (face->Fixed ? 0 : TMPF_FIXED_PITCH) | TMPF_VECTOR |
                           (face->Postscript ? TMPF_DEVICE : TMPF_TRUETYPE) | face->PitchFamily;
    tm->tmCharSet = face->Symbol ? SYMBOL_CHARSET : ANSI_CHARSET;
    if (face->Symbol) {
        tm->tmFirstChar = 0x20;
        tm->tmLastChar = 0xFF;
        tm->tmDefaultChar = 0x1F;
    }
    fi->UnderlinePos = -FontFixMul(fi->Scale16,m->underline_position);
    fi->UnderlineSize = W32Max(1, FontFixMul(fi->Scale16,m->underline_thickness));
    fi->StrikeoutPos = FontFixMul(fi->Scale16,m->strikeout_position);
}

/* how text of a logical font is smoothed: the quality asks for it, or the settings of the system decide. */
static void raster_metrics(FONT_INSTANCE *fi)
{
    const FNT_INFO *fnt = &fi->Face->Fnt;
    LONG kx = (LONG)fi->ScaleX, ky = (LONG)fi->ScaleY, bold = fi->SimBold ? 1 : 0;
    TEXTMETRICW *tm = &fi->Metrics;
    memset(tm, 0, sizeof(*tm));
    tm->tmHeight = fnt->PixHeight * ky;
    tm->tmAscent = fnt->Ascent * ky;
    tm->tmDescent = tm->tmHeight - tm->tmAscent;
    tm->tmInternalLeading = fnt->InternalLeading * ky;
    tm->tmExternalLeading = fnt->ExternalLeading * ky;
    /* a bold face leaning is a pixel wider on average as well, as System is on windows 11. */
    LONG lean_bold = fi->SimItalic && fi->Face->Weight >= FW_SEMIBOLD ? 1 : 0;
    /* measured on windows 11: the pixel a bold or a leaning bold face adds is stretched with the face. */
    tm->tmAveCharWidth = (fnt->AvgWidth + bold + lean_bold) * kx;
    tm->tmMaxCharWidth = (fnt->MaxWidth + bold + lean_bold) * kx;
    tm->tmWeight = fi->SimBold ? FW_BOLD : fi->Face->Weight;
    tm->tmOverhang = bold + (fi->SimItalic ? (tm->tmHeight - 1) / 2 : 0);
    tm->tmDigitizedAspectX = fnt->HorizRes;
    tm->tmDigitizedAspectY = fnt->VertRes;
    tm->tmFirstChar = FntToUnicode(1252,fnt->FirstChar);
    tm->tmLastChar = FntToUnicode(1252,fnt->LastChar);
    tm->tmDefaultChar = FntToUnicode(1252,fnt->FirstChar+fnt->DefaultChar);
    tm->tmBreakChar = FntToUnicode(1252,fnt->FirstChar+fnt->BreakChar);
    tm->tmItalic = fi->Italic ? 255 : 0;
    tm->tmUnderlined = fi->Underline ? 255 : 0;
    tm->tmStruckOut = fi->StrikeOut ? 255 : 0;
    tm->tmPitchAndFamily = fnt->PitchAndFamily;
    tm->tmCharSet = fnt->CharSet;
    fi->UnderlinePos = ky;
    fi->UnderlineSize = ky;
    fi->StrikeoutPos = tm->tmAscent / 3;
}

static FONT_INSTANCE *realize_raster(FONT_FACE *face, const LOGFONTW *lf)
{
    RASTER_FIT fit = {.Kx = 1, .Ky = 1};
    if (!raster_fit(face, lf, &fit))
        fit.Kx = fit.Ky = 1;
    LONG kx = fit.Kx, ky = fit.Ky;
    LONG weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL;
    LONG em = face->Fnt.PixHeight * ky;
    for (PLIST_ENTRY e = g_instances.Flink; e != &g_instances; e = e->Flink) {
        FONT_INSTANCE *fi = CONTAINING_RECORD(e, FONT_INSTANCE, Links);
        if (fi->Face == face && fi->EmPixels == em && fi->ScaleX == (float)kx && fi->Weight == weight &&
            fi->Italic == !!lf->lfItalic && fi->Underline == !!lf->lfUnderline && fi->StrikeOut == !!lf->lfStrikeOut)
            return fi;
    }
    FONT_INSTANCE *fi = W32Alloc(sizeof(FONT_INSTANCE));
    if (!fi)
        return nullptr;
    fi->Face = face;
    fi->EmPixels = em;
    fi->GlyphPixels = em;
    fi->Smooth = FONT_SMOOTH_ALIASED;
    fi->Width = lf->lfWidth;
    fi->Weight = weight;
    fi->Italic = lf->lfItalic != 0;
    fi->Underline = lf->lfUnderline != 0;
    fi->StrikeOut = lf->lfStrikeOut != 0;
    fi->SimBold = fit.SimBold;
    fi->SimItalic = lf->lfItalic && !face->Italic;
    fi->ScaleX = (float)kx;
    fi->ScaleY = (float)ky;
    raster_metrics(fi);
    InsertTailList(&g_instances, &fi->Links);
    return fi;
}

static UCHAR smooth_of(const LOGFONTW *lf)
{
    switch (lf->lfQuality) {
    case NONANTIALIASED_QUALITY:
        return FONT_SMOOTH_ALIASED;
    case ANTIALIASED_QUALITY:
        return FONT_SMOOTH_GRAY;
    case CLEARTYPE_QUALITY:
        return FONT_SMOOTH_CLEARTYPE;
    case CLEARTYPE_NATURAL_QUALITY:
        return FONT_SMOOTH_NATURAL;
    }
    UINT type, contrast, orientation;
    if (!MetricsFontSmoothing(&type, &contrast, &orientation))
        return FONT_SMOOTH_ALIASED;
    return type == 2 ? FONT_SMOOTH_CLEARTYPE : FONT_SMOOTH_GRAY;
}

typedef struct CELL_FIT {
    LONG Em;
    LONG Scale;
    LONG Ascent, Descent;
} CELL_FIT;

/*
 * the size for a cell height, as vQuantizeXform of the truetype driver of windows finds it. the scale is the height
 * over the ascent and descent, in 16.16. a font with a VDMX table gets a whole size: the first of the table whose cell
 * is that tall, else the size of the scale moved until its cell, of the table or scaled, is the tallest that fits. a
 * cell the table does not have keeps the ascent and descent of the scale. a font with no table keeps the scale for its
 * metrics and has its glyphs at the nearest size. a scale under two pixels to the em is no cell height: measured on
 * windows 11, the font is then the one of a character height of 2.
 */
static BOOLEAN fit_cell(const FONT_FACE *face, LONG height, CELL_FIT *fit)
{
    const MimeTtfMetrics *m = &face->Metrics;
    LONG units = m->win_ascent + m->win_descent;
    if (units <= 0 || !m->units_per_em)
        return FALSE;
    LONG scale = round_f((float)height / (float)units * 65536.0f);
    LONG em = FontFixMul(scale, m->units_per_em);
    if (em < 2)
        return FALSE;
    fit->Ascent = FontFixMul(scale, m->win_ascent);
    fit->Descent = FontFixMul(scale, m->win_descent);
    if (!face->Ttf.vdmx.size) {
        fit->Scale = scale;
        fit->Em = em;
        return TRUE;
    }
    LONG cell = FontFixMul(scale, units);
    int ppem, y_max, y_min;
    if (mime_ttf_vdmx_cell(&face->Ttf, 1, 1, (int)cell, &ppem, &y_max, &y_min)) {
        fit->Em = ppem;
        fit->Ascent = fit->Descent = -1;
        return TRUE;
    }
    BOOLEAN up = FALSE, down = FALSE, listed = FALSE, before = FALSE;
    for (ULONG i = 0; i < 256; i++) {
        listed = em >= 1 && em <= 254 && mime_ttf_vdmx(&face->Ttf, 1, 1, (int)em, &y_max, &y_min);
        LONG tall = listed ? y_max - y_min : W32MulDiv(em, units, m->units_per_em);
        if (tall == cell || (tall < cell && down))
            break;
        if (tall > cell && up) {
            em--;
            listed = before;
            break;
        }
        if (tall < cell) {
            em++;
            up = TRUE;
        } else {
            em--;
            down = TRUE;
        }
        before = listed;
    }
    fit->Em = em;
    if (listed)
        fit->Ascent = fit->Descent = -1;
    return TRUE;
}

/* bGetNtoW_Win31 of win32kfull keeps MS Shell Dlg at the heights of the raster MS Sans Serif it once was. */
static LONG shell_dlg_height(const LOGFONTW *lf, LONG height)
{
    if (_wcsicmp(lf->lfFaceName, L"MS Shell Dlg"))
        return height;
    if (height >= 12 && height <= 15)
        return 14;
    if (height >= 16 && height <= 19)
        return 16;
    if (height >= -12 && height <= -9)
        return -11;
    if (height >= -15 && height <= -13)
        return -13;
    return height;
}

static FONT_INSTANCE *realize_face(FONT_FACE *face, const LOGFONTW *lf, UINT dpi)
{
    if (!face || !FontLoadFace(face))
        return nullptr;
    if(face->Raster) return realize_raster(face,lf);
    const MimeTtfMetrics *m = &face->Metrics;
    CELL_FIT fit = {.Ascent = -1, .Descent = -1};
    /* no height is the character height of 12 points. */
    LONG height = shell_dlg_height(lf, lf->lfHeight ? lf->lfHeight : -(16 * (LONG)dpi / 96));
    LONG em = 2;
    if (height < 0)
        em = W32Max(2, -height);
    else if (fit_cell(face, height, &fit))
        em = fit.Em;
    else
        fit = (CELL_FIT){.Ascent = -1, .Descent = -1};
    if (em < 1)
        em = 1;
    if (em > 2048)
        em = 2048;
    LONG weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL;
    /* Keep the existing explicit light-face selection at FW_NORMAL. Applications use
     * this to draw named variation instances and their static reference faces. */
    BOOLEAN sim_bold = weight > FW_NORMAL && weight - face->Weight > 150 && face->Weight < FW_BOLD;
    BOOLEAN sim_italic = lf->lfItalic && !face->Italic;
    UCHAR smooth = smooth_of(lf);
    /*
     * the gasp table of the font can turn the smoothing off, measured on windows with smooth.c of scratch/steam:
     * gray text is black and white at the sizes without the gray flag, and ClearType only for a font that asks
     * for no smoothing at any size, which is marlett.
     */
    if (smooth == FONT_SMOOTH_GRAY) {
        unsigned gasp = mime_ttf_gasp(&face->Ttf, (int)em);
        if (gasp != 0xffff ? !(gasp & 2) : em >= 9 && em <= 17)
            smooth = FONT_SMOOTH_ALIASED;
    } else if (smooth != FONT_SMOOTH_ALIASED && !mime_ttf_gasp_any(&face->Ttf, 2 | 4 | 8)) {
        smooth = FONT_SMOOTH_ALIASED;
    }
    for (PLIST_ENTRY e = g_instances.Flink; e != &g_instances; e = e->Flink) {
        FONT_INSTANCE *fi = CONTAINING_RECORD(e, FONT_INSTANCE, Links);
        if (fi->Face == face && fi->EmPixels == em && fi->Smooth == smooth && fi->Width == lf->lfWidth &&
            fi->Weight == weight && fi->CellScale == fit.Scale && fi->CellAscent == fit.Ascent && fi->CellDescent == fit.Descent &&
            fi->Italic == !!lf->lfItalic && fi->Underline == !!lf->lfUnderline && fi->StrikeOut == !!lf->lfStrikeOut)
            return fi;
    }
    FONT_INSTANCE *fi = W32Alloc(sizeof(FONT_INSTANCE));
    if (!fi)
        return nullptr;
    fi->Face = face;
    fi->EmPixels = em;
    fi->GlyphPixels = em;
    fi->Smooth = smooth;
    fi->Width = lf->lfWidth;
    fi->Weight = weight;
    fi->Italic = lf->lfItalic != 0;
    fi->Underline = lf->lfUnderline != 0;
    fi->StrikeOut = lf->lfStrikeOut != 0;
    fi->SimBold = sim_bold;
    fi->GlyphPixels = sim_bold ? FontBoldSize(em,&fi->BoldX,&fi->BoldY) : em;
    fi->SimItalic = sim_italic;
    fi->ScaleY = (float)em / (float)m->units_per_em;
    fi->ScaleX = fi->ScaleY;
    fi->CellScale = fit.Scale;
    fi->Scale16 = fit.Scale ? fit.Scale : (LONG)((((int64_t)em << 16) + m->units_per_em/2) / W32Max(1,(LONG)m->units_per_em));
    fi->CellAscent = fit.Ascent;fi->CellDescent = fit.Descent;
    if (lf->lfWidth > 0 && m->avg_char_width > 0)
        fi->ScaleX = (float)lf->lfWidth / (float)m->avg_char_width;
    compute_metrics(fi, lf);
    InsertTailList(&g_instances, &fi->Links);
    return fi;
}

FONT_INSTANCE *FontRealize(const LOGFONTW *lf, UINT dpi)
{
    /* Common UI faces are requested for every measurement. Keep complete requests,
     * invalidated by the installed/private-font generation and smoothing policy.
     * Substituted names deliberately remain uncached: registry aliases can change. */
    typedef struct REALIZED {LOGFONTW Font;UINT Dpi;ULONG Generation;HANDLE Pid;UCHAR Smooth;FONT_INSTANCE *Instance;} REALIZED;
    static REALIZED cache[32];static ULONG next;
    HANDLE pid=PsGetCurrentProcessId();UCHAR smooth=smooth_of(lf);
    for(ULONG i=0;i<RTL_NUMBER_OF(cache);i++){
        REALIZED*c=&cache[i];
        if(c->Instance&&FontFaceVisible(c->Instance->Face)&&c->Pid==pid&&c->Dpi==dpi&&c->Generation==g_font_generation&&c->Smooth==smooth&&
           !memcmp(&c->Font,lf,sizeof(*lf)))return c->Instance;
    }
    FONT_FACE*face=FontMatchFace(lf);FONT_INSTANCE*fi=realize_face(face,lf,dpi);
    PCWSTR name=lf->lfFaceName[0]=='@'?lf->lfFaceName+1:lf->lfFaceName;
    if(fi&&name[0]&&(!_wcsicmp(name,face->Family)||!_wcsicmp(name,face->FullName)))
        cache[next++%RTL_NUMBER_OF(cache)]=(REALIZED){*lf,dpi,g_font_generation,pid,smooth,fi};
    return fi;
}

/*
 * font linking, the SystemLink key of windows: a character the face lacks is drawn by the first font of its script
 * that has it, at the same size. the han characters go to the japanese fonts first, as on an english windows.
 */
static const WCHAR *const g_link_families[FONT_LINKS] = {
    L"Tahoma", L"Leelawadee UI", L"Microsoft Sans Serif", L"Malgun Gothic", L"Gulim", L"Batang", L"Yu Gothic UI",
    L"Meiryo UI", L"MS UI Gothic", L"Microsoft JhengHei UI", L"Microsoft YaHei UI", L"SimSun", L"PMingLiU", L"Segoe UI",
    L"Segoe UI Symbol", L"Arial", L"Nirmala UI", L"Ebrima", L"Gadugi", L"Myanmar Text", L"Sylfaen", L"Segoe UI Historic",
    L"Segoe UI Emoji", L"Cambria Math",
};
static const UCHAR g_link_thai[] = {0, 1, 2};
static const UCHAR g_link_hangul[] = {3, 4, 5};
static const UCHAR g_link_han[] = {6, 7, 8, 9, 10, 3, 11, 12, 4, 5};
static const UCHAR g_link_general[] = {13, 0, 14, 15, 2, 16, 17, 18, 1, 19, 20, 21, 22, 23,
                                       6, 7, 8, 9, 10, 3, 11, 12, 4, 5};

static BOOLEAN is_han(ULONG c)
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) ||
           (c >= 0x20000 && c <= 0x3FFFF);
}

static BOOLEAN is_hangul(ULONG c)
{
    return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xA960 && c <= 0xA97F) ||
           (c >= 0xAC00 && c <= 0xD7FF);
}

static const UCHAR g_link_quality[] = {
    [FONT_SMOOTH_ALIASED] = NONANTIALIASED_QUALITY,
    [FONT_SMOOTH_GRAY] = ANTIALIASED_QUALITY,
    [FONT_SMOOTH_CLEARTYPE] = CLEARTYPE_QUALITY,
    [FONT_SMOOTH_NATURAL] = CLEARTYPE_NATURAL_QUALITY,
};

static FONT_FACE *link_face(FONT_INSTANCE *fi, ULONG slot)
{
    if (!fi->LinkFaceTried[slot]) {
        fi->LinkFaceTried[slot] = TRUE;
        FONT_FACE *face = match_family(g_link_families[slot], fi->Weight, fi->Italic);
        /* the instances are everyone's, so a font private to a process is no link. */
        if (face && face != fi->Face && !face->File->OwnerPid)
            fi->LinkFace[slot] = face;
    }
    return fi->LinkFace[slot];
}

/* OpenType OS/2 ulUnicodeRange bit for major single-bit script/PUA blocks, or -1 when uncategorized. */
static int unicode_range_bit(ULONG c)
{
    if (c >= 0xE000 && c <= 0xF8FF)
        return 57; /* Private Use Area (plane 0) */
    if (c >= 0xF0000 && c <= 0x10FFFF)
        return 90; /* Private Use Area (planes 15 & 16) */
    if (c >= 0x4E00 && c <= 0x9FFF)
        return 59; /* CJK Unified Ideographs */
    if (c >= 0xAC00 && c <= 0xD7AF)
        return 56; /* Hangul Syllables */
    if (c >= 0x0E00 && c <= 0x0E7F)
        return 24; /* Thai */
    return -1;
}

static BOOLEAN face_may_have_codepoint(const FONT_FACE *face, ULONG codepoint)
{
    int bit = unicode_range_bit(codepoint);
    if (bit < 0)
        return TRUE;
    const DWORD *usb = face->Signature.fsUsb;
    if (!(usb[0] | usb[1] | usb[2] | usb[3]))
        return TRUE;
    return (usb[bit >> 5] & (1u << (bit & 31))) != 0;
}

static FONT_INSTANCE *linked(FONT_INSTANCE *fi, ULONG slot)
{
    if (!fi->LinkedTried[slot]) {
        fi->LinkedTried[slot] = TRUE;
        FONT_FACE *face = link_face(fi, slot);
        if (face) {
            LOGFONTW lf = {};
            lf.lfHeight = -fi->EmPixels;
            lf.lfWeight = fi->Weight;
            lf.lfItalic = fi->Italic;
            lf.lfQuality = fi->Smooth < RTL_NUMBER_OF(g_link_quality) ? g_link_quality[fi->Smooth] : DEFAULT_QUALITY;
            fi->Linked[slot] = realize_face(face, &lf, 96);
        }
    }
    return fi->Linked[slot];
}

/* the glyph + 1 of a character with the linked font that has it from bit 17, 0 for none. */
static ULONG link_entry(FONT_INSTANCE *fi, ULONG codepoint)
{
    if(fi->Face->Raster) {
        const FNT_INFO *f=&fi->Face->Fnt;
        int b=codepoint<=0xffff ? FntFromUnicode(1252,(WCHAR)codepoint) : -1;
        if(b<f->FirstChar || b>f->LastChar) b=f->FirstChar+f->DefaultChar;
        return (ULONG)b+1;
    }

    if(fi->Face->Symbol && codepoint<=0xffff) {
        ULONG at=codepoint;int byte=FntFromUnicode(1252,(WCHAR)codepoint);
        if(codepoint>=0x80 && codepoint<=0x9f) at=0;
        else if(codepoint>0xff && byte>=0x80 && byte<=0x9f) at=0xf000u|(ULONG)byte;
        return (ULONG)(at ? mime_ttf_glyph_index(&fi->Face->Ttf,at):0)+1;
    }
    USHORT index = mime_ttf_glyph_index(&fi->Face->Ttf, codepoint);
    if (index || fi->Face->Symbol || codepoint < 0x20 || (codepoint >= 0xD800 && codepoint < 0xE000))
        return (ULONG)index + 1;
    const UCHAR *order = g_link_general;
    ULONG count = RTL_NUMBER_OF(g_link_general);
    if (codepoint >= 0x0E00 && codepoint <= 0x0E7F) {
        order = g_link_thai;
        count = RTL_NUMBER_OF(g_link_thai);
    } else if (is_hangul(codepoint)) {
        order = g_link_hangul;
        count = RTL_NUMBER_OF(g_link_hangul);
    } else if (is_han(codepoint)) {
        order = g_link_han;
        count = RTL_NUMBER_OF(g_link_han);
    }
    for (int pass = 0; pass < 2; pass++) {
        for (ULONG i = 0; i < count; i++) {
            FONT_FACE *cand = link_face(fi, order[i]);
            if (!cand || !face_may_have_codepoint(cand, codepoint))
                continue;
            FONT_INSTANCE *l = linked(fi, order[i]);
            USHORT found = l ? mime_ttf_glyph_index(&l->Face->Ttf, codepoint) : 0;
            if (found)
                return ((ULONG)(order[i] + 1) << 17) | ((ULONG)found + 1);
        }
        if (order == g_link_general)
            break;
        order = g_link_general;
        count = RTL_NUMBER_OF(g_link_general);
    }
    return 1;
}

static ULONG char_entry(FONT_INSTANCE *fi, ULONG codepoint)
{
    if (fi->Generation != g_font_generation) {
        fi->Generation = g_font_generation;
        for (ULONG i = 0; i < FONT_LINKS; i++) {
            if (!fi->LinkFace[i])
                fi->LinkFaceTried[i] = FALSE;
            if (!fi->Linked[i])
                fi->LinkedTried[i] = FALSE;
        }
        for (ULONG p = 0; p < 256; p++)
            for (ULONG c = 0; fi->CharPages[p] && c < 256; c++)
                if (fi->CharPages[p][c] == 1 || fi->CharPages[p][c] >> 17)
                    fi->CharPages[p][c] = 0;
    }
    if (codepoint > 0xFFFF)
        return link_entry(fi, codepoint);
    ULONG **page = &fi->CharPages[codepoint >> 8];
    if (!*page) {
        *page = W32Alloc(256 * sizeof(ULONG));
        if (!*page)
            return link_entry(fi, codepoint);
    }
    ULONG *entry = &(*page)[codepoint & 0xFF];
    if (!*entry)
        *entry = link_entry(fi, codepoint);
    return *entry;
}

USHORT FontLinkedGlyph(FONT_INSTANCE *fi, ULONG codepoint, FONT_INSTANCE **owner)
{
    ULONG entry = char_entry(fi, codepoint);
    ULONG slot = entry >> 17;
    *owner = slot && fi->Linked[slot - 1] ? fi->Linked[slot - 1] : fi;
    return (USHORT)((entry & 0x1FFFF) - 1);
}

/* the interpreter for the size of an instance, null when the size is drawn unhinted. */
MimeTtfHinter *FontHinter(FONT_INSTANCE *fi)
{
    if(fi->Face->Raster) return nullptr;
    if (!fi->HinterTried) {
        fi->HinterTried = TRUE;
        if (fi->ScaleX == fi->ScaleY && fi->GlyphPixels >= 1 && fi->GlyphPixels <= 1024 && mime_ttf_has_outlines(&fi->Face->Ttf))
            fi->Hinter = mime_ttf_hinter_new(&fi->Face->Ttf, &FontAllocator, fi->GlyphPixels, fi->GlyphPixels,
                                             MIME_TTF_HINT_GRAY | MIME_TTF_HINT_KEEP_CVT);
    }
    return fi->Hinter;
}

MimeTtfHinter *FontHinterAliased(FONT_INSTANCE *fi)
{
    if(fi->Face->Raster) return nullptr;
    if (!fi->HinterAliasedTried) {
        fi->HinterAliasedTried = TRUE;
        if (FontHinter(fi))
            fi->HinterAliased = mime_ttf_hinter_new(&fi->Face->Ttf, &FontAllocator, fi->GlyphPixels, fi->GlyphPixels, MIME_TTF_HINT_KEEP_CVT);
    }
    return fi->HinterAliased;
}

/*
 * ClearType smooths down as well, five rows to a pixel, where the gasp table of the font asks for symmetric smoothing.
 * a font without the table gets it from 21 pixels on, and one without instructions at any size.
 */
static BOOLEAN smooths_down(FONT_INSTANCE *fi)
{
    const MimeTtfFont *ttf = &fi->Face->Ttf;
    unsigned gasp = mime_ttf_gasp(ttf, fi->GlyphPixels);
    if (gasp != 0xffff)
        return (gasp & 8) != 0;
    return fi->GlyphPixels > 20 || ttf->fpgm.size + ttf->prep.size + ttf->cvt.size == 0;
}

/* the interpreter for ClearType text, null when the size is drawn unhinted. */
MimeTtfHinter *FontHinterClearType(FONT_INSTANCE *fi)
{
    if(fi->Face->Raster) return nullptr;
    if (!fi->HinterCtTried) {
        fi->HinterCtTried = TRUE;
        fi->CtVertical = smooths_down(fi);
        if (fi->ScaleX == fi->ScaleY && fi->GlyphPixels >= 1 && fi->GlyphPixels <= 1024 && mime_ttf_has_outlines(&fi->Face->Ttf)) {
            uint32_t flags = MIME_TTF_HINT_CLEARTYPE | MIME_TTF_HINT_KEEP_CVT | (fi->SimBold ? MIME_TTF_HINT_BOLD : 0);
            if (fi->Smooth != FONT_SMOOTH_NATURAL)
                flags |= MIME_TTF_HINT_COMPAT_WIDTHS;
            fi->HinterCt = mime_ttf_hinter_new(&fi->Face->Ttf, &FontAllocator, fi->GlyphPixels, fi->GlyphPixels, flags);
        }
    }
    return fi->HinterCt;
}

/*
 * the device advance of a glyph. the hdmx table wins when it has the size, then glyphs the LTSH table calls linear
 * are scaled and rounded once, and the rest take the width the instructions leave.
 */
static const UCHAR *raster_data(FONT_INSTANCE *fi)
{
    return fi->Face->File->Data + fi->Face->DirOffset;
}

/* a glyph index out of the range of a raster face draws its default character. */
static USHORT raster_index(const FONT_INSTANCE *fi, USHORT index)
{
    const FNT_INFO *fnt = &fi->Face->Fnt;
    return index < fnt->FirstChar || index > fnt->LastChar ? (USHORT)(fnt->FirstChar + fnt->DefaultChar) : index;
}

LONG FontGlyphAdvance(FONT_INSTANCE *fi, USHORT index)
{
    if(fi->Face->Raster) {
        ULONG width,bits;
        if(!FntGlyph(raster_data(fi),&fi->Face->Fnt,raster_index(fi,index),&width,&bits)) return 0;
        return ((LONG)width+(fi->SimBold?1:0))*(LONG)fi->ScaleX;
    }

    const MimeTtfFont *ttf = &fi->Face->Ttf;
    int advance, lsb;
    mime_ttf_glyph_hmetrics(ttf, index, &advance, &lsb);
    LONG linear=fi->ScaleX==fi->ScaleY ? FontFixMul(fi->Scale16,advance) : round_f((float)advance*fi->ScaleX);
    MimeTtfHinter *h;
    if(fi->GlyphPixels!=fi->EmPixels) {
        if(!fi->WidthHinterTried) {
            fi->WidthHinterTried=TRUE;
            ULONG flags=MIME_TTF_HINT_KEEP_CVT | (fi->Smooth==FONT_SMOOTH_GRAY ? MIME_TTF_HINT_GRAY :
                fi->Smooth==FONT_SMOOTH_NATURAL ? MIME_TTF_HINT_CLEARTYPE : 0);
            fi->WidthHinter=mime_ttf_hinter_new(ttf,&FontAllocator,fi->EmPixels,fi->EmPixels,flags);
        }
        h=fi->WidthHinter;
    } else h = fi->Smooth == FONT_SMOOTH_GRAY ? FontHinter(fi) : FontHinterAliased(fi);
    if (!h)
        return linear;
    if (fi->Smooth == FONT_SMOOTH_NATURAL) {
        int32_t natural;
        MimeTtfHinter *ct = fi->GlyphPixels!=fi->EmPixels ? h : FontHinterClearType(fi);
        return ct && mime_ttf_hint_advance(ct, index, &natural) ? (natural + 32) >> 6 : linear;
    }
    int device;
    if (mime_ttf_hdmx_advance(ttf, fi->EmPixels, index, &device))
        return device;
    unsigned linear_from = mime_ttf_ltsh_threshold(ttf, index);
    if (linear_from && (unsigned)fi->EmPixels >= linear_from)
        return (LONG)(((int64_t)advance * fi->EmPixels * 2 + ttf->units_per_em) / (2 * (int64_t)ttf->units_per_em));
    if (mime_ttf_linear_advances(ttf)) return linear;
    int32_t hinted;
    if (mime_ttf_hint_advance(h, index, &hinted))
        return (hinted + 32) >> 6;
    return linear;
}

/* A successful empty bitmap needs no levels. Allocation failures must remain retryable. */
static BOOLEAN render_clear_type(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    FONT_FACE *face = fi->Face;
    MimeTtfRenderParams params = {0};
    params.hinter = FontHinterClearType(fi);
    if (!params.hinter) {
        params.scale_x = fi->ScaleX * FontGlyphShrink(fi);
        params.scale_y = fi->ScaleY * FontGlyphShrink(fi);
    }
    params.oblique = fi->SimItalic ? 0.2f : 0.0f;
    FontBoldParams(fi,&params);
    MimeTtfScan scan = {0, 0, (int)fi->GlyphPixels, false, false};
    if (params.hinter)
        mime_ttf_hinter_scan(params.hinter, &scan.control, &scan.type);
    MimeTtfBitmap bm;
    if (!mime_ttf_cleartype_bitmap(&face->Ttf, &FontAllocator, index, &params, fi->CtVertical ? 5 : 1, &scan, &bm))
        return FALSE;
    LONG w = bm.x1 - bm.x0, h = bm.y1 - bm.y0;
    if (bm.data && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        SIZE_T bytes = (SIZE_T)w * (SIZE_T)h * 3;
        UCHAR *levels = W32Alloc(bytes);
        if (!levels) {
            mime_ttf_bitmap_free(&FontAllocator, &bm);
            return FALSE;
        }
        memcpy(levels, bm.data, bytes);
        g->Subpixel = levels;
        g->SubLeft = (SHORT)bm.x0;
        g->SubTop = (SHORT)bm.y0;
        g->SubWidth = (USHORT)w;
        g->SubHeight = (USHORT)h;
    }
    mime_ttf_bitmap_free(&FontAllocator, &bm);
    return TRUE;
}

/* text without smoothing: a sample is on or off. */
static BOOLEAN render_aliased(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    FONT_FACE *face = fi->Face;
    MimeTtfRenderParams params = {0};
    params.hinter = FontHinterAliased(fi);
    if (!params.hinter) {
        params.scale_x = fi->ScaleX * FontGlyphShrink(fi);
        params.scale_y = fi->ScaleY * FontGlyphShrink(fi);
    }
    params.oblique = fi->SimItalic ? 0.2f : 0.0f;
    MimeTtfScan scan = {0, 0, (int)fi->GlyphPixels, false, false};
    if (params.hinter)
        mime_ttf_hinter_scan(params.hinter, &scan.control, &scan.type);
    MimeTtfBitmap bm;
    if (!mime_ttf_scan_bitmap(&face->Ttf, &FontAllocator, index, &params, &scan, &bm))
        return FALSE;
    if (fi->SimBold && !mime_ttf_bitmap_embolden(&FontAllocator,&bm,fi->BoldX,fi->BoldY)) {
        mime_ttf_bitmap_free(&FontAllocator,&bm);return FALSE;
    }
    LONG w = bm.x1 - bm.x0, h = bm.y1 - bm.y0;
    if (!bm.data || w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        mime_ttf_bitmap_free(&FontAllocator, &bm);
        g->Width = g->Height = 0;
        return TRUE;
    }
    UCHAR *cov = W32Alloc((SIZE_T)w * (SIZE_T)h);
    if (!cov) {
        mime_ttf_bitmap_free(&FontAllocator, &bm);
        return FALSE;
    }
    for (LONG y = 0; y < h; y++)
        for (LONG x = 0; x < w; x++)
            cov[y * w + x] = bm.data[y * bm.stride + x] ? 255 : 0;
    g->Left = (SHORT)bm.x0;
    g->Top = (SHORT)bm.y0;
    g->Width = (USHORT)w;
    g->Height = (USHORT)h;
    g->Coverage = cov;
    mime_ttf_bitmap_free(&FontAllocator, &bm);
    return TRUE;
}

/* Publish coverage only after the entire bitmap has been rendered. */
static BOOLEAN render_coverage_pixels(GLYPH *g, const MimeTtfRenderParams *params)
{
    UCHAR *cov = W32Alloc((SIZE_T)g->Width * g->Height);
    if (!cov)
        return FALSE;
    if (!mime_ttf_render_glyph_ex(&g->Owner->Face->Ttf, &FontAllocator, g->Index, params, cov,
                                  g->Width, g->Height, g->Width)) {
        W32Free(cov);
        return FALSE;
    }
    g->Coverage = cov;
    g->CoverageReady = 1;
    return TRUE;
}

static BOOLEAN render_gray_coverage(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    FONT_FACE *face = fi->Face;
    MimeTtfRenderParams params = {fi->ScaleX * FontGlyphShrink(fi), fi->ScaleY * FontGlyphShrink(fi), 0, 0, fi->SimItalic ? 0.2f : 0.0f,
                                  fi->SimBold ? (float)W32Max(1, fi->EmPixels / 24) : 0.0f};
    FontBoldParams(fi,&params);
    params.hinter = FontHinter(fi);
    int x0, y0, x1, y1;
    if (!mime_ttf_glyph_box_ex(&face->Ttf, index, &params, &x0, &y0, &x1, &y1)) {
        if (!params.hinter)
            return FALSE;
        params.hinter = nullptr;
        if (!mime_ttf_glyph_box_ex(&face->Ttf, index, &params, &x0, &y0, &x1, &y1))
            return FALSE;
    }
    if (x1 <= x0 || y1 <= y0) {
        g->Width = g->Height = 0;
        g->CoverageReady = 1;
        return TRUE;
    }
    LONG w = x1 - x0, h = y1 - y0;
    if (w > 4096 || h > 4096)
        return FALSE;
    g->Left = (SHORT)x0;
    g->Top = (SHORT)y0;
    g->Width = (USHORT)w;
    g->Height = (USHORT)h;
    if (g->Subpixel)
        return TRUE;
    return render_coverage_pixels(g, &params);
}

static BOOLEAN render_gray(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    MimeTtfRenderParams params = {0};
    params.hinter = FontHinter(fi);
    if (!params.hinter) {
        params.scale_x = fi->ScaleX * FontGlyphShrink(fi);
        params.scale_y = fi->ScaleY * FontGlyphShrink(fi);
    }
    params.oblique = fi->SimItalic ? 0.2f : 0.0f;
    FontBoldParams(fi, &params);
    MimeTtfScan scan = {0, 0, (int)fi->GlyphPixels, false, false};
    if (params.hinter)
        mime_ttf_hinter_scan(params.hinter, &scan.control, &scan.type);
    MimeTtfBitmap bm;
    if (!mime_ttf_gray_bitmap(&fi->Face->Ttf, &FontAllocator, index, &params, 4, &scan, &bm))
        return FALSE;
    LONG w = bm.x1 - bm.x0, h = bm.y1 - bm.y0;
    if (!bm.data || w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        mime_ttf_bitmap_free(&FontAllocator, &bm);
        g->Width = g->Height = 0;
        return TRUE;
    }
    UCHAR *levels = W32Alloc((SIZE_T)w * (SIZE_T)h);
    if (!levels) {
        mime_ttf_bitmap_free(&FontAllocator, &bm);
        return FALSE;
    }
    for (LONG y = 0; y < h; y++)
        for (LONG x = 0; x < w; x++) {
            UCHAR n = bm.data[y * bm.stride + x];
            levels[y * w + x] = n > 1 ? (UCHAR)(n - 1) : 0;
        }
    g->Left = (SHORT)bm.x0;
    g->Top = (SHORT)bm.y0;
    mime_ttf_bitmap_free(&FontAllocator, &bm);
    g->Width = (USHORT)w;
    g->Height = (USHORT)h;
    g->Coverage = levels;
    g->Gray = 1;g->CoverageReady=1;
    return TRUE;
}

static BOOLEAN render_raster(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    const FNT_INFO *fnt = &fi->Face->Fnt;
    const UCHAR *data = raster_data(fi);
    ULONG width, bits;
    g->Index = index;
    g->Advance = (SHORT)FontGlyphAdvance(fi, index);
    if (!FntGlyph(data, fnt, raster_index(fi, index), &width, &bits)) {
        g->Width = g->Height = 0;
        return TRUE;
    }
    LONG kx = (LONG)fi->ScaleX, ky = (LONG)fi->ScaleY, bold = fi->SimBold ? kx : 0;
    LONG w = (LONG)width * kx, h = fnt->PixHeight * ky, lean = fi->SimItalic ? (h - 1) / 2 : 0;
    LONG out_w = w + bold + lean;
    if (out_w <= 0 || h <= 0 || out_w > 4096 || h > 4096) {
        g->Width = g->Height = 0;
        return TRUE;
    }
    UCHAR *cov = W32Alloc((SIZE_T)out_w * (SIZE_T)h);
    if (!cov)
        return FALSE;
    for (LONG y = 0; y < h; y++) {
        LONG shift = fi->SimItalic ? (h - y) / 2 : 0;
        for (LONG x = 0; x < out_w; x++) {
            BOOLEAN on = FALSE;
            for (LONG b = 0; b <= bold && !on; b++) {
                LONG sx = x - shift - b;
                on = sx >= 0 && sx < w && FntPixel(data, fnt, bits, (ULONG)(sx / kx), (ULONG)(y / ky));
            }
            cov[y * out_w + x] = on ? 255 : 0;
        }
    }
    g->Left = 0;
    g->Top = (SHORT)-(fnt->Ascent * ky);
    g->Width = (USHORT)out_w;
    g->Height = (USHORT)h;
    g->Coverage = cov;
    g->CoverageReady=1;g->Owner=fi;
    return TRUE;
}

static BOOLEAN render_glyph(FONT_INSTANCE *fi, USHORT index, GLYPH *g)
{
    if(fi->Face->Raster) return render_raster(fi,index,g);
    g->Owner = fi;
    g->Index = index;
    g->Advance = (SHORT)(FontGlyphAdvance(fi, index) + (fi->SimBold ? 1 : 0));
    if (fi->Smooth == FONT_SMOOTH_ALIASED) {
        g->CoverageReady = render_aliased(fi, index, g);
        return g->CoverageReady;
    }

    /* Keep a usable fallback across retries. A successful subpixel bitmap also survives a failed box lookup. */
    BOOLEAN ready = FALSE;
    if (fi->Smooth == FONT_SMOOTH_GRAY) {
        GLYPH gray = {.Index = index, .Advance = g->Advance, .Owner = fi};
        if (render_gray(fi, index, &gray)) {
            W32Free(g->Coverage);
            *g = gray;
            g->CoverageReady = 1;
            return TRUE;
        }
    } else {
        ready = g->Subpixel || render_clear_type(fi, index, g);
    }
    if (!g->CoverageReady && !render_gray_coverage(fi, index, g))
        return FALSE;
    return ready;
}

const UCHAR *FontGlyphCoverage(const GLYPH *glyph)
{
    GLYPH *g = (GLYPH *)glyph;
    if (!g)
        return nullptr;
    if (g->CoverageReady || !g->Width || !g->Height || !g->Owner)
        return g->Coverage;
    FONT_INSTANCE *fi = g->Owner;
    MimeTtfRenderParams params = {fi->ScaleX, fi->ScaleY, 0, 0, fi->SimItalic ? 0.2f : 0.0f,
                                  fi->SimBold ? (float)W32Max(1, fi->EmPixels / 24) : 0.0f};
    params.hinter = FontHinter(fi);
    int x0, y0, x1, y1;
    if (params.hinter && !mime_ttf_glyph_box_ex(&fi->Face->Ttf, g->Index, &params, &x0, &y0, &x1, &y1))
        params.hinter = nullptr;
    if (!render_coverage_pixels(g, &params))
        return nullptr;
    return g->Coverage;
}

LONG FontAdvanceIndex(FONT_INSTANCE *fi, USHORT index)
{
    GLYPH *page = fi->Pages[index >> 8];
    if (page && page[index & 0xFF].Ready)
        return page[index & 0xFF].Advance;
    return (SHORT)(FontGlyphAdvance(fi, index) + (fi->SimBold && !fi->Face->Raster ? 1 : 0));
}

LONG FontAdvanceChar(FONT_INSTANCE *fi, ULONG codepoint)
{
    FONT_INSTANCE *owner;
    USHORT index = FontLinkedGlyph(fi, codepoint, &owner);
    return FontAdvanceIndex(owner, index);
}

/* the face's own glyph, without the linked fonts, as GetGlyphIndices gives it. */
USHORT FontGlyphIndex(FONT_INSTANCE *fi, ULONG codepoint)
{
    if (codepoint > 0xFFFF)
        return mime_ttf_glyph_index(&fi->Face->Ttf, codepoint);
    ULONG entry = char_entry(fi, codepoint);
    return entry >> 17 ? 0 : (USHORT)(entry - 1);
}

const GLYPH *FontGetGlyphIndex(FONT_INSTANCE *fi, USHORT index)
{
    GLYPH **page = &fi->Pages[index >> 8];
    if (!*page) {
        *page = W32Alloc(256 * sizeof(GLYPH));
        if (!*page)
            return nullptr;
    }
    GLYPH *g = &(*page)[index & 0xFF];
    if (!g->Ready) {
        g->Ready = render_glyph(fi, index, g);
        /* Leave the advance and any completed fallback available for this draw. */
        if (!g->Ready && !g->CoverageReady)
            g->Width = g->Height = 0;
    }
    return g;
}

const GLYPH *FontGetGlyph(FONT_INSTANCE *fi, ULONG codepoint)
{
    FONT_INSTANCE *owner;
    USHORT index = FontLinkedGlyph(fi, codepoint, &owner);
    return FontGetGlyphIndex(owner, index);
}

void FontGetFaceName(FONT_INSTANCE *fi, PCWSTR requested, PWSTR name, ULONG chars)
{
    if (!chars)
        return;
    PCWSTR src = fi->Face->Family;
    if (requested && requested[0]) {
        PCWSTR req = requested[0] == L'@' ? requested + 1 : requested;
        if (_wcsicmp(req, src) &&
            (!_wcsicmp(req, fi->Face->FullName) ||
             (fi->Face->AltFullName[0] && !_wcsicmp(req, fi->Face->AltFullName))))
            src = req;
        else if (fi->Face->AltFamily[0] &&
                 (!_wcsicmp(req, fi->Face->AltFamily) ||
                  (fi->Face->AltTypoFamily[0] && !_wcsicmp(req, fi->Face->AltTypoFamily)) ||
                  (fi->Face->AltFullName[0] && !_wcsicmp(req, fi->Face->AltFullName))))
            src = fi->Face->AltFamily;
    }
    ULONG n = (ULONG)wcslen(src);
    if (n >= chars)
        n = chars - 1;
    memcpy(name, src, n * sizeof(WCHAR));
    name[n] = 0;
}

LONG FontTextWidth(FONT_INSTANCE *fi, PCWSTR text, ULONG count, LONG extra)
{
    LONG64 w = 0;
    for (ULONG i = 0; i < count;) {
        WCHAR first = text[i++];
        ULONG codepoint = first;
        if (first >= 0xD800 && first < 0xDC00 && i < count && text[i] >= 0xDC00 && text[i] < 0xE000)
            codepoint = 0x10000 + (((ULONG)first - 0xD800) << 10) + (text[i++] - 0xDC00);
        w += (LONG64)FontAdvanceChar(fi, codepoint) + extra;
    }
    return (LONG)w;
}

/* the non client metrics font: windows 11 uses Segoe UI 9 point throughout. */
LOGFONTW W32MessageFontForDpi(UINT dpi)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -W32MulDiv(9, (LONG)dpi, 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = DEFAULT_QUALITY;
    wcscpy(lf.lfFaceName, L"Segoe UI");
    return lf;
}

LOGFONTW W32CaptionFontForDpi(UINT dpi)
{
    return W32MessageFontForDpi(dpi);
}
