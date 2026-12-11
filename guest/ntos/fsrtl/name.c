#include "fsrtl.h"

/*
 * the name routines file systems share. the unicode ones are the run time library's matching of names against
 * expressions with the dos wildcards, which windows exports under both names.
 */
#define FSRTL_FAT_LEGAL 0x01
#define FSRTL_HPFS_LEGAL 0x02
#define FSRTL_NTFS_LEGAL 0x04
#define FSRTL_WILD_CHARACTER 0x08
#define FSRTL_OLE_LEGAL 0x10

#define DOS_STAR '<'
#define DOS_QM '>'
#define DOS_DOT '"'

#define STATUS_OBJECT_PATH_SYNTAX_BAD_VALUE ((NTSTATUS)0xC000003BL)

static const UCHAR legal_ansi_characters[128] = {
    0x00, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x17, 0x07, 0x18, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x18, 0x16, 0x16, 0x17, 0x07, 0x00,
    0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x04, 0x16, 0x18, 0x16, 0x18, 0x18,
    0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17,
    0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x16, 0x00, 0x16, 0x17, 0x17,
    0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17,
    0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x10, 0x17, 0x17, 0x17,
};

/* a pointer to the table, as drivers built with LEGAL_ANSI_CHARACTER_ARRAY read it. */
const UCHAR *const FsRtlLegalAnsiCharacterArray = legal_ansi_characters;

/*
 * the matching of windows: the expression is a machine whose states are twice the byte offsets into it, plus 3 for
 * the state that skips a star. every character of the name moves the set of live states; the name matches when the
 * last state left is the end of the expression. sixteen states fit on the stack, more come from pool.
 */
#define MATCHES_ARRAY_SIZE 16

typedef struct _NAME_MACHINE {
    const void *Expression; /* WCHAR or CHAR. */
    ULONG ExpressionBytes;
    ULONG Unit; /* bytes of a character of the expression. */
    const WCHAR *Upcase; /* folds characters of the name, and of the expression when it is not upcased. */
    BOOLEAN UpcaseExpression;
} NAME_MACHINE;

static WCHAR expression_char(const NAME_MACHINE *m, ULONG offset)
{
    WCHAR c = m->Unit == 2 ? ((const WCHAR *)m->Expression)[offset / 2] : ((const UCHAR *)m->Expression)[offset];
    return m->UpcaseExpression ? m->Upcase[c] : c;
}

/* name: the characters of the name, one a call, as next_char hands them; count of them in chars. */
static BOOLEAN run_machine(const NAME_MACHINE *m, const WCHAR *name, ULONG chars)
{
    ULONG local[MATCHES_ARRAY_SIZE * 2];
    ULONG *previous = local, *current = local + MATCHES_ARRAY_SIZE, *aux = nullptr;
    ULONG matches = 1, name_index = 0;
    ULONG max_state = (m->ExpressionBytes * 2);
    BOOLEAN finished = FALSE;
    WCHAR name_char = 0;
    previous[0] = 0;
    while (!finished) {
        if (name_index < chars) {
            name_char = name[name_index++];
        } else {
            finished = TRUE;
            if (previous[matches - 1] == max_state)
                break;
        }
        ULONG source = 0, dest = 0, previous_dest = 0;
        while (source < matches) {
            ULONG offset = (previous[source++] + 1) / 2, length = 0;
            for (;;) {
                if (offset == m->ExpressionBytes)
                    break;
                offset += length;
                ULONG state = (offset * 2);
                if (offset == m->ExpressionBytes) {
                    current[dest++] = max_state;
                    break;
                }
                WCHAR c = expression_char(m, offset);
                length = m->Unit;
                if (dest >= MATCHES_ARRAY_SIZE - 2 && !aux) {
                    ULONG room = (m->ExpressionBytes / m->Unit + 1) * 2;
                    aux = ExAllocatePool2(POOL_FLAG_NON_PAGED, room * 2 * sizeof(ULONG), KI_TAG('F', 'S', 'r', 'n'));
                    if (!aux)
                        ExRaiseStatus(STATUS_NO_MEMORY);
                    memcpy(aux, current, MATCHES_ARRAY_SIZE * sizeof(ULONG));
                    memcpy(aux + room, previous, MATCHES_ARRAY_SIZE * sizeof(ULONG));
                    current = aux;
                    previous = aux + room;
                }
                if (c == '*') {
                    current[dest++] = state;
                    current[dest++] = state + 3;
                    continue;
                }
                if (c == DOS_STAR) {
                    BOOLEAN eat_dot = FALSE;
                    if (!finished && name_char == '.')
                        for (ULONG i = name_index; i < chars && !eat_dot; i++)
                            eat_dot = name[i] == '.';
                    if (finished || name_char != '.' || eat_dot)
                        current[dest++] = state;
                    current[dest++] = state + 3;
                    continue;
                }
                state += m->Unit * 2;
                if (c == DOS_QM) {
                    if (finished || name_char == '.')
                        continue;
                    current[dest++] = state;
                    break;
                }
                if (c == DOS_DOT) {
                    if (finished)
                        continue;
                    if (name_char == '.') {
                        current[dest++] = state;
                        break;
                    }
                }
                if (finished)
                    break;
                if (c == '?' || c == (m->Upcase ? m->Upcase[name_char] : name_char))
                    current[dest++] = state;
                break;
            }
            /* states the previous pass already reached are skipped, so a state is never listed twice. */
            if (source < matches && previous_dest < dest) {
                while (previous_dest < dest) {
                    while (source < matches && previous[source] < current[previous_dest])
                        source++;
                    previous_dest++;
                }
            }
        }
        if (!dest) {
            if (aux)
                ExFreePool(aux);
            return FALSE;
        }
        ULONG *swap = previous;
        previous = current;
        current = swap;
        matches = dest;
    }
    BOOLEAN matched = previous[matches - 1] == max_state;
    if (aux)
        ExFreePool(aux);
    return matched;
}

