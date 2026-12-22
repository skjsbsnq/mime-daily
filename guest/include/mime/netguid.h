#ifndef MIME_NETGUID_H
#define MIME_NETGUID_H

#include <mime/nt.h>

static inline void MimeNetGuid(GUID *guid, const char *kind, const char *name)
{
  ULONG64 h[2] = {0xCBF29CE484222325ull, 0x84222325CBF29CE4ull};
  for (int k = 0; k < 2; k++) {
    for (const char *p = kind; *p; p++)
      h[k] = (h[k] ^ (UCHAR)*p) * 0x100000001B3ull;
    for (const char *p = name; *p; p++)
      h[k] = (h[k] ^ (UCHAR)*p) * (k ? 0x100000001B3ull : 0x1000193ull);
    h[k] ^= h[k] >> 29;
    h[k] *= 0xBF58476D1CE4E5B9ull;
    h[k] ^= h[k] >> 32;
  }
  UCHAR b[16];
  memcpy(b, h, 16);
  b[6] = (UCHAR)((b[6] & 0x0F) | 0x40);
  b[8] = (UCHAR)((b[8] & 0x3F) | 0x80);
  memcpy(guid, b, 16);
}

static inline void MimeNetGuidString(char out[39], const GUID *g)
{
  _snprintf(out, 39, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
            (unsigned long)g->Data1, g->Data2, g->Data3, g->Data4[0],
            g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4],
            g->Data4[5], g->Data4[6], g->Data4[7]);
}

#endif
