#include "se.h"
#include <mime/ntrtlsec.h>

/*
 * security descriptor strings to self-relative descriptors and back, as the local conversion of advapi32 reads and
 * writes them: owner, group, dacl and sacl, aces of the plain and object types and mandatory labels. names of a domain
 * and conditional aces, which windows compiles to callback aces, are refused. failures are win32 errors in the 0xC007
 * facility, the way the kernel reports them.
 */
#define ERROR_INVALID_PARAMETER_ 87
#define ERROR_UNKNOWN_REVISION_ 1305
#define ERROR_INVALID_ACL_ 1336
#define ERROR_INVALID_SID_ 1337
#define ERROR_INVALID_DATATYPE_ 1804
#define ERROR_NOT_ENOUGH_MEMORY_ 8
#define WIN32_STATUS(e) ((NTSTATUS)(0xC0070000u | (e)))
#define SDDL_REVISION_1 1
#define STATUS_INVALID_SID_ ((NTSTATUS)0xC0000078L)
#define SDDL_TAG KI_TAG('S', 'd', 'd', 'l')

NTSTATUS NTAPI RtlConvertSidToUnicodeString(PUNICODE_STRING string, PSID sid, BOOLEAN allocate);
ULONG NTAPI RtlNtStatusToDosError(NTSTATUS status);

typedef struct {
    char Alias[3];
    UCHAR Authority;
    UCHAR Count;
    ULONG Sub[2];
} SID_ALIAS;

static const SID_ALIAS sid_aliases[] = {
    {"AA", 5, 2, {32, 579}}, {"AC", 15, 2, {2, 1}},   {"AN", 5, 1, {7}},       {"AO", 5, 2, {32, 548}},
    {"AS", 18, 1, {1}},      {"AU", 5, 1, {11}},      {"BA", 5, 2, {32, 544}}, {"BG", 5, 2, {32, 546}},
    {"BO", 5, 2, {32, 551}}, {"BU", 5, 2, {32, 545}}, {"CD", 5, 2, {32, 574}}, {"CG", 3, 1, {1}},
    {"CO", 3, 1, {0}},       {"CY", 5, 2, {32, 569}}, {"ED", 5, 1, {9}},       {"ER", 5, 2, {32, 573}},
    {"ES", 5, 2, {32, 576}}, {"HA", 5, 2, {32, 578}}, {"HI", 16, 1, {12288}},  {"IS", 5, 2, {32, 568}},
    {"IU", 5, 1, {4}},       {"LS", 5, 1, {19}},      {"LU", 5, 2, {32, 559}}, {"LW", 16, 1, {4096}},
    {"ME", 16, 1, {8192}},   {"MP", 16, 1, {8448}},   {"MU", 5, 2, {32, 558}}, {"NO", 5, 2, {32, 556}},
    {"NS", 5, 1, {20}},      {"NU", 5, 1, {2}},       {"OW", 3, 1, {4}},       {"PO", 5, 2, {32, 550}},
    {"PS", 5, 1, {10}},      {"PU", 5, 2, {32, 547}}, {"RA", 5, 2, {32, 575}}, {"RC", 5, 1, {12}},
    {"RD", 5, 2, {32, 555}}, {"RE", 5, 2, {32, 552}}, {"RM", 5, 2, {32, 580}}, {"RU", 5, 2, {32, 554}},
    {"SI", 16, 1, {16384}},  {"SO", 5, 2, {32, 549}}, {"SS", 18, 1, {2}},      {"SU", 5, 1, {6}},
    {"SY", 5, 1, {18}},      {"WD", 1, 1, {0}},       {"WR", 5, 1, {33}},      {"HO", 5, 2, {32, 584}},
    {"SH", 5, 2, {32, 585}},
};

typedef struct {
    char Alias[3];
    ULONG Mask;
} RIGHT_ALIAS;

static const RIGHT_ALIAS right_aliases[] = {
    {"GA", 0x10000000}, {"GR", 0x80000000}, {"GW", 0x40000000}, {"GX", 0x20000000}, {"RC", 0x00020000},
    {"SD", 0x00010000}, {"WD", 0x00040000}, {"WO", 0x00080000}, {"RP", 0x00000010}, {"WP", 0x00000020},
    {"CC", 0x00000001}, {"DC", 0x00000002}, {"LC", 0x00000004}, {"SW", 0x00000008}, {"LO", 0x00000080},
    {"DT", 0x00000040}, {"CR", 0x00000100}, {"FA", 0x001F01FF}, {"FR", 0x00120089}, {"FW", 0x00120116},
    {"FX", 0x001200A0}, {"KA", 0x000F003F}, {"KR", 0x00020019}, {"KW", 0x00020006}, {"KX", 0x00020019},
    {"NR", 0x00000002}, {"NW", 0x00000001}, {"NX", 0x00000004},
};

