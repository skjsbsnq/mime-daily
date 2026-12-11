/*
 * RTL AVL generic table and wildcard expression matching (Rtl*GenericTableAvl, RtlIsNameInExpression).
 */
#include "ntdll_private.h"

/* ------------------------------------------------------------------ RtlIsNameInExpression */

static WCHAR upcase_char(WCHAR c, PWCH table)
{
    if (table)
        return table[c];
    return RtlUpcaseUnicodeChar(c);
}

NTDLL_EXPORT BOOLEAN NTAPI RtlIsNameInExpression(PCUNICODE_STRING expression, PCUNICODE_STRING name,
                                                 BOOLEAN ignore_case, PWCH upcase_table)
{
    if (!expression || !name)
        return FALSE;
    const WCHAR *pat = expression->Buffer;
    const WCHAR *str = name->Buffer;
    ULONG plen = expression->Length / sizeof(WCHAR);
    ULONG nlen = name->Length / sizeof(WCHAR);
    if (!plen)
        return nlen == 0;
    if (plen == 1 && pat[0] == L'*')
        return TRUE;
    ULONG p = 0, n = 0, star_p = (ULONG)-1, star_n = 0;
    while (n < nlen) {
        if (p < plen) {
            WCHAR c = pat[p];
            if (c == L'*' || c == L'<') {
                star_p = p++;
                star_n = n;
                continue;
            }
            WCHAR sc = ignore_case ? upcase_char(str[n], upcase_table) : str[n];
            WCHAR pc = ignore_case ? upcase_char(c, upcase_table) : c;
            if (c == L'?' || c == L'>' || (c == L'"' && str[n] == L'.') || pc == sc) {
                p++;
                n++;
                continue;
            }
        }
        if (star_p != (ULONG)-1) {
            p = star_p + 1;
            n = ++star_n;
            continue;
        }
        return FALSE;
    }
    while (p < plen && (pat[p] == L'*' || pat[p] == L'<' || pat[p] == L'>' || pat[p] == L'"' ||
                        (pat[p] == L'.' && p + 1 < plen && (pat[p + 1] == L'*' || pat[p + 1] == L'<'))))
        p++;
    return p == plen;
}

#define MIME_RTL_AVL_API NTDLL_EXPORT
#include "../rtl/avl.inc"
