/* exactly {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}, 38 characters, hex digits of any case. */
MIME_RTL_GUID_API NTSTATUS NTAPI RtlGUIDFromString(PCUNICODE_STRING string, GUID *guid)
{
    static const UCHAR layout[] = {8, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2};
    const WCHAR *p = string->Buffer;
    ULONG remaining = string->Length / sizeof(WCHAR);
    ULONG parts[11];
    if (remaining < 1 || *p != L'{')
        return STATUS_INVALID_PARAMETER;
    p++;
    remaining--;
    for (int i = 0; i < 11; i++) {
        ULONG value = 0;
        for (int d = 0; d < layout[i]; d++) {
            if (!remaining || *p > 'f')
                return STATUS_INVALID_PARAMETER;
            int digit = digit_value((char)*p);
            if (digit < 0)
                return STATUS_INVALID_PARAMETER;
            value = value * 16 + (ULONG)digit;
            p++;
            remaining--;
        }
        parts[i] = value;
        /* hyphens follow the second, third, fourth and fifth groups. */
        if (i == 0 || i == 1 || i == 2 || i == 4) {
            if (!remaining || *p != L'-')
                return STATUS_INVALID_PARAMETER;
            p++;
            remaining--;
        }
    }
    if (!remaining || *p != L'}' || remaining != 1)
        return STATUS_INVALID_PARAMETER;
    guid->Data1 = parts[0];
    guid->Data2 = (USHORT)parts[1];
    guid->Data3 = (USHORT)parts[2];
    for (int i = 0; i < 8; i++)
        guid->Data4[i] = (UCHAR)parts[3 + i];
    return STATUS_SUCCESS;
}