typedef struct {
    char Alias[3];
    UCHAR Type;
} TYPE_ALIAS;

static const TYPE_ALIAS type_aliases[] = {
    {"A", 0x00},  {"D", 0x01},  {"AU", 0x02}, {"AL", 0x03}, {"OA", 0x05},
    {"OD", 0x06}, {"OU", 0x07}, {"OL", 0x08}, {"ML", 0x11}, {"SP", 0x13},
};

typedef struct {
    char Alias[3];
    UCHAR Flag;
} FLAG_ALIAS;

static const FLAG_ALIAS flag_aliases[] = {
    {"OI", 0x01}, {"CI", 0x02}, {"NP", 0x04}, {"IO", 0x08}, {"ID", 0x10}, {"SA", 0x40}, {"FA", 0x80},
};

typedef struct {
    PCWSTR At, End;
} CURSOR;

static BOOLEAN starts(CURSOR *c, const char *text)
{
    SIZE_T n = strlen(text);
    if (c->At > c->End || (SIZE_T)(c->End - c->At) < n)
        return FALSE;
    for (SIZE_T i = 0; i < n; i++)
        if (c->At[i] != (WCHAR)text[i])
            return FALSE;
    c->At += n;
    return TRUE;
}

static BOOLEAN is_digit(WCHAR ch)
{
    return ch >= L'0' && ch <= L'9';
}

/* a number in decimal or with 0x in hex, as the authority and sub authorities of S-1- strings and access masks. */
static BOOLEAN number(CURSOR *c, ULONGLONG *out, ULONGLONG limit)
{
    ULONGLONG v = 0;
    ULONG base = 10;
    if (c->End - c->At >= 2 && c->At[0] == L'0' && (c->At[1] == L'x' || c->At[1] == L'X')) {
        base = 16;
        c->At += 2;
    }
    PCWSTR first = c->At;
    while (c->At < c->End) {
        WCHAR ch = *c->At;
        ULONG d = is_digit(ch) ? ch - L'0'
                  : base == 16 && ch >= L'a' && ch <= L'f' ? ch - L'a' + 10
                  : base == 16 && ch >= L'A' && ch <= L'F' ? ch - L'A' + 10
                                                             : 99;
        if (d >= base)
            break;
        v = v * base + d;
        if (v > limit)
            return FALSE;
        c->At++;
    }
    *out = v;
    return c->At != first;
}

/* a sid as S-1-... or a two letter alias, written to out; its length, or 0 for none. */
static ULONG parse_sid(CURSOR *c, PSID out, ULONG *error)
{
    PISID sid = out;
    if (c->End - c->At >= 2 && (c->At[0] == L'S' || c->At[0] == L's') && c->At[1] == L'-') {
        c->At += 2;
        ULONGLONG revision, authority, sub;
        if (!number(c, &revision, 0xFF) || revision != 1 || !starts(c, "-") || !number(c, &authority, 0xFFFFFFFFFFFF)) {
            *error = ERROR_INVALID_SID_;
            return 0;
        }
        sid->Revision = 1;
        sid->SubAuthorityCount = 0;
        for (int i = 0; i < 6; i++)
            sid->IdentifierAuthority.Value[i] = (UCHAR)(authority >> (8 * (5 - i)));
        while (c->At < c->End && *c->At == L'-') {
            c->At++;
            if (sid->SubAuthorityCount == SID_MAX_SUB_AUTHORITIES || !number(c, &sub, 0xFFFFFFFF)) {
                *error = ERROR_INVALID_SID_;
                return 0;
            }
            sid->SubAuthority[sid->SubAuthorityCount++] = (ULONG)sub;
        }
        return RtlLengthSid(sid);
    }
    for (ULONG i = 0; i < RTL_NUMBER_OF(sid_aliases); i++) {
        if (!starts(c, sid_aliases[i].Alias))
            continue;
        const SID_ALIAS *a = &sid_aliases[i];
        sid->Revision = 1;
        sid->SubAuthorityCount = a->Count;
        memset(sid->IdentifierAuthority.Value, 0, 6);
        sid->IdentifierAuthority.Value[5] = a->Authority;
        for (ULONG k = 0; k < a->Count; k++)
            sid->SubAuthority[k] = a->Sub[k];
        return RtlLengthSid(sid);
    }
    *error = ERROR_INVALID_SID_;
    return 0;
}

