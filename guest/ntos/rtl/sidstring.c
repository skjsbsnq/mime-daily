#include "../ntos.h"
#include <mime/ntrtlsec.h>

static ULONG put_decimal(PWCHAR out, ULONG at, ULONG64 value)
{
    WCHAR digits[20];
    ULONG n = 0;
    do {
        digits[n++] = (WCHAR)(L'0' + value % 10);
        value /= 10;
    } while (value);
    while (n)
        out[at++] = digits[--n];
    return at;
}

/* an authority over 32 bits is written as 0x and twelve hex digits, as RtlLargeIntegerToUnicode gives it. */
NTSTATUS NTAPI RtlConvertSidToUnicodeString(PUNICODE_STRING string, PSID sid, BOOLEAN allocate)
{
    const UCHAR *s = sid;
    if (RtlValidSid(sid) != TRUE || s[0] != 1)
        return ((NTSTATUS)0xC0000078L);
    WCHAR text[256];
    ULONG at = 0;
    for (const WCHAR *p = L"S-1-"; *p; p++)
        text[at++] = *p;
    if (s[2] || s[3]) {
        text[at++] = L'0';
        text[at++] = L'x';
        for (ULONG i = 2; i < 8; i++) {
            text[at++] = L"0123456789ABCDEF"[s[i] >> 4];
            text[at++] = L"0123456789ABCDEF"[s[i] & 15];
        }
    } else {
        at = put_decimal(text, at, (ULONG)s[4] << 24 | (ULONG)s[5] << 16 | (ULONG)s[6] << 8 | s[7]);
    }
    for (ULONG i = 0; i < s[1]; i++) {
        text[at++] = L'-';
        at = put_decimal(text, at, ((const ULONG *)(s + 8))[i]);
    }
    text[at] = 0;
    if (allocate)
        return RtlCreateUnicodeString(string, text) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    if (at * sizeof(WCHAR) >= string->MaximumLength)
        return STATUS_BUFFER_OVERFLOW;
    memcpy(string->Buffer, text, at * sizeof(WCHAR));
    if ((at + 1) * sizeof(WCHAR) <= string->MaximumLength)
        string->Buffer[at] = 0;
    string->Length = (USHORT)(at * sizeof(WCHAR));
    return STATUS_SUCCESS;
}
