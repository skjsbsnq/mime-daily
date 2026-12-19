/* Host check: DNS record clone/pack follows the strings pointer, not only DNS_TYPE_TXT. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIME_HOST_TEST 1
#include <mime/win32/winbase.h>
#include "dns_private.h"
#include "../../guest/dnsapi/dnsrecord.c"

void * __cdecl HeapAlloc(HANDLE heap, DWORD flags, SIZE_T size)
{
    (void)heap;
    return flags & HEAP_ZERO_MEMORY ? calloc(1, size ? size : 1) : malloc(size ? size : 1);
}
BOOL __cdecl HeapFree(HANDLE heap, DWORD flags, void *memory)
{
    (void)heap; (void)flags;
    free(memory);
    return TRUE;
}
HANDLE __cdecl GetProcessHeap(void) { return (HANDLE)(uintptr_t)1; }
int __cdecl MultiByteToWideChar(unsigned int cp, DWORD flags, const char *s, int n, WCHAR *out, int cap)
{
    (void)cp; (void)flags;
    int len = n < 0 ? (int)strlen(s) + 1 : n;
    if (out && cap > 0) {
        int k = len < cap ? len : cap;
        for (int i = 0; i < k; i++) out[i] = (WCHAR)(unsigned char)s[i];
    }
    return len;
}
int __cdecl WideCharToMultiByte(unsigned int cp, DWORD flags, const WCHAR *s, int n, char *out, int cap,
                                const char *def, BOOL *used)
{
    (void)cp; (void)flags; (void)def; (void)used;
    int len = n;
    if (len < 0) {
        len = 1;
        while (s[len - 1]) len++;
    }
    if (out && cap > 0) {
        int k = len < cap ? len : cap;
        for (int i = 0; i < k; i++) out[i] = (char)(s[i] & 0xFF);
    }
    return len;
}

int main(void)
{
    DNS_RR *rr = DnsRrNew("h.example", 13 /* HINFO */, 60, 1);
    assert(rr);
    rr->strings = DnsAllocate(2 * sizeof(char *));
    rr->strings[0] = DnsDuplicate("cpu");
    rr->strings[1] = DnsDuplicate("os");
    rr->count = 2;
    DNS_RR *copy = DnsRrClone(rr);
    assert(copy && copy->strings && copy->count == 2 && !strcmp(copy->strings[1], "os"));
    assert(copy->strings != rr->strings && copy->strings[1] != rr->strings[1]);
    BYTE buffer[512];
    DWORD size = DnsRrPack(copy, buffer, sizeof(buffer));
    assert(size > 8 && size <= sizeof(buffer));
    BOOL ok = FALSE;
    DNS_RR *back = DnsRrUnpack(buffer, size, &ok);
    assert(ok && back && back->strings && back->count == 2 && !strcmp(back->strings[0], "cpu"));
    DnsRrFree(back);
    DnsRrFree(copy);
    DnsRrFree(rr);
    puts("b1-dnsrecord-host: PASS (strings flag clone/pack/unpack for HINFO)");
    return 0;
}