static BOOLEAN parse_guid(CURSOR *c, GUID *guid, BOOLEAN *present)
{
    *present = FALSE;
    if (c->At < c->End && *c->At == L';')
        return TRUE;
    if (c->End - c->At < 36)
        return FALSE;
    WCHAR text[39] = L"{";
    memcpy(text + 1, c->At, 36 * sizeof(WCHAR));
    text[37] = L'}';
    UNICODE_STRING s = {38 * sizeof(WCHAR), 38 * sizeof(WCHAR), text};
    if (!NT_SUCCESS(RtlGUIDFromString(&s, guid)))
        return FALSE;
    c->At += 36;
    *present = TRUE;
    return TRUE;
}

/* one "(type;flags;rights;object;inherited object;sid)" appended to the acl in out, or its size counted. */
static ULONG parse_ace(CURSOR *c, PUCHAR out, ULONG *error)
{
    UCHAR type = 0xFF, flags = 0;
    ULONG mask = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(type_aliases); i++) {
        CURSOR probe = *c;
        if (starts(&probe, type_aliases[i].Alias) && probe.At < probe.End && *probe.At == L';') {
            type = type_aliases[i].Type;
            *c = probe;
            break;
        }
    }
    if (type == 0xFF) {
        *error = ERROR_INVALID_DATATYPE_;
        return 0;
    }
    if (!starts(c, ";")) {
        *error = ERROR_INVALID_ACL_;
        return 0;
    }
    while (c->At < c->End && *c->At != L';') {
        ULONG i = 0;
        for (; i < RTL_NUMBER_OF(flag_aliases) && !starts(c, flag_aliases[i].Alias); i++)
            ;
        if (i == RTL_NUMBER_OF(flag_aliases)) {
            *error = ERROR_INVALID_ACL_;
            return 0;
        }
        flags |= flag_aliases[i].Flag;
    }
    if (!starts(c, ";")) {
        *error = ERROR_INVALID_ACL_;
        return 0;
    }
    if (c->At < c->End && is_digit(*c->At)) {
        ULONGLONG v;
        if (!number(c, &v, 0xFFFFFFFF)) {
            *error = ERROR_INVALID_ACL_;
            return 0;
        }
        mask = (ULONG)v;
    } else {
        while (c->At < c->End && *c->At != L';') {
            ULONG i = 0;
            for (; i < RTL_NUMBER_OF(right_aliases) && !starts(c, right_aliases[i].Alias); i++)
                ;
            if (i == RTL_NUMBER_OF(right_aliases)) {
                *error = ERROR_INVALID_ACL_;
                return 0;
            }
            mask |= right_aliases[i].Mask;
        }
    }
    GUID object, inherited;
    BOOLEAN has_object, has_inherited;
    if (!starts(c, ";") || !parse_guid(c, &object, &has_object) || !starts(c, ";") ||
        !parse_guid(c, &inherited, &has_inherited) || !starts(c, ";")) {
        *error = ERROR_INVALID_ACL_;
        return 0;
    }
    BOOLEAN object_type = type >= 0x05 && type <= 0x08;
    if (!object_type && (has_object || has_inherited)) {
        *error = ERROR_INVALID_ACL_;
        return 0;
    }
    UCHAR sid[SECURITY_MAX_SID_SIZE];
    ULONG sid_size = parse_sid(c, sid, error);
    if (!sid_size)
        return 0;
    if (!starts(c, ")")) {
        *error = ERROR_INVALID_ACL_;
        return 0;
    }
    ULONG size = 8 + (object_type ? 4 + (has_object ? 16 : 0) + (has_inherited ? 16 : 0) : 0) + sid_size;
    if (out) {
        out[0] = type;
        out[1] = flags;
        *(PUSHORT)(out + 2) = (USHORT)size;
        *(PULONG)(out + 4) = mask;
        PUCHAR at = out + 8;
        if (object_type) {
            *(PULONG)at = (has_object ? 1 : 0) | (has_inherited ? 2 : 0);
            at += 4;
            if (has_object) {
                memcpy(at, &object, 16);
                at += 16;
            }
            if (has_inherited) {
                memcpy(at, &inherited, 16);
                at += 16;
            }
        }
        memcpy(at, sid, sid_size);
    }
    return size;
}