static BOOLEAN is_name_in_expression(PCUNICODE_STRING expression, PCUNICODE_STRING name, BOOLEAN ignore_case,
                                     BOOLEAN upcase_expression, const WCHAR *upcase)
{
    if (!name->Length || !expression->Length)
        return !(name->Length + expression->Length);
    if (expression->Length == 2 && expression->Buffer[0] == '*')
        return TRUE;
    const WCHAR *table = ignore_case ? upcase : nullptr;
    if (expression->Buffer[0] == '*') {
        /* *x without other wildcards: the end of the name is x. */
        UNICODE_STRING tail = {expression->Length - 2, expression->MaximumLength - 2, expression->Buffer + 1};
        if (!FsRtlDoesNameContainWildCards(&tail)) {
            if (name->Length < tail.Length)
                return FALSE;
            const WCHAR *end = name->Buffer + (name->Length - tail.Length) / 2;
            if (!table)
                return !memcmp(tail.Buffer, end, tail.Length);
            for (ULONG i = 0; i < tail.Length / 2U; i++) {
                WCHAR e = upcase_expression ? table[tail.Buffer[i]] : tail.Buffer[i];
                if (table[end[i]] != e)
                    return FALSE;
            }
            return TRUE;
        }
    }
    NAME_MACHINE m = {expression->Buffer, expression->Length, 2, table, table && upcase_expression};
    return run_machine(&m, name->Buffer, name->Length / 2);
}

BOOLEAN NTAPI FsRtlDoesNameContainWildCards(PUNICODE_STRING name)
{
    for (LONG i = (LONG)(name->Length / 2) - 1; i >= 0; i--) {
        WCHAR c = name->Buffer[i];
        if (c == '\\')
            break;
        if (c < 0x40 && (legal_ansi_characters[c] & FSRTL_WILD_CHARACTER))
            return TRUE;
    }
    return FALSE;
}

/* ignoring case without a table upcases the name into pool first and matches it as it is. */
BOOLEAN NTAPI FsRtlIsNameInExpression(PUNICODE_STRING expression, PUNICODE_STRING name, BOOLEAN ignore_case,
                                      PWCH upcase_table)
{
    if (ignore_case && !upcase_table) {
        UNICODE_STRING upper;
        NTSTATUS status = RtlUpcaseUnicodeString(&upper, name, TRUE);
        if (!NT_SUCCESS(status))
            ExRaiseStatus(status);
        BOOLEAN matched = is_name_in_expression(expression, &upper, FALSE, FALSE, nullptr);
        RtlFreeUnicodeString(&upper);
        return matched;
    }
    return is_name_in_expression(expression, name, ignore_case, FALSE, upcase_table);
}

BOOLEAN NTAPI FsRtlIsNameInUnUpcasedExpression(PUNICODE_STRING expression, PUNICODE_STRING name, BOOLEAN ignore_case,
                                               PWCH upcase_table)
{
    if (ignore_case && !upcase_table) {
        UNICODE_STRING upper_name, upper_expression;
        NTSTATUS status = RtlUpcaseUnicodeString(&upper_name, name, TRUE);
        if (!NT_SUCCESS(status))
            ExRaiseStatus(status);
        status = RtlUpcaseUnicodeString(&upper_expression, expression, TRUE);
        if (!NT_SUCCESS(status)) {
            RtlFreeUnicodeString(&upper_name);
            ExRaiseStatus(status);
        }
        BOOLEAN matched = is_name_in_expression(&upper_expression, &upper_name, FALSE, TRUE, nullptr);
        RtlFreeUnicodeString(&upper_name);
        RtlFreeUnicodeString(&upper_expression);
        return matched;
    }
    return is_name_in_expression(expression, name, ignore_case, TRUE, upcase_table);
}

