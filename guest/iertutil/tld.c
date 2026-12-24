#include "iertutil_private.h"
#include "iertutil_tld.h"

/* a utf-8 name of the list against a name of the caller, by their code points. */
static int compare(const char *list, const WCHAR *name)
{
    const unsigned char *c = (const unsigned char *)list;
    for (;; name++) {
        DWORD point = *c;
        if (point >= 0xE0) {
            point = ((point & 0x0F) << 12) | ((c[1] & 0x3F) << 6) | (c[2] & 0x3F);
            c += 3;
        } else if (point >= 0xC0) {
            point = ((point & 0x1F) << 6) | (c[1] & 0x3F);
            c += 2;
        } else
            c++;
        if (point != *name)
            return point < *name ? -1 : 1;
        if (!point)
            return 0;
    }
}

static BOOL listed(const char *const *list, SIZE_T count, const WCHAR *name)
{
    SIZE_T low = 0, high = count;
    while (low < high) {
        SIZE_T middle = (low + high) / 2;
        int order = compare(list[middle], name);
        if (!order)
            return TRUE;
        if (order < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return FALSE;
}

#define LISTED(list, name) listed(list, sizeof(list) / sizeof(list[0]), name)

HRESULT WINAPI IeInternetIsSuffixTld(const WCHAR *name, DWORD *suffix)
{
  if (suffix) {
    *suffix = 0;
  }

  if (!name || !*name || !suffix) {
    return ERROR_INVALID_PARAMETER;
  }

  const WCHAR *dot = wcschr(name, L'.');
  BOOL result;
  if (!dot) {
    result = TRUE;
  }
  else if (LISTED(g_ie_tld_exceptions, name)) {
    result = FALSE;
  }
  else {
    result = LISTED(g_ie_tld_wildcards, dot + 1) ||
             LISTED(g_ie_tld_rules, name);
  }

  *suffix = result;
  return S_OK;
}

HRESULT WINAPI IeInternetIsPublicSuffix(const WCHAR *name, DWORD *is_tld)
{
  if (is_tld) {
    *is_tld = 0;
  }

  if (!name || !*name || !is_tld) {
    return ERROR_INVALID_PARAMETER;
  }

  if (LISTED(g_ie_tld_exceptions, name)) {
    *is_tld = FALSE;
    return S_OK;
  }

  const WCHAR *dot = wcschr(name, L'.');
  if (dot && LISTED(g_ie_tld_wildcards, dot + 1)) {
    *is_tld = TRUE;
    return S_OK;
  }

  *is_tld = LISTED(g_ie_tld_rules, name);
  return S_OK;
}

HRESULT IeFindDomainInHost(
  const WCHAR *host,
  DWORD host_len,
  const WCHAR **out_domain,
  DWORD *out_len
) {
  if (!out_domain || !out_len) {
    return E_POINTER;
  }

  *out_domain = nullptr;
  *out_len = 0;

  if (!host || !host_len) {
    return S_FALSE;
  }

  DWORD trimmed = host_len;
  while (trimmed > 0 && host[trimmed - 1] == L'.') {
    trimmed--;
  }

  if (!trimmed || host[0] == L'[') {
    return S_FALSE;
  }

  BOOL all_ipv4 = TRUE;
  BOOL has_dot = FALSE;
  for (DWORD i = 0; i < trimmed; i++) {
    WCHAR c = host[i];
    if (c == L'.') {
      has_dot = TRUE;
    }
    else if (c < L'0' || c > L'9') {
      all_ipv4 = FALSE;
    }
  }

  if (!has_dot || all_ipv4) {
    return S_FALSE;
  }

  WCHAR stack_buf[260];
  WCHAR *lower = stack_buf;
  if (trimmed >= RTL_NUMBER_OF(stack_buf)) {
    lower = HeapAlloc(GetProcessHeap(), 0, (trimmed + 1) * sizeof(WCHAR));
    if (!lower) {
      return E_OUTOFMEMORY;
    }
  }

  for (DWORD i = 0; i < trimmed; i++) {
    WCHAR c = host[i];
    lower[i] = (c >= L'A' && c <= L'Z') ? (WCHAR)(c + 32) : c;
  }
  lower[trimmed] = 0;

  DWORD label_starts[128];
  DWORD label_count = 0;
  label_starts[label_count++] = 0;
  for (DWORD i = 0; i < trimmed && label_count < 128; i++) {
    if (lower[i] == L'.' && i + 1 < trimmed) {
      label_starts[label_count++] = i + 1;
    }
  }

  if (label_count < 2) {
    if (lower != stack_buf) {
      HeapFree(GetProcessHeap(), 0, lower);
    }
    return S_FALSE;
  }

  DWORD suffix_idx = label_count - 1;
  for (DWORD i = 0; i < label_count; i++) {
    const WCHAR *cand = lower + label_starts[i];
    if (LISTED(g_ie_tld_exceptions, cand)) {
      suffix_idx = i + 1;
      break;
    }
    if (LISTED(g_ie_tld_rules, cand)) {
      suffix_idx = i;
      break;
    }
    if (i + 1 < label_count &&
        LISTED(g_ie_tld_wildcards, lower + label_starts[i + 1])) {
      suffix_idx = i;
      break;
    }
  }

  if (lower != stack_buf) {
    HeapFree(GetProcessHeap(), 0, lower);
  }

  if (suffix_idx == 0) {
    return S_FALSE;
  }

  DWORD start = label_starts[suffix_idx - 1];
  *out_domain = host + start;
  *out_len = trimmed - start;
  return S_OK;
}