typedef struct {
    USHORT Control;
    BOOLEAN Present, Null;
    PACL Acl;
} ACL_PART;

/* the flags of an acl, P AI AR or NO_ACCESS_CONTROL, then its aces, built in two passes for the size. */
static ULONG parse_acl(CURSOR *c, BOOLEAN sacl, ACL_PART *part)
{
    part->Present = TRUE;
    for (;;) {
        if (starts(c, "P"))
            part->Control |= sacl ? SE_SACL_PROTECTED : SE_DACL_PROTECTED;
        else if (starts(c, "AI"))
            part->Control |= sacl ? SE_SACL_AUTO_INHERITED : SE_DACL_AUTO_INHERITED;
        else if (starts(c, "AR"))
            part->Control |= sacl ? SE_SACL_AUTO_INHERIT_REQ : SE_DACL_AUTO_INHERIT_REQ;
        else if (starts(c, "NO_ACCESS_CONTROL"))
            part->Null = TRUE;
        else
            break;
    }
    ULONG error = 0, size = sizeof(ACL), count = 0;
    BOOLEAN revision4 = FALSE;
    CURSOR start = *c;
    while (c->At < c->End && *c->At == L'(') {
        c->At++;
        CURSOR type = *c;
        ULONG ace = parse_ace(c, nullptr, &error);
        if (!ace)
            return error;
        revision4 |= *type.At == L'O';
        if (ace > 0xffffu - size)
            return ERROR_INVALID_ACL_;
        size += ace;
        count++;
    }
    if (part->Null && count)
        return ERROR_INVALID_PARAMETER_;
    if (part->Null)
        return 0;
    part->Acl = ExAllocatePool2(POOL_FLAG_PAGED, size, SDDL_TAG);
    if (!part->Acl)
        return ERROR_INVALID_PARAMETER_;
    part->Acl->AclRevision = revision4 ? ACL_REVISION_DS : ACL_REVISION;
    part->Acl->Sbz1 = 0;
    part->Acl->AclSize = (USHORT)size;
    part->Acl->AceCount = (USHORT)count;
    part->Acl->Sbz2 = 0;
    PUCHAR at = (PUCHAR)(part->Acl + 1);
    *c = start;
    while (count--) {
        c->At++;
        at += parse_ace(c, at, &error);
    }
    return 0;
}

static ULONG convert(PCWSTR text, PSECURITY_DESCRIPTOR *out, PULONG out_size)
{
    CURSOR c = {text, text + wcslen(text)};
    UCHAR owner[SECURITY_MAX_SID_SIZE], group[SECURITY_MAX_SID_SIZE];
    BOOLEAN has_owner = FALSE, has_group = FALSE;
    ACL_PART dacl = {}, sacl = {};
    ULONG error = 0;
    while (!error && c.At < c.End) {
        while (c.At < c.End && *c.At == L' ')
            c.At++;
        if (c.At == c.End)
            break;
        if (starts(&c, "O:") && !has_owner)
            has_owner = parse_sid(&c, owner, &error) != 0;
        else if (starts(&c, "G:") && !has_group)
            has_group = parse_sid(&c, group, &error) != 0;
        else if (starts(&c, "D:") && !dacl.Present)
            error = parse_acl(&c, FALSE, &dacl);
        else if (starts(&c, "S:") && !sacl.Present)
            error = parse_acl(&c, TRUE, &sacl);
        else
            error = ERROR_INVALID_PARAMETER_;
    }
    SECURITY_DESCRIPTOR sd;
    if (!error) {
        RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        if (has_owner)
            RtlSetOwnerSecurityDescriptor(&sd, owner, FALSE);
        if (has_group)
            RtlSetGroupSecurityDescriptor(&sd, group, FALSE);
        if (dacl.Present)
            RtlSetDaclSecurityDescriptor(&sd, TRUE, dacl.Acl, FALSE);
        if (sacl.Present)
            RtlSetSaclSecurityDescriptor(&sd, TRUE, sacl.Acl, FALSE);
        sd.Control |= dacl.Control | sacl.Control;
        ULONG size = 0;
        RtlAbsoluteToSelfRelativeSD(&sd, nullptr, &size);
        *out = ExAllocatePool2(POOL_FLAG_PAGED, size, SDDL_TAG);
        if (!*out)
            error = ERROR_INVALID_PARAMETER_;
        else if (!NT_SUCCESS(RtlAbsoluteToSelfRelativeSD(&sd, *out, &size)))
            error = ERROR_INVALID_PARAMETER_;
        else if (out_size)
            *out_size = size;
        if (error && *out) {
            ExFreePool(*out);
            *out = nullptr;
        }
    }
    if (dacl.Acl)
        ExFreePool(dacl.Acl);
    if (sacl.Acl)
        ExFreePool(sacl.Acl);
    return error;
}

