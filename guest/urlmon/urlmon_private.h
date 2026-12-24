#pragma once
#ifndef MIME_BUILD_URLMON
#define MIME_BUILD_URLMON
#endif
#include <mime/win32/urlmon.h>
#include <mime/win32/wininet.h>
#include <mime/win32/shlwapi.h>
#include <mime/win32/winnls.h>
#include <mime/win32/winuser.h>

void *UrlAlloc(SIZE_T size);
void *UrlAllocZero(SIZE_T size);
void *UrlRealloc(void *memory, SIZE_T size);
void UrlFree(void *memory);
PWSTR UrlDuplicate(LPCWSTR text);
PWSTR UrlDuplicateN(LPCWSTR text, DWORD length);
PWSTR UrlWiden(LPCSTR text);
/* in the ANSI code page. */
const char *UrlUserAgent(void);

/* download.c */
/* a growable memory stream, read from the start and written at the end. */
IStream *UrlCreateDataStream(void);
HRESULT UrlStreamAppend(IStream *stream, const void *data, DWORD size);

enum { URL_SINK_FILE, URL_SINK_STREAM, URL_SINK_PUSH, URL_SINK_CACHE };

/* binds synchronously into the sink kind names, reporting to callback. */
HRESULT UrlDownload(LPCWSTR url, DWORD kind, DWORD bindf, IBindStatusCallback *callback, LPCWSTR file,
                    IStream **stream, PWSTR cache_file, DWORD cache_length);

/* moniker.c */
IBindStatusCallback *UrlBoundCallback(IBindCtx *context);
IEnumFORMATETC *UrlBoundFormatEnumerator(IBindCtx *context);

/* zone.c */
DWORD UrlZoneOf(LPCWSTR url);
HRESULT UrlMapUrlToZone(LPCWSTR url, DWORD *zone);
HRESULT UrlFeatureControl(DWORD feature, DWORD flags, BOOL set, BOOL enable);
void UrlFeatureNotifyChange(void);

/* uri.c */
BOOL UrlSchemeDefaultPort(DWORD scheme, DWORD *port);

/* main.c */
HWND UrlThreadNotifyHwnd(void);

static inline LPWSTR url_widen_stack(LPCSTR src, WCHAR *buf, DWORD cap)
{
  if (!src) {
    return nullptr;
  }

  int n = MultiByteToWideChar(CP_ACP, 0, src, -1, buf, (int)cap);
  if (n > 0) {
    return buf;
  }

  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return nullptr;
  }

  return UrlWiden(src);
}

static inline void url_widen_free(LPWSTR str, WCHAR *buf)
{
  if (str && str != buf) {
    UrlFree(str);
  }
}
