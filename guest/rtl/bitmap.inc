/*
 * Shared implementation adapted from guest/ntdll/bitmap.c (Mime).
 * Include once per image. MIME_RTL_BITMAP_API carries its export attributes.
 * The caller supplies the ABI RTL_BITMAP type and serializes shared buffers.
 */

MIME_RTL_BITMAP_API void NTAPI RtlInitializeBitMap(PRTL_BITMAP bitmap, PULONG buffer, ULONG size)
{
    bitmap->SizeOfBitMap = size;
    bitmap->Buffer = buffer;
}

static void modify_bits(PRTL_BITMAP bitmap, ULONG start, ULONG count, BOOLEAN set)
{
    if (!count)
        return;
    PULONG word = bitmap->Buffer + start / 32;
    ULONG offset = start % 32;
    while (count) {
        ULONG width = count < 32 - offset ? count : 32 - offset;
        ULONG mask = (0xFFFFFFFFu >> (32 - width)) << offset;
        if (set)
            *word |= mask;
        else
            *word &= ~mask;
        word++;
        offset = 0;
        count -= width;
    }
}

MIME_RTL_BITMAP_API void NTAPI RtlSetBits(PRTL_BITMAP bitmap, ULONG start, ULONG count)
{
    modify_bits(bitmap, start, count, TRUE);
}

MIME_RTL_BITMAP_API void NTAPI RtlClearBits(PRTL_BITMAP bitmap, ULONG start, ULONG count)
{
    modify_bits(bitmap, start, count, FALSE);
}

static ULONG clear_run(PRTL_BITMAP bitmap, ULONG start, ULONG end, ULONG count)
{
    ULONG run = 0;
    for (ULONG bit = start; bit < end; bit++) {
        if (bitmap->Buffer[bit / 32] & (1u << (bit % 32))) {
            run = 0;
        } else if (++run == count) {
            return bit - count + 1;
        }
    }
    return 0xFFFFFFFFu;
}

static ULONG find_clear(PRTL_BITMAP bitmap, ULONG count, ULONG hint)
{
    ULONG size = bitmap->SizeOfBitMap;
    if (hint >= size)
        hint = 0;
    if (!count)
        return hint & ~7u;
    if (count > size)
        return 0xFFFFFFFFu;
    ULONG found = clear_run(bitmap, hint, size, count);
    if (found == 0xFFFFFFFFu && hint) {
        ULONG end = count > size - hint ? size : hint + count;
        found = clear_run(bitmap, 0, end, count);
    }
    return found;
}

MIME_RTL_BITMAP_API ULONG NTAPI RtlFindClearBits(PRTL_BITMAP bitmap, ULONG count, ULONG hint)
{
    return find_clear(bitmap, count, hint);
}

MIME_RTL_BITMAP_API ULONG NTAPI RtlFindClearBitsAndSet(PRTL_BITMAP bitmap, ULONG count, ULONG hint)
{
    ULONG found = find_clear(bitmap, count, hint);
    if (found != 0xFFFFFFFFu)
        RtlSetBits(bitmap, found, count);
    return found;
}

MIME_RTL_BITMAP_API void NTAPI RtlSetBit(PRTL_BITMAP bitmap, ULONG bit)
{
    bitmap->Buffer[bit / 32] |= 1u << (bit % 32);
}

MIME_RTL_BITMAP_API void NTAPI RtlClearBit(PRTL_BITMAP bitmap, ULONG bit)
{
    bitmap->Buffer[bit / 32] &= ~(1u << (bit % 32));
}

MIME_RTL_BITMAP_API BOOLEAN NTAPI RtlTestBit(PRTL_BITMAP bitmap, ULONG bit)
{
    return bit < bitmap->SizeOfBitMap && (bitmap->Buffer[bit / 32] & (1u << (bit % 32))) != 0;
}

MIME_RTL_BITMAP_API ULONG NTAPI RtlNumberOfSetBits(PRTL_BITMAP bitmap)
{
    if (!bitmap || !bitmap->SizeOfBitMap)
        return 0;
    ULONG total = 0;
    ULONG words = bitmap->SizeOfBitMap / 32;
    for (ULONG i = 0; i < words; i++)
        total += (ULONG)__builtin_popcount(bitmap->Buffer[i]);
    ULONG rem = bitmap->SizeOfBitMap % 32;
    if (rem) {
        ULONG mask = (1u << rem) - 1u;
        total += (ULONG)__builtin_popcount(bitmap->Buffer[words] & mask);
    }
    return total;
}

static ULONG scan_to_bit(PRTL_BITMAP bitmap, ULONG bit, BOOLEAN set)
{
    ULONG size = bitmap->SizeOfBitMap;
    while (bit < size) {
        ULONG offset = bit % 32;
        ULONG word = bitmap->Buffer[bit / 32];
        ULONG matches = (set ? word : ~word) >> offset;
        if (matches) {
            ULONG distance = (ULONG)__builtin_ctz(matches);
            return distance < size - bit ? bit + distance : size;
        }
        ULONG width = 32 - offset;
        bit += width < size - bit ? width : size - bit;
    }
    return bit;
}

MIME_RTL_BITMAP_API ULONG NTAPI RtlFindNextForwardRunClear(PRTL_BITMAP bitmap, ULONG from_index, PULONG starting_run_index)
{
    if (!bitmap || !starting_run_index)
        return 0;
    ULONG size = bitmap->SizeOfBitMap;
    if (from_index >= size) {
        *starting_run_index = from_index;
        return 0;
    }
    ULONG bit = scan_to_bit(bitmap, from_index, FALSE);
    if (bit >= size) {
        *starting_run_index = size;
        return 0;
    }
    *starting_run_index = bit;
    return scan_to_bit(bitmap, bit, TRUE) - bit;
}

#ifdef MIME_RTL_BITMAP_KERNEL_EXTENSIONS
static BOOLEAN all_bits(PRTL_BITMAP bitmap, ULONG start, ULONG count, BOOLEAN set)
{
    if (!bitmap || !count || start >= bitmap->SizeOfBitMap || count > bitmap->SizeOfBitMap - start)
        return FALSE;

    while (count) {
        ULONG offset = start & 31;
        ULONG remain = 32 - offset;
        ULONG width = count < remain ? count : remain;
        ULONG mask = (0xffffffffu >> (32 - width)) << offset;
        ULONG value = bitmap->Buffer[start / 32] & mask;
        if (value != (set ? mask : 0))
            return FALSE;
        start += width;
        count -= width;
    }
    return TRUE;
}

MIME_RTL_BITMAP_API BOOLEAN NTAPI RtlAreBitsSet(PRTL_BITMAP bitmap, ULONG start, ULONG count)
{
    return all_bits(bitmap, start, count, TRUE);
}

MIME_RTL_BITMAP_API BOOLEAN NTAPI RtlAreBitsClear(PRTL_BITMAP bitmap, ULONG start, ULONG count)
{
    return all_bits(bitmap, start, count, FALSE);
}

MIME_RTL_BITMAP_API ULONG NTAPI RtlNumberOfClearBits(PRTL_BITMAP bitmap)
{
    return bitmap ? bitmap->SizeOfBitMap - RtlNumberOfSetBits(bitmap) : 0;
}
#endif