NTSTATUS NTAPI SeConvertStringSecurityDescriptorToSecurityDescriptor(PCUNICODE_STRING text, ULONG revision,
                                                                     PSECURITY_DESCRIPTOR *sd, PULONG size)
{
    if (!text || !sd || (text->Length & 1) || text->Length > text->MaximumLength || !text->Buffer)
        return WIN32_STATUS(ERROR_INVALID_PARAMETER_);
    if (revision != SDDL_REVISION_1)
        return WIN32_STATUS(ERROR_UNKNOWN_REVISION_);
    for (ULONG i = 0; i < text->Length / sizeof(WCHAR); i++)
        if (!text->Buffer[i])
            return WIN32_STATUS(ERROR_INVALID_PARAMETER_);
    PWSTR copy = ExAllocatePool2(POOL_FLAG_PAGED, text->Length + sizeof(WCHAR), SDDL_TAG);
    if (!copy)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(copy, text->Buffer, text->Length);
    copy[text->Length / sizeof(WCHAR)] = 0;
    *sd = nullptr;
    ULONG error = convert(copy, sd, size);
    ExFreePool(copy);
    return error ? WIN32_STATUS(error) : STATUS_SUCCESS;
}

/* a sid string or alias to a sid of paged pool, freed by the caller. */
NTSTATUS NTAPI SeConvertStringSidToSid(PCWSTR text, PSID *sid)
{
    if (!text || !sid)
        return STATUS_INVALID_PARAMETER;
    CURSOR c = {text, text + wcslen(text)};
    UCHAR buffer[SECURITY_MAX_SID_SIZE];
    ULONG error = 0, length = parse_sid(&c, buffer, &error);
    if (!length || c.At != c.End)
        return STATUS_INVALID_SID_;
    *sid = ExAllocatePool2(POOL_FLAG_PAGED, length, SDDL_TAG);
    if (!*sid)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(*sid, buffer, length);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ descriptors as text */

typedef struct {
    PWSTR Text;
    ULONG Length, Capacity;
    ULONG Slack; /* what the told length counts past the text: windows sizes each number of a mask at ten. */
    BOOLEAN Failed;
} TEXT;

static void put(TEXT *t, PCWSTR s, ULONG n)
{
    if (t->Failed)
        return;
    if (t->Length + n + 1 > t->Capacity) {
        ULONG capacity = (t->Length + n + 1) * 2 + 64;
        PWSTR grown = ExAllocatePool2(POOL_FLAG_PAGED, capacity * sizeof(WCHAR), SDDL_TAG);
        if (!grown) {
            t->Failed = TRUE;
            return;
        }
        if (t->Text) {
            memcpy(grown, t->Text, t->Length * sizeof(WCHAR));
            ExFreePool(t->Text);
        }
        t->Text = grown;
        t->Capacity = capacity;
    }
    memcpy(t->Text + t->Length, s, n * sizeof(WCHAR));
    t->Length += n;
    t->Text[t->Length] = 0;
}

static void put_ascii(TEXT *t, const char *s)
{
    while (*s) {
        WCHAR ch = (WCHAR)*s++;
        put(t, &ch, 1);
    }
}

static void put_hex(TEXT *t, ULONG64 v, ULONG digits)
{
    WCHAR buffer[17];
    ULONG n = 0;
    do {
        buffer[16 - ++n] = L"0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v || n < digits);
    put(t, buffer + 16 - n, n);
}

static void put_sid(TEXT *t, PSID sid)
{
    PISID s = sid;
    for (ULONG i = 0; i < RTL_NUMBER_OF(sid_aliases); i++) {
        const SID_ALIAS *a = &sid_aliases[i];
        if (s->SubAuthorityCount != a->Count || s->IdentifierAuthority.Value[5] != a->Authority ||
            s->IdentifierAuthority.Value[0] | s->IdentifierAuthority.Value[1] | s->IdentifierAuthority.Value[2] |
                s->IdentifierAuthority.Value[3] | s->IdentifierAuthority.Value[4])
            continue;
        ULONG k = 0;
        while (k < a->Count && s->SubAuthority[k] == a->Sub[k])
            k++;
        if (k == a->Count) {
            put_ascii(t, a->Alias);
            return;
        }
    }
    UNICODE_STRING text;
    if (!NT_SUCCESS(RtlConvertSidToUnicodeString(&text, sid, TRUE))) {
        t->Failed = TRUE;
        return;
    }
    put(t, text.Buffer, text.Length / sizeof(WCHAR));
    RtlFreeUnicodeString(&text);
}

static void put_guid(TEXT *t, const GUID *g)
{
    put_hex(t, g->Data1, 8);
    put_ascii(t, "-");
    put_hex(t, g->Data2, 4);
    put_ascii(t, "-");
    put_hex(t, g->Data3, 4);
    put_ascii(t, "-");
    put_hex(t, g->Data4[0], 2);
    put_hex(t, g->Data4[1], 2);
    put_ascii(t, "-");
    for (int i = 2; i < 8; i++)
        put_hex(t, g->Data4[i], 2);
}

/*
 * a mask is the one name that equals it, or the names of its bits from the lowest, or a number when a bit has no
 * name. a label's rights have their own three names.
 */
static void put_rights(TEXT *t, ULONG mask, BOOLEAN label)
{
    static const RIGHT_ALIAS label_rights[] = {{"NW", 1}, {"NR", 2}, {"NX", 4}};
    static const RIGHT_ALIAS whole[] = {
        {"RP", 0x00000010}, {"WP", 0x00000020}, {"CC", 0x00000001}, {"DC", 0x00000002}, {"LC", 0x00000004},
        {"SW", 0x00000008}, {"LO", 0x00000080}, {"DT", 0x00000040}, {"CR", 0x00000100}, {"RC", 0x00020000},
        {"WD", 0x00040000}, {"WO", 0x00080000}, {"SD", 0x00010000}, {"GA", 0x10000000}, {"GR", 0x80000000},
        {"GW", 0x40000000}, {"GX", 0x20000000}, {"FA", 0x001F01FF}, {"FR", 0x00120089}, {"FW", 0x00120116},
        {"FX", 0x001200A0}, {"KA", 0x000F003F}, {"KR", 0x00020019}, {"KW", 0x00020006}, {"KX", 0x00020019},
    };
    const RIGHT_ALIAS *table = label ? label_rights : whole;
    ULONG count = label ? RTL_NUMBER_OF(label_rights) : RTL_NUMBER_OF(whole);
    for (ULONG i = 0; i < count; i++)
        if (table[i].Mask == mask) {
            put_ascii(t, table[i].Alias);
            return;
        }
    TEXT names = {};
    for (int bit = 0; bit < 32; bit++) {
        if (!(mask & (1u << bit)))
            continue;
        ULONG i = 0;
        while (i < count && table[i].Mask != 1u << bit)
            i++;
        if (i == count) {
            ULONG before = t->Length;
            put_ascii(t, "0x");
            put_hex(t, mask, 1);
            t->Slack += 10 - (t->Length - before);
            if (names.Text)
                ExFreePool(names.Text);
            return;
        }
        put_ascii(&names, table[i].Alias);
    }
    if (names.Text) {
        put(t, names.Text, names.Length);
        ExFreePool(names.Text);
    }
    t->Failed |= names.Failed;
}

/* the flags from the lowest bit; success and failure audits only on the aces that audit. */
static void put_flags(TEXT *t, UCHAR flags, BOOLEAN sacl, UCHAR type)
{
    static const char *const names[8] = {"OI", "CI", "NP", "IO", "ID", nullptr, nullptr, nullptr};
    BOOLEAN audit = type == 2 || type == 3 || type == 7 || type == 8 || (type >= 13 && type <= 16);
    for (int bit = 0; bit < 8; bit++) {
        if (!(flags & (1 << bit)))
            continue;
        if (names[bit])
            put_ascii(t, names[bit]);
        else if (bit == 6 && sacl && audit)
            put_ascii(t, "SA");
        else if (bit == 6 && sacl && type == 0x15)
            put_ascii(t, "TP");
        else if (bit == 7 && sacl && audit)
            put_ascii(t, "FA");
    }
}

static ULONG put_acl(TEXT *t, const ACL *acl, BOOLEAN sacl)
{
    if (!acl) {
        put_ascii(t, "NO_ACCESS_CONTROL");
        return 0;
    }
    const UCHAR *ace = (const UCHAR *)(acl + 1);
    for (ULONG i = 0; i < acl->AceCount; i++, ace += *(const USHORT *)(ace + 2)) {
        UCHAR type = ace[0];
        const char *name = nullptr;
        for (ULONG k = 0; k < RTL_NUMBER_OF(type_aliases) && !name; k++)
            if (type_aliases[k].Type == type)
                name = type_aliases[k].Alias;
        BOOLEAN audit = type == 2 || type == 3 || type == 7 || type == 8 || type == 0x11 || type == 0x13;
        if (!name || audit != sacl)
            return ERROR_INVALID_ACL_;
        const GUID *object = nullptr, *inherited = nullptr;
        const UCHAR *sid = ace + 8;
        if (type >= 0x05 && type <= 0x08) {
            ULONG present = *(const ULONG *)(ace + 8);
            sid = ace + 12;
            if (present & 1) {
                object = (const GUID *)sid;
                sid += 16;
            }
            if (present & 2) {
                inherited = (const GUID *)sid;
                sid += 16;
            }
        }
        if (!RtlValidSid((PSID)sid))
            return ERROR_INVALID_ACL_;
        put_ascii(t, "(");
        put_ascii(t, name);
        put_ascii(t, ";");
        put_flags(t, ace[1], sacl, type);
        put_ascii(t, ";");
        put_rights(t, *(const ULONG *)(ace + 4), type == 0x11);
        put_ascii(t, ";");
        if (object)
            put_guid(t, object);
        put_ascii(t, ";");
        if (inherited)
            put_guid(t, inherited);
        put_ascii(t, ";");
        put_sid(t, (PSID)sid);
        put_ascii(t, ")");
    }
    return 0;
}

static void put_control(TEXT *t, USHORT control, BOOLEAN sacl)
{
    if (control & (sacl ? SE_SACL_PROTECTED : SE_DACL_PROTECTED))
        put_ascii(t, "P");
    if (control & (sacl ? SE_SACL_AUTO_INHERIT_REQ : SE_DACL_AUTO_INHERIT_REQ))
        put_ascii(t, "AR");
    if (control & (sacl ? SE_SACL_AUTO_INHERITED : SE_DACL_AUTO_INHERITED))
        put_ascii(t, "AI");
}

/* the sacl's aces the information asks for: audits for the sacl, labels, scoped policies and the rest by their bit. */
static BOOLEAN sacl_ace_wanted(UCHAR type, ULONG info)
{
    switch (type) {
    case 0x11:
        return (info & 0x10) != 0;
    case 0x12:
        return (info & 0x20) != 0;
    case 0x13:
        return (info & 0x40) != 0;
    case 0x14:
        return (info & 0x80) != 0;
    case 0x15:
        return (info & 0x100) != 0;
    default:
        return (info & 8) != 0;
    }
}

/*
 * O: G: D: S: for the parts asked for, in that order. the length counts one more character per ace and per null
 * list and ten for each number of a mask, as windows tells it.
 */
static ULONG to_text(PSECURITY_DESCRIPTOR sd, ULONG info, PWSTR *out, PULONG length)
{
    PSID owner = nullptr, group = nullptr;
    PACL dacl = nullptr, sacl = nullptr, filtered = nullptr;
    BOOLEAN dacl_present = FALSE, sacl_present = FALSE, defaulted;
    USHORT control = 0;
    ULONG revision;
    NTSTATUS status = STATUS_SUCCESS;
    if (info & OWNER_SECURITY_INFORMATION)
        status = RtlGetOwnerSecurityDescriptor(sd, &owner, &defaulted);
    if (NT_SUCCESS(status) && (info & GROUP_SECURITY_INFORMATION))
        status = RtlGetGroupSecurityDescriptor(sd, &group, &defaulted);
    if (NT_SUCCESS(status) && (info & DACL_SECURITY_INFORMATION))
        status = RtlGetDaclSecurityDescriptor(sd, &dacl_present, &dacl, &defaulted);
    if (NT_SUCCESS(status) && (info & 0x1F8)) {
        status = RtlGetSaclSecurityDescriptor(sd, &sacl_present, &sacl, &defaulted);
        if (NT_SUCCESS(status) && sacl_present && sacl) {
            filtered = ExAllocatePool2(POOL_FLAG_PAGED, sacl->AclSize, SDDL_TAG);
            if (!filtered)
                return ERROR_NOT_ENOUGH_MEMORY_;
            RtlCreateAcl(filtered, sacl->AclSize, sacl->AclRevision);
            PUCHAR to = (PUCHAR)(filtered + 1);
            const UCHAR *from = (const UCHAR *)(sacl + 1);
            for (ULONG i = 0; i < sacl->AceCount; i++) {
                USHORT n = *(const USHORT *)(from + 2);
                if (sacl_ace_wanted(from[0], info)) {
                    memcpy(to, from, n);
                    to += n;
                    filtered->AceCount++;
                }
                from += n;
            }
            sacl = filtered;
        }
    }
    if (NT_SUCCESS(status))
        status = RtlGetControlSecurityDescriptor(sd, &control, &revision);
    if (!NT_SUCCESS(status)) {
        if (filtered)
            ExFreePool(filtered);
        return RtlNtStatusToDosError(status);
    }
    TEXT t = {};
    put(&t, L"", 0);
    ULONG error = 0;
    if (owner) {
        put_ascii(&t, "O:");
        put_sid(&t, owner);
    }
    if (group) {
        put_ascii(&t, "G:");
        put_sid(&t, group);
    }
    if (dacl_present) {
        put_ascii(&t, "D:");
        put_control(&t, control, FALSE);
        error = put_acl(&t, dacl, FALSE);
    }
    if (!error && sacl_present) {
        put_ascii(&t, "S:");
        put_control(&t, control, TRUE);
        error = put_acl(&t, sacl, TRUE);
    }
    ULONG counted = t.Length + t.Slack + (dacl_present ? (dacl ? dacl->AceCount : 1) : 0) +
                    (sacl_present ? (sacl ? sacl->AceCount : 1) : 0);
    if (filtered)
        ExFreePool(filtered);
    if (!error && t.Failed)
        error = ERROR_NOT_ENOUGH_MEMORY_;
    if (error) {
        if (t.Text)
            ExFreePool(t.Text);
        return error;
    }
    *out = t.Text;
    if (length)
        *length = counted;
    return 0;
}

/* the text is paged pool the caller frees; no descriptor or no information gives an empty string. */
NTSTATUS NTAPI SeConvertSecurityDescriptorToStringSecurityDescriptor(PSECURITY_DESCRIPTOR sd, ULONG revision,
                                                                     ULONG info, PWSTR *text, PULONG length)
{
    if (!sd || !info) {
        if (!text)
            return WIN32_STATUS(ERROR_INVALID_PARAMETER_);
        *text = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(WCHAR), SDDL_TAG);
        if (!*text)
            return WIN32_STATUS(ERROR_NOT_ENOUGH_MEMORY_);
        **text = 0;
        if (length)
            *length = 0;
        return STATUS_SUCCESS;
    }
    if (!text)
        return WIN32_STATUS(ERROR_INVALID_PARAMETER_);
    if (revision != SDDL_REVISION_1)
        return WIN32_STATUS(ERROR_UNKNOWN_REVISION_);
    *text = nullptr;
    SD_BLOB *captured;
    NTSTATUS status = SeSdCapture(sd, KernelMode, &captured);
    if (!NT_SUCCESS(status))
        return status;
    ULONG error = to_text((PSECURITY_DESCRIPTOR)captured->Data, info, text, length);
    SeSdDereference(captured);
    return error ? WIN32_STATUS(error) : STATUS_SUCCESS;
}

/* S-1-... in paged pool the caller frees. */
NTSTATUS NTAPI SeConvertSidToStringSid(PSID sid, PWSTR *text)
{
    if (!sid || !text)
        return STATUS_INVALID_PARAMETER;
    UNICODE_STRING s;
    NTSTATUS status = RtlConvertSidToUnicodeString(&s, sid, TRUE);
    if (!NT_SUCCESS(status))
        return status;
    *text = ExAllocatePool2(POOL_FLAG_PAGED, s.Length + sizeof(WCHAR), SDDL_TAG);
    if (*text) {
        memcpy(*text, s.Buffer, s.Length);
        (*text)[s.Length / sizeof(WCHAR)] = 0;
    }
    RtlFreeUnicodeString(&s);
    return *text ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}