BOOLEAN NTAPI FsRtlAreNamesEqual(PCUNICODE_STRING a, PCUNICODE_STRING b, BOOLEAN ignore_case, PCWCH upcase_table)
{
    if (a->Length != b->Length)
        return FALSE;
    if (ignore_case && upcase_table) {
        for (ULONG i = 0; i < a->Length / 2U; i++)
            if (upcase_table[a->Buffer[i]] != upcase_table[b->Buffer[i]])
                return FALSE;
        return TRUE;
    }
    if (!ignore_case)
        return !memcmp(a->Buffer, b->Buffer, a->Length);
    UNICODE_STRING upper_a, upper_b;
    NTSTATUS status = RtlUpcaseUnicodeString(&upper_a, a, TRUE);
    if (!NT_SUCCESS(status))
        ExRaiseStatus(status);
    status = RtlUpcaseUnicodeString(&upper_b, b, TRUE);
    if (!NT_SUCCESS(status)) {
        RtlFreeUnicodeString(&upper_a);
        ExRaiseStatus(status);
    }
    BOOLEAN equal = !memcmp(upper_a.Buffer, upper_b.Buffer, a->Length);
    RtlFreeUnicodeString(&upper_a);
    RtlFreeUnicodeString(&upper_b);
    return equal;
}

void NTAPI FsRtlDissectName(UNICODE_STRING path, PUNICODE_STRING first, PUNICODE_STRING remaining)
{
    first->Length = first->MaximumLength = 0;
    first->Buffer = nullptr;
    remaining->Length = remaining->MaximumLength = 0;
    remaining->Buffer = nullptr;
    ULONG chars = path.Length / 2;
    if (!chars)
        return;
    ULONG skip = path.Buffer[0] == '\\', i = skip;
    while (i < chars && path.Buffer[i] != '\\')
        i++;
    first->Length = first->MaximumLength = (USHORT)((i - skip) * 2);
    first->Buffer = path.Buffer + skip;
    if (i < chars) {
        remaining->Length = remaining->MaximumLength = (USHORT)((chars - i - 1) * 2);
        remaining->Buffer = path.Buffer + i + 1;
    }
}

/*
 * folds . and .. components of a path in place, drops doubled backslashes and clears what is left after the new end.
 * a path that climbs above its root is a bad path.
 */
NTSTATUS NTAPI FsRtlRemoveDotsFromPath(PWSTR s, USHORT path_length, USHORT *new_length)
{
    LONG chars = path_length / 2, out = 0;
    if (chars == 2 && s[0] == '.' && s[1] == '.')
        return STATUS_OBJECT_PATH_SYNTAX_BAD_VALUE;
    if (chars >= 3) {
        BOOLEAN rooted_up = chars == 3 && s[0] == '\\' && s[1] == '.' && s[2] == '.';
        BOOLEAN leading_up = s[0] == '.' && s[1] == '.' && s[2] == '\\';
        if (rooted_up || (!(chars == 3 && s[0] == '\\') && leading_up))
            return STATUS_OBJECT_PATH_SYNTAX_BAD_VALUE;
    }
    LONG i = 0;
    while (i < chars) {
        if (i == 0) {
            s[out++] = s[0];
            i++;
            continue;
        }
        LONG last = chars - 1;
        if (i < last && s[i] == '\\' && s[i + 1] == '\\') {
            i++;
            continue;
        }
        if (s[i] != '.') {
            s[out++] = s[i++];
            continue;
        }
        if (i == last) {
            if (s[i - 1] == '\\') {
                if (out > 1)
                    out--;
                i++;
                continue;
            }
            s[out++] = '.';
            i++;
            continue;
        }
        WCHAR next = s[i + 1];
        if (next == '\\' && s[i - 1] == '\\') {
            i += 2;
            continue;
        }
        if (next != '.' || s[i - 1] != '\\' || (i != chars - 2 && s[i + 2] != '\\')) {
            s[out++] = '.';
            i++;
            continue;
        }
        /* a .. component: back to the backslash before the last name written. */
        out -= 2;
        while (out > 0 && s[out] != '\\')
            out--;
        if (out < 0 || s[out] != '\\')
            return STATUS_OBJECT_PATH_SYNTAX_BAD_VALUE;
        if (out == 0)
            out = i == chars - 2;
        i += 2;
    }
    *new_length = (USHORT)(out * 2);
    for (LONG k = out; k < chars; k++)
        s[k] = 0;
    return STATUS_SUCCESS;
}
