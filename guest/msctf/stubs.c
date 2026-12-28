/*
 * stateless msctf.dll entry points: input scopes, which the host's input method ignores, and the language bar and
 * ctfmon helpers, which mime does not have.
 */
#include "msctf_private.h"
#include <mime/win32/imm.h>

static volatile LONG g_tf_server_registered;
static volatile LONG g_tf_system_init_count;

HRESULT WINAPI DllRegisterServer(void)
{
  InterlockedExchange(&g_tf_server_registered, 1);
  return S_OK;
}

HRESULT WINAPI DllUnregisterServer(void)
{
  InterlockedExchange(&g_tf_server_registered, 0);
  return S_OK;
}

HRESULT WINAPI SetInputScope(HWND hwnd, INT scope)
{
    return IsWindow(hwnd) ? S_OK : E_INVALIDARG;
}

HRESULT WINAPI SetInputScopes(HWND hwnd, const INT *scopes, UINT count, WCHAR **phrases, UINT phrase_count,
                              WCHAR *regexp, WCHAR *srgs)
{
    if (!IsWindow(hwnd) || (count && !scopes))
        return E_INVALIDARG;
    return S_OK;
}

HRESULT WINAPI SetInputScopeXML(HWND hwnd, WCHAR *xml)
{
    return IsWindow(hwnd) ? S_OK : E_INVALIDARG;
}

HRESULT WINAPI TF_CreateLangBarMgr(void **lang_bar_mgr)
{
    if (!lang_bar_mgr)
        return E_INVALIDARG;
    *lang_bar_mgr = nullptr;
    return E_NOTIMPL;
}

HRESULT WINAPI TF_CreateLangBarItemMgr(void **item_mgr)
{
    if (!item_mgr)
        return E_INVALIDARG;
    *item_mgr = nullptr;
    return E_NOTIMPL;
}

HRESULT WINAPI TF_InitSystem(void)
{
  InterlockedIncrement(&g_tf_system_init_count);
  return S_OK;
}

HRESULT WINAPI TF_UninitSystem(void)
{
  LONG prev = InterlockedCompareExchange(&g_tf_system_init_count, 0, 0);
  if (prev > 0) {
    InterlockedDecrement(&g_tf_system_init_count);
  }

  return S_OK;
}

BOOL WINAPI TF_IsCtfmonRunning(void)
{
  return InterlockedCompareExchange(&g_tf_system_init_count, 0, 0) > 0
           ? TRUE
           : FALSE;
}

BOOL WINAPI TF_IsLanguageBarEnabled(void)
{
  return InterlockedCompareExchange(&g_tf_system_init_count, 0, 0) > 0
           ? TRUE
           : FALSE;
}

typedef struct CTF_IME_INFO {
  DWORD dwPrivateDataSize;
  DWORD fdwProperty;
  DWORD fdwConversionCaps;
  DWORD fdwSentenceCaps;
  DWORD fdwUICaps;
  DWORD fdwSCSCaps;
  DWORD fdwSelectCaps;
} CTF_IME_INFO;

typedef struct CTF_HIMC_NODE {
  struct CTF_HIMC_NODE *Next;
  HANDLE Himc;
  HWND FocusHwnd;
  HKL Layout;
  ITfDocumentMgr *DocMgr;
  BOOL Active;
  BOOL Focused;
  BOOL Selected;
} CTF_HIMC_NODE;

static SRWLOCK g_ime_lock = SRWLOCK_INIT;
static CTF_HIMC_NODE *g_ime_contexts;
static HKL g_remote_hkl;

static CTF_HIMC_NODE *ime_find_locked(HANDLE himc)
{
  for (CTF_HIMC_NODE *n = g_ime_contexts; n; n = n->Next) {
    if (n->Himc == himc) {
      return n;
    }
  }
  return nullptr;
}

static CTF_HIMC_NODE *ime_ensure_locked(HANDLE himc)
{
  CTF_HIMC_NODE *n = ime_find_locked(himc);
  if (n) {
    return n;
  }
  n = CtfAlloc(sizeof(*n));
  if (!n) {
    return nullptr;
  }
  n->Himc = himc;
  n->Layout = GetKeyboardLayout(0);
  n->Next = g_ime_contexts;
  g_ime_contexts = n;
  return n;
}

/* TmCurrent is borrowed. Only a manager created by the IME belongs to this pair. */
static volatile LONG g_ime_tls = -1;

TFAPI HRESULT WINAPI CtfImeCreateThreadMgr(BOOL is_console, BOOL is_uac)
{
  if (TmCurrent())
    return S_OK;
  DWORD index = (DWORD)InterlockedCompareExchange(&g_ime_tls, -1, -1);
  if (index == TLS_OUT_OF_INDEXES) {
    index = TlsAlloc();
    if (index == TLS_OUT_OF_INDEXES)
      return E_OUTOFMEMORY;
    LONG prev = InterlockedCompareExchange(&g_ime_tls, (LONG)index, -1);
    if (prev != -1) {
      TlsFree(index);
      index = (DWORD)prev;
    }
  }
  ITfThreadMgr *tm = nullptr;
  HRESULT hr = TF_CreateThreadMgr(&tm);
  if (FAILED(hr))
    return hr;
  if (!TmCurrent()) {
    tm->lpVtbl->Release(tm);
    return E_OUTOFMEMORY;
  }
  TfClientId cid = 0;
  hr = tm->lpVtbl->Activate(tm, &cid);
  if (SUCCEEDED(hr)) {
    if (TlsSetValue(index, tm))
      return hr;
    tm->lpVtbl->Deactivate(tm);
    hr = E_OUTOFMEMORY;
  }
  tm->lpVtbl->Release(tm);
  return hr;
}

TFAPI HRESULT WINAPI CtfImeDestroyThreadMgr(void)
{
  DWORD index = (DWORD)InterlockedCompareExchange(&g_ime_tls, -1, -1);
  ITfThreadMgr *tm = index != TLS_OUT_OF_INDEXES ? TlsGetValue(index) : nullptr;
  if (!tm)
    return TmCurrent() ? S_OK : E_UNEXPECTED;
  if (!TlsSetValue(index, nullptr))
    return E_UNEXPECTED;
  HRESULT hr = tm->lpVtbl->Deactivate(tm);
  tm->lpVtbl->Release(tm);
  return hr;
}

TFAPI BOOL WINAPI CtfImeInquireExW(
  CTF_IME_INFO *info, LPWSTR ui_class, DWORD flags, HKL hkl)
{
  if (!info || !ui_class) {
    return FALSE;
  }
  memset(info, 0, sizeof(*info));
  info->fdwProperty = 0x00080000u | 0x00010000u;
  info->fdwConversionCaps = 0x0001u;
  info->fdwUICaps = 0x0001u;
  info->fdwSCSCaps = 0x0001u | 0x0002u;
  info->fdwSelectCaps = 0x0001u | 0x0002u;
  wcscpy(ui_class, L"MSCTFIME UI");
  return TRUE;
}

TFAPI BOOL WINAPI CtfImeInquire(
  CTF_IME_INFO *info, LPWSTR ui_class, LPCWSTR reg_key)
{
  return CtfImeInquireExW(info, ui_class, 0, GetKeyboardLayout(0));
}

TFAPI HRESULT WINAPI CtfImeCreateInputContext(HANDLE himc)
{
  if (!himc) {
    return E_INVALIDARG;
  }

  ITfDocumentMgr *doc = nullptr;
  ITfThreadMgr *tm = nullptr;
  if (SUCCEEDED(TF_GetThreadMgr(&tm)) && tm) {
    tm->lpVtbl->CreateDocumentMgr(tm, &doc);
    tm->lpVtbl->Release(tm);
  }

  AcquireSRWLockExclusive(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_ensure_locked(himc);
  if (node && doc) {
    if (node->DocMgr) {
      node->DocMgr->lpVtbl->Release(node->DocMgr);
    }
    node->DocMgr = doc;
    doc = nullptr;
  }
  ReleaseSRWLockExclusive(&g_ime_lock);

  if (doc) {
    doc->lpVtbl->Release(doc);
  }
  return node ? S_OK : E_OUTOFMEMORY;
}

TFAPI HRESULT WINAPI CtfImeDestroyInputContext(HANDLE himc)
{
  if (!himc) {
    return E_INVALIDARG;
  }

  CTF_HIMC_NODE *removed = nullptr;
  AcquireSRWLockExclusive(&g_ime_lock);
  for (CTF_HIMC_NODE **p = &g_ime_contexts; *p; p = &(*p)->Next) {
    if ((*p)->Himc == himc) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_ime_lock);

  if (removed) {
    if (removed->DocMgr) {
      removed->DocMgr->lpVtbl->Release(removed->DocMgr);
    }
    CtfFree(removed);
  }
  return S_OK;
}

TFAPI HRESULT WINAPI CtfImeAssociateFocus(
  HANDLE himc, BOOL focus, HWND hwnd)
{
  ITfDocumentMgr *doc = nullptr;
  AcquireSRWLockExclusive(&g_ime_lock);
  CTF_HIMC_NODE *node = himc ? ime_ensure_locked(himc) : nullptr;
  if (node) {
    node->FocusHwnd = focus ? hwnd : nullptr;
    node->Focused = focus ? TRUE : FALSE;
    if (focus && node->DocMgr) {
      doc = node->DocMgr;
      doc->lpVtbl->AddRef(doc);
    }
  }
  ReleaseSRWLockExclusive(&g_ime_lock);

  ITfThreadMgr *tm = nullptr;
  if (SUCCEEDED(TF_GetThreadMgr(&tm)) && tm) {
    tm->lpVtbl->SetFocus(tm, focus ? doc : nullptr);
    tm->lpVtbl->Release(tm);
  }
  if (doc) {
    doc->lpVtbl->Release(doc);
  }
  return S_OK;
}

TFAPI BOOL WINAPI CtfImeSetFocus(HANDLE himc, BOOL focus)
{
  return SUCCEEDED(CtfImeAssociateFocus(himc, focus, nullptr));
}

TFAPI BOOL WINAPI CtfImeSetActiveContext(HANDLE himc, BOOL active)
{
  if (!himc) {
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_ensure_locked(himc);
  if (node) {
    node->Active = active ? TRUE : FALSE;
  }
  ReleaseSRWLockExclusive(&g_ime_lock);
  return node != nullptr;
}

TFAPI BOOL WINAPI CtfImeSelectEx(HANDLE himc, BOOL select, HKL hkl)
{
  if (!himc) {
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_ensure_locked(himc);
  if (node) {
    node->Selected = select ? TRUE : FALSE;
    if (hkl) {
      node->Layout = hkl;
    }
  }
  ReleaseSRWLockExclusive(&g_ime_lock);
  return node != nullptr;
}

TFAPI BOOL WINAPI CtfImeSelect(HANDLE himc, BOOL select)
{
  return CtfImeSelectEx(himc, select, GetKeyboardLayout(0));
}

TFAPI BOOL WINAPI CtfImeDestroy(UINT reserved)
{
  return reserved == 0;
}

TFAPI LRESULT WINAPI CtfImeDispatchDefImeMessage(
  HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

typedef struct CTF_TRANSMSG {
  UINT message;
  WPARAM wParam;
  LPARAM lParam;
} CTF_TRANSMSG;

typedef struct CTF_TRANSMSGLIST {
  UINT uMsgCount;
  CTF_TRANSMSG TransMsg[1];
} CTF_TRANSMSGLIST;

static BOOL ctf_is_ime_control_key(UINT vkey)
{
  switch (vkey) {
    case 0x15u: /* VK_KANA / VK_HANGEUL */
    case 0x16u: /* VK_IME_ON */
    case 0x17u: /* VK_JUNJA */
    case 0x18u: /* VK_FINAL */
    case 0x19u: /* VK_KANJI / VK_HANJA */
    case 0x1Au: /* VK_IME_OFF */
    case 0x1Cu: /* VK_CONVERT */
    case 0x1Du: /* VK_NONCONVERT */
    case 0x1Eu: /* VK_ACCEPT */
    case 0x1Fu: /* VK_MODECHANGE */
      return TRUE;
    default:
      return FALSE;
  }
}

static BOOL ctf_query_keystroke_mgr(ITfKeystrokeMgr **out_mgr)
{
  *out_mgr = nullptr;
  ITfThreadMgr *tm = nullptr;
  if (FAILED(TF_GetThreadMgr(&tm)) || !tm) {
    return FALSE;
  }

  HRESULT hr = tm->lpVtbl->QueryInterface(
    tm, &IID_ITfKeystrokeMgr, (void **)out_mgr);
  tm->lpVtbl->Release(tm);
  return SUCCEEDED(hr) && *out_mgr != nullptr;
}

TFAPI BOOL WINAPI CtfImeProcessKey(
  HANDLE himc, UINT vkey, LPARAM lparam, const BYTE *key_state)
{
  if (!himc || !key_state) {
    return FALSE;
  }

  BOOL active = FALSE;
  BOOL focused = FALSE;
  AcquireSRWLockShared(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_find_locked(himc);
  if (node) {
    active = node->Active;
    focused = node->Focused;
  }
  ReleaseSRWLockShared(&g_ime_lock);

  BOOL key_up = (lparam & (LPARAM)0x80000000u) != 0;
  BOOL eaten = FALSE;
  ITfKeystrokeMgr *km = nullptr;
  if (ctf_query_keystroke_mgr(&km)) {
    HRESULT hr = key_up
                   ? km->lpVtbl->TestKeyUp(km, vkey, lparam, &eaten)
                   : km->lpVtbl->TestKeyDown(km, vkey, lparam, &eaten);
    km->lpVtbl->Release(km);
    if (SUCCEEDED(hr) && eaten) {
      return TRUE;
    }
  }

  if (active && focused && !key_up && ctf_is_ime_control_key(vkey)) {
    return TRUE;
  }

  return FALSE;
}

TFAPI UINT WINAPI CtfImeToAsciiEx(
  UINT vkey, UINT scancode, const BYTE *key_state, PVOID trans_buf,
  UINT flags, HANDLE himc)
{
  if (!himc || !key_state || !trans_buf) {
    return 0;
  }

  CTF_TRANSMSGLIST *list = (CTF_TRANSMSGLIST *)trans_buf;
  UINT max_msgs = list->uMsgCount;
  if (!max_msgs) {
    return 0;
  }

  BOOL active = FALSE;
  HKL hkl = nullptr;
  AcquireSRWLockShared(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_find_locked(himc);
  if (node) {
    active = node->Active;
    hkl = node->Layout;
  }
  ReleaseSRWLockShared(&g_ime_lock);

  if (!hkl) {
    hkl = GetKeyboardLayout(0);
  }

  BOOL key_up = (scancode & 0x8000u) != 0;
  LPARAM lparam = (LPARAM)((scancode & 0xFFu) << 16) | 1;
  if (key_up) {
    lparam |= (LPARAM)0xC0000000u;
  }

  BOOL eaten = FALSE;
  ITfKeystrokeMgr *km = nullptr;
  if (ctf_query_keystroke_mgr(&km)) {
    if (key_up) {
      km->lpVtbl->KeyUp(km, vkey, lparam, &eaten);
    }
    else {
      km->lpVtbl->KeyDown(km, vkey, lparam, &eaten);
    }
    km->lpVtbl->Release(km);
  }

  if (key_up || (!active && !eaten)) {
    return 0;
  }

  WCHAR chars[4];
  int count = ToUnicodeEx(vkey, scancode & 0xFFu, key_state, chars, 4,
                          flags & 1u, hkl);
  if (count <= 0) {
    return 0;
  }

  UINT out = 0;
  for (int i = 0; i < count && out < max_msgs; i++) {
    list->TransMsg[out].message = WM_IME_CHAR;
    list->TransMsg[out].wParam = (WPARAM)chars[i];
    list->TransMsg[out].lParam = 1;
    out++;
  }
  return out;
}

TFAPI BOOL WINAPI CtfImeProcessCicHotkey(
  HANDLE himc, UINT vkey, LPARAM lparam)
{
  if (!himc) {
    return FALSE;
  }

  BOOL key_up = (lparam & (LPARAM)0x80000000u) != 0;
  BOOL eaten = FALSE;
  ITfKeystrokeMgr *km = nullptr;
  if (ctf_query_keystroke_mgr(&km)) {
    HRESULT hr = key_up
                   ? km->lpVtbl->TestKeyUp(km, vkey, lparam, &eaten)
                   : km->lpVtbl->TestKeyDown(km, vkey, lparam, &eaten);
    km->lpVtbl->Release(km);
    if (SUCCEEDED(hr) && eaten) {
      return TRUE;
    }
  }

  if (key_up) {
    return FALSE;
  }

  BOOL is_toggle = (vkey == 0x15u || vkey == 0x19u || vkey == 0x16u ||
                    vkey == 0x1Au);
  if (!is_toggle && vkey == 0xC0u && (GetKeyState(VK_MENU) & 0x8000)) {
    is_toggle = TRUE;
  }
  if (!is_toggle) {
    return FALSE;
  }

  AcquireSRWLockExclusive(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_find_locked(himc);
  if (node) {
    if (vkey == 0x16u) {
      node->Active = TRUE;
    }
    else if (vkey == 0x1Au) {
      node->Active = FALSE;
    }
    else {
      node->Active = !node->Active;
    }
  }
  ReleaseSRWLockExclusive(&g_ime_lock);
  return node != nullptr;
}

TFAPI BOOL WINAPI CtfNotifyIME(
  HANDLE himc, DWORD action, DWORD index, DWORD value)
{
  if (!himc) {
    return FALSE;
  }
  return TRUE;
}

TFAPI BOOL WINAPI CtfImeConfigure(
  HKL hkl, HWND hwnd, DWORD mode, LPVOID data)
{
  if (mode == 1 || mode == 2 || mode == 3) {
    return TRUE;
  }
  return FALSE;
}

static DWORD ctf_build_conversion_list(
  LPCWSTR src, PVOID dst, DWORD buf_len, UINT flag);

TFAPI DWORD WINAPI CtfImeConversionList(
  HANDLE himc, LPCWSTR src, PVOID dst, DWORD buf_len, UINT flag)
{
  if (!himc || !src || !*src) {
    return 0;
  }

  AcquireSRWLockShared(&g_ime_lock);
  CTF_HIMC_NODE *node = ime_find_locked(himc);
  ReleaseSRWLockShared(&g_ime_lock);
  (void)node;

  return ctf_build_conversion_list(src, dst, buf_len, flag);
}

TFAPI LRESULT WINAPI CtfImeEscapeEx(
  HANDLE himc, UINT escape, LPVOID data, HKL hkl)
{
  if (escape == 0x1006u && data) {
    wcscpy((LPWSTR)data, L"MSCTFIME");
    return (LRESULT)wcslen(L"MSCTFIME");
  }
  return 0;
}

TFAPI LRESULT WINAPI CtfImeEscape(HANDLE himc, UINT escape, LPVOID data)
{
  return CtfImeEscapeEx(himc, escape, data, GetKeyboardLayout(0));
}

#ifndef TF_INVALID_GUIDATOM
#define TF_INVALID_GUIDATOM ((TfGuidAtom)0)
#endif

TFAPI HRESULT WINAPI CtfImeGetGuidAtom(
  HANDLE himc, BYTE attr, TfGuidAtom *atom)
{
  if (!atom) {
    return E_INVALIDARG;
  }
  *atom = TF_INVALID_GUIDATOM;
  GUID guid;
  if (!CtfDisplayAttributeGuid((TF_DA_ATTR_INFO)attr, &guid)) {
    return S_FALSE;
  }
  *atom = CtfGuidAtom(&guid);
  return *atom != TF_INVALID_GUIDATOM ? S_OK : E_FAIL;
}

TFAPI BOOL WINAPI CtfImeIsGuidMapEnable(HANDLE himc)
{
  return himc != nullptr;
}

TFAPI BOOL WINAPI CtfImeSetCompositionString(
  HANDLE himc, DWORD index, LPCVOID comp, DWORD comp_len, LPCVOID read,
  DWORD read_len)
{
  if (!himc) {
    return FALSE;
  }
  return TRUE;
}

typedef struct CTF_WORD_ENTRY {
  struct CTF_WORD_ENTRY *Next;
  DWORD Style;
  LPWSTR Reading;
  LPWSTR Word;
} CTF_WORD_ENTRY;

typedef struct CTF_STYLEBUF_W {
  DWORD dwStyle;
  WCHAR szDescription[32];
} CTF_STYLEBUF_W;

typedef int(CALLBACK *PFN_REGISTERWORDENUMPROCW)(
  LPCWSTR reading, DWORD style, LPCWSTR str, LPVOID data);

static SRWLOCK g_word_lock = SRWLOCK_INIT;
static CTF_WORD_ENTRY *g_word_list;

static LPWSTR ctf_dup_str(LPCWSTR src)
{
  if (!src) {
    return nullptr;
  }
  SIZE_T bytes = (wcslen(src) + 1) * sizeof(WCHAR);
  LPWSTR out = CtfAlloc(bytes);
  if (out) {
    memcpy(out, src, bytes);
  }
  return out;
}

static BOOL ctf_str_match(LPCWSTR a, LPCWSTR b)
{
  if (!a && !b) {
    return TRUE;
  }
  if (!a || !b) {
    return FALSE;
  }
  return wcscmp(a, b) == 0;
}

TFAPI BOOL WINAPI CtfImeRegisterWord(
  LPCWSTR reading, DWORD style, LPCWSTR str)
{
  if (!str || !*str) {
    return FALSE;
  }

  LPWSTR rcopy = reading ? ctf_dup_str(reading) : nullptr;
  LPWSTR scopy = ctf_dup_str(str);
  if (!scopy || (reading && !rcopy)) {
    CtfFree(rcopy);
    CtfFree(scopy);
    return FALSE;
  }

  CTF_WORD_ENTRY *entry = CtfAlloc(sizeof(*entry));
  if (!entry) {
    CtfFree(rcopy);
    CtfFree(scopy);
    return FALSE;
  }
  entry->Style = style;
  entry->Reading = rcopy;
  entry->Word = scopy;

  AcquireSRWLockExclusive(&g_word_lock);
  for (CTF_WORD_ENTRY *cur = g_word_list; cur; cur = cur->Next) {
    if (cur->Style == style && ctf_str_match(cur->Reading, reading) &&
        ctf_str_match(cur->Word, str)) {
      ReleaseSRWLockExclusive(&g_word_lock);
      CtfFree(rcopy);
      CtfFree(scopy);
      CtfFree(entry);
      return TRUE;
    }
  }
  entry->Next = g_word_list;
  g_word_list = entry;
  ReleaseSRWLockExclusive(&g_word_lock);
  return TRUE;
}

TFAPI BOOL WINAPI CtfImeUnregisterWord(
  LPCWSTR reading, DWORD style, LPCWSTR str)
{
  if (!str || !*str) {
    return FALSE;
  }

  CTF_WORD_ENTRY *removed = nullptr;
  AcquireSRWLockExclusive(&g_word_lock);
  for (CTF_WORD_ENTRY **p = &g_word_list; *p; p = &(*p)->Next) {
    if ((*p)->Style == style && ctf_str_match((*p)->Reading, reading) &&
        ctf_str_match((*p)->Word, str)) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_word_lock);

  if (!removed) {
    return FALSE;
  }
  CtfFree(removed->Reading);
  CtfFree(removed->Word);
  CtfFree(removed);
  return TRUE;
}

TFAPI UINT WINAPI CtfImeGetRegisterWordStyle(UINT items, PVOID style_buf)
{
  if (!items || !style_buf) {
    return 1;
  }
  CTF_STYLEBUF_W *buf = (CTF_STYLEBUF_W *)style_buf;
  buf[0].dwStyle = 1;
  wcscpy(buf[0].szDescription, L"Noun");
  return 1;
}

TFAPI UINT WINAPI CtfImeEnumRegisterWord(
  PVOID proc, LPCWSTR reading, DWORD style, LPCWSTR str, LPVOID data)
{
  if (!proc) {
    return 0;
  }
  PFN_REGISTERWORDENUMPROCW cb = (PFN_REGISTERWORDENUMPROCW)proc;
  UINT count = 0;

  AcquireSRWLockShared(&g_word_lock);
  for (CTF_WORD_ENTRY *cur = g_word_list; cur; cur = cur->Next) {
    if (style && cur->Style != style) {
      continue;
    }
    if (reading && *reading && !ctf_str_match(cur->Reading, reading)) {
      continue;
    }
    if (str && *str && !ctf_str_match(cur->Word, str)) {
      continue;
    }
    count++;
    if (!cb(cur->Reading, cur->Style, cur->Word, data)) {
      break;
    }
  }
  ReleaseSRWLockShared(&g_word_lock);
  return count;
}

static DWORD ctf_build_conversion_list(
  LPCWSTR src, PVOID dst, DWORD buf_len, UINT flag)
{
  BOOL reverse = (flag == 2u || flag == 3u);
  DWORD match_count = 0;
  DWORD text_bytes = 0;

  AcquireSRWLockShared(&g_word_lock);
  for (CTF_WORD_ENTRY *cur = g_word_list; cur; cur = cur->Next) {
    LPCWSTR key = reverse ? cur->Word : cur->Reading;
    LPCWSTR val = reverse ? cur->Reading : cur->Word;
    if (!key || !val || !*val || !ctf_str_match(key, src)) {
      continue;
    }
    match_count++;
    text_bytes += (DWORD)((wcslen(val) + 1) * sizeof(WCHAR));
  }

  if (flag == 3u) {
    ReleaseSRWLockShared(&g_word_lock);
    return match_count;
  }

  if (!match_count) {
    ReleaseSRWLockShared(&g_word_lock);
    return 0;
  }

  DWORD header_bytes = (DWORD)offsetof(CANDIDATELIST, dwOffset) +
                       match_count * (DWORD)sizeof(DWORD);
  DWORD total_bytes = header_bytes + text_bytes;

  if (!dst || !buf_len) {
    ReleaseSRWLockShared(&g_word_lock);
    return total_bytes;
  }

  if (buf_len < total_bytes) {
    ReleaseSRWLockShared(&g_word_lock);
    return 0;
  }

  CANDIDATELIST *cand = (CANDIDATELIST *)dst;
  cand->dwSize = total_bytes;
  cand->dwStyle = 1u;
  cand->dwCount = match_count;
  cand->dwSelection = 0;
  cand->dwPageStart = 0;
  cand->dwPageSize = match_count;

  DWORD offset = header_bytes;
  DWORD idx = 0;
  BYTE *base = (BYTE *)dst;
  for (CTF_WORD_ENTRY *cur = g_word_list; cur && idx < match_count;
       cur = cur->Next) {
    LPCWSTR key = reverse ? cur->Word : cur->Reading;
    LPCWSTR val = reverse ? cur->Reading : cur->Word;
    if (!key || !val || !*val || !ctf_str_match(key, src)) {
      continue;
    }
    SIZE_T cb = (wcslen(val) + 1) * sizeof(WCHAR);
    cand->dwOffset[idx++] = offset;
    memcpy(base + offset, val, cb);
    offset += (DWORD)cb;
  }
  ReleaseSRWLockShared(&g_word_lock);
  return total_bytes;
}

HRESULT WINAPI DllCanUnloadNow(void);

TFAPI BOOL WINAPI TF_CanUninitialize(void)
{
  return DllCanUnloadNow() == S_OK;
}

TFAPI BOOL WINAPI TF_CleanUpPrivateMessages(HWND hwnd)
{
  MSG msg;
  while (PeekMessageW(
           &msg, hwnd, WM_USER + 0x500, WM_USER + 0x5FF, PM_REMOVE)) {
  }
  return TRUE;
}

static SRWLOCK g_tf_state_lock = SRWLOCK_INIT;
static DWORD g_tf_thread_flags;
static DWORD g_tf_floating_status;
static DWORD g_tf_init_flags;
static HANDLE g_tf_cic_mutex;
static HANDLE g_tf_winsta_mutex;
static LONG g_tf_appcompat_ready;
static DWORD g_tf_appcompat_flags;

static DWORD ctf_query_appcompat_reg(void)
{
  WCHAR exe_path[260];
  DWORD len = GetModuleFileNameW(nullptr, exe_path, 260);
  if (!len || len >= 260) {
    return 0;
  }

  LPCWSTR base = exe_path;
  for (DWORD i = len; i > 0; i--) {
    if (exe_path[i - 1] == L'\\' || exe_path[i - 1] == L'/') {
      base = exe_path + i;
      break;
    }
  }

  static const WCHAR prefix[] =
    L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\CTF\\Compatibility\\";
  WCHAR key_buf[360];
  SIZE_T prefix_len = wcslen(prefix);
  SIZE_T base_len = wcslen(base);
  if (prefix_len + base_len + 1 > 360) {
    return 0;
  }

  memcpy(key_buf, prefix, prefix_len * sizeof(WCHAR));
  memcpy(key_buf + prefix_len, base, (base_len + 1) * sizeof(WCHAR));

  UNICODE_STRING key_name;
  RtlInitUnicodeString(&key_name, key_buf);
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(
    &oa, &key_name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);

  HANDLE hkey = nullptr;
  if (!NT_SUCCESS(NtOpenKey(&hkey, 0x20019u, &oa))) {
    return 0;
  }

  typedef struct CTF_KV_PARTIAL {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    BYTE Data[16];
  } CTF_KV_PARTIAL;

  UNICODE_STRING val_name;
  RtlInitUnicodeString(&val_name, L"Flags");
  CTF_KV_PARTIAL kv;
  ULONG result_len = 0;
  DWORD flags = 0;
  NTSTATUS st = NtQueryValueKey(
    hkey, &val_name, 2, &kv, sizeof(kv), &result_len);
  NtClose(hkey);

  if (NT_SUCCESS(st) && kv.Type == REG_DWORD &&
      kv.DataLength >= sizeof(DWORD)) {
    memcpy(&flags, kv.Data, sizeof(DWORD));
  }
  return flags;
}

TFAPI DWORD WINAPI TF_GetAppCompatFlags(void)
{
  if (!InterlockedCompareExchange(&g_tf_appcompat_ready, 0, 0)) {
    DWORD queried = ctf_query_appcompat_reg();
    AcquireSRWLockExclusive(&g_tf_state_lock);
    if (!g_tf_appcompat_ready) {
      g_tf_appcompat_flags = queried;
      InterlockedExchange(&g_tf_appcompat_ready, 1);
    }
    ReleaseSRWLockExclusive(&g_tf_state_lock);
  }

  AcquireSRWLockShared(&g_tf_state_lock);
  DWORD flags = g_tf_appcompat_flags | (g_tf_thread_flags & 0xFFFF0000u);
  ReleaseSRWLockShared(&g_tf_state_lock);
  return flags;
}

TFAPI HKL WINAPI TF_GetCompatibleKeyboardLayout(HKL hkl)
{
  if (hkl) {
    return hkl;
  }
  return g_remote_hkl ? g_remote_hkl : GetKeyboardLayout(0);
}

TFAPI BOOL WINAPI TF_MapCompatibleKeyboardTip(
  HKL hkl, GUID *clsid, GUID *profile)
{
  if (clsid) {
    memset(clsid, 0, sizeof(*clsid));
  }
  if (profile) {
    memset(profile, 0, sizeof(*profile));
  }
  return FALSE;
}

TFAPI LRESULT WINAPI TF_Notify(UINT msg, WPARAM wparam, LPARAM lparam)
{
  if (msg == WM_INPUTLANGCHANGE) {
    HKL hkl = (HKL)lparam;
    if (hkl) {
      AcquireSRWLockExclusive(&g_ime_lock);
      g_remote_hkl = hkl;
      for (CTF_HIMC_NODE *n = g_ime_contexts; n; n = n->Next) {
        if (n->Focused || n->Active) {
          n->Layout = hkl;
        }
      }
      ReleaseSRWLockExclusive(&g_ime_lock);
    }
    return 0;
  }

  if (msg == WM_SETFOCUS || msg == WM_ACTIVATE) {
    HWND hwnd = (msg == WM_SETFOCUS) ? (HWND)wparam : (HWND)lparam;
    BOOL active = (msg == WM_SETFOCUS) || (LOWORD(wparam) != 0);
    TM *tm = TmCurrent();
    if (tm && hwnd && IsWindow(hwnd)) {
      DOC *doc = TmDocumentForWindow(tm, hwnd);
      ITfThreadMgr *tm_iface = nullptr;
      if (SUCCEEDED(TF_GetThreadMgr(&tm_iface)) && tm_iface) {
        tm_iface->lpVtbl->SetFocus(
          tm_iface, (active && doc) ? DocInterface(doc) : nullptr);
        tm_iface->lpVtbl->Release(tm_iface);
      }
    }
    return 0;
  }

  if (msg == WM_KILLFOCUS) {
    HWND hwnd = (HWND)wparam;
    AcquireSRWLockExclusive(&g_ime_lock);
    for (CTF_HIMC_NODE *n = g_ime_contexts; n; n = n->Next) {
      if (n->FocusHwnd == hwnd) {
        n->Focused = FALSE;
      }
    }
    ReleaseSRWLockExclusive(&g_ime_lock);
    return 0;
  }

  if (msg == WM_IME_SETCONTEXT) {
    BOOL active = wparam != 0;
    AcquireSRWLockExclusive(&g_ime_lock);
    for (CTF_HIMC_NODE *n = g_ime_contexts; n; n = n->Next) {
      if (n->Focused) {
        n->Active = active;
      }
    }
    ReleaseSRWLockExclusive(&g_ime_lock);
    return 0;
  }

  return 0;
}

TFAPI HRESULT WINAPI TF_SetDefaultRemoteKeyboardLayout(HKL hkl, DWORD flags)
{
  if (!hkl) {
    return E_INVALIDARG;
  }
  g_remote_hkl = hkl;
  return S_OK;
}

TFAPI BOOL WINAPI CtfImeIsIME(HKL hkl)
{
  ULONG_PTR v = (ULONG_PTR)hkl;
  return ((v >> 28) & 0xFu) == 0xEu;
}

TFAPI HRESULT WINAPI SetInputScopes2(
  HWND hwnd, const INT *scopes, UINT count, PVOID phrases, WCHAR *regexp,
  WCHAR *srgs)
{
  if (!IsWindow(hwnd) || (count && !scopes)) {
    return E_INVALIDARG;
  }
  if (count && scopes) {
    SetPropW(hwnd, L"CtfInputScope", (HANDLE)(ULONG_PTR)(scopes[0] + 1));
  }
  return S_OK;
}

TFAPI HRESULT WINAPI TF_GetInputScope(HWND hwnd, void **input_scope)
{
  if (!input_scope) {
    return E_INVALIDARG;
  }
  *input_scope = nullptr;
  if (!IsWindow(hwnd)) {
    return E_INVALIDARG;
  }
  return E_NOINTERFACE;
}

TFAPI HRESULT WINAPI TF_GetGlobalCompartment(void **compartment_mgr)
{
  if (!compartment_mgr) {
    return E_INVALIDARG;
  }
  *compartment_mgr = nullptr;
  ITfThreadMgr *tm = nullptr;
  if (SUCCEEDED(TF_GetThreadMgr(&tm)) && tm) {
    HRESULT hr = tm->lpVtbl->QueryInterface(
      tm, &IID_ITfCompartmentMgr, compartment_mgr);
    tm->lpVtbl->Release(tm);
    return hr;
  }
  return E_FAIL;
}

TFAPI HRESULT WINAPI TF_GetThreadFlags(
  DWORD tid, DWORD *flags1, DWORD *flags2, DWORD *flags3)
{
  AcquireSRWLockShared(&g_tf_state_lock);
  DWORD f = g_tf_thread_flags;
  ReleaseSRWLockShared(&g_tf_state_lock);
  if (flags1) {
    *flags1 = f;
  }
  if (flags2) {
    *flags2 = 0;
  }
  if (flags3) {
    *flags3 = 0;
  }
  return S_OK;
}

TFAPI HRESULT WINAPI TF_SetThreadFlags(DWORD flags, DWORD mask)
{
  AcquireSRWLockExclusive(&g_tf_state_lock);
  g_tf_thread_flags = (g_tf_thread_flags & ~mask) | (flags & mask);
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return S_OK;
}

TFAPI BOOL WINAPI TF_IsThreadWithFlags(DWORD mask)
{
  AcquireSRWLockShared(&g_tf_state_lock);
  DWORD f = g_tf_thread_flags;
  ReleaseSRWLockShared(&g_tf_state_lock);
  return (f & mask) != 0;
}

TFAPI HRESULT WINAPI TF_GetShowFloatingStatus(DWORD *status)
{
  if (!status) {
    return E_INVALIDARG;
  }
  AcquireSRWLockShared(&g_tf_state_lock);
  *status = g_tf_floating_status;
  ReleaseSRWLockShared(&g_tf_state_lock);
  return S_OK;
}

TFAPI HRESULT WINAPI TF_SetShowFloatingStatus(DWORD status, DWORD mask)
{
  AcquireSRWLockExclusive(&g_tf_state_lock);
  g_tf_floating_status = (g_tf_floating_status & ~mask) | (status & mask);
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return S_OK;
}

TFAPI DWORD WINAPI TF_GetInitSystemFlags(void)
{
  return g_tf_init_flags;
}

TFAPI BOOL WINAPI TF_WaitForInitialized(DWORD timeout)
{
  g_tf_init_flags |= 1u;
  return TRUE;
}

TFAPI BOOL WINAPI TF_PostAllThreadMsg(WPARAM wparam, LPARAM lparam)
{
  return PostThreadMessageW(GetCurrentThreadId(), WM_USER + 0x501, wparam,
                            lparam);
}

static volatile LONG g_assembly_cache_gen;
static volatile LONG g_deferred_input_count;
static PVOID g_handwriting_routing_cb;

TFAPI LRESULT WINAPI TF_SendLangBandMsg(WPARAM wparam, LPARAM lparam)
{
  HWND target = (HWND)wparam;
  if (target && IsWindow(target)) {
    return SendMessageW(target, WM_USER + 0x105, 0, lparam);
  }

  return 0;
}

TFAPI HRESULT WINAPI TF_InvalidAssemblyListCacheIfExist(void)
{
  InterlockedIncrement(&g_assembly_cache_gen);
  return S_OK;
}

TFAPI BOOL WINAPI TF_MapCompatibleHKL(HKL hkl, GUID *clsid, GUID *profile)
{
  if (!hkl) {
    return FALSE;
  }

  if (clsid) {
    memset(clsid, 0, sizeof(*clsid));
  }

  if (profile) {
    memset(profile, 0, sizeof(*profile));
  }

  return FALSE;
}

TFAPI HANDLE WINAPI TF_CreateCicLoadMutex(void)
{
  AcquireSRWLockExclusive(&g_tf_state_lock);
  if (!g_tf_cic_mutex) {
    g_tf_cic_mutex = CreateMutexW(nullptr, FALSE, L"CicLoadWinStaWinSta0");
  }
  HANDLE h = g_tf_cic_mutex;
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return h;
}

TFAPI HANDLE WINAPI TF_CreateCicLoadWinStaMutex(void)
{
  AcquireSRWLockExclusive(&g_tf_state_lock);
  if (!g_tf_winsta_mutex) {
    g_tf_winsta_mutex = CreateMutexW(nullptr, FALSE, L"CicLoadWinSta0");
  }
  HANDLE h = g_tf_winsta_mutex;
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return h;
}

TFAPI BOOL WINAPI TF_CUASAppFix(LPCSTR name)
{
  return name != nullptr && name[0] != '\0';
}

TFAPI HRESULT WINAPI TF_RunInputCPL(void)
{
  AcquireSRWLockExclusive(&g_tf_state_lock);
  g_tf_init_flags |= 1u;
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return S_OK;
}

TFAPI BOOL WINAPI GetLogonUserSid(void)
{
  HANDLE token = nullptr;
  NTSTATUS st = NtOpenProcessToken(NtCurrentProcess(), 0x0008u, &token);
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }

  BYTE buf[256];
  ULONG len = 0;
  st = NtQueryInformationToken(token, 1, buf, sizeof(buf), &len);
  NtClose(token);
  return NT_SUCCESS(st) ? TRUE : FALSE;
}

TFAPI BOOL WINAPI HasDeferredInputForCoreDispatcher(void)
{
  return InterlockedCompareExchange(&g_deferred_input_count, 0, 0) != 0
           ? TRUE
           : FALSE;
}

TFAPI HRESULT WINAPI GetHandwritingStrokeIdForPointer(
  UINT32 pointer_id, UINT32 *stroke_id)
{
  if (!stroke_id) {
    return E_INVALIDARG;
  }

  AcquireSRWLockShared(&g_tf_state_lock);
  PVOID cb = g_handwriting_routing_cb;
  ReleaseSRWLockShared(&g_tf_state_lock);

  *stroke_id = cb ? pointer_id : 0;
  return cb ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

TFAPI HRESULT WINAPI RegisterHandwritingInputRoutingCallback(PVOID callback)
{
  if (!callback) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_tf_state_lock);
  g_handwriting_routing_cb = callback;
  ReleaseSRWLockExclusive(&g_tf_state_lock);
  return S_OK;
}

TFAPI HRESULT WINAPI InputFocusMonitorCreate(REFIID riid, void **object)
{
  if (!object) {
    return E_POINTER;
  }
  *object = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  return E_NOINTERFACE;
}

TFAPI HRESULT WINAPI TextInputClientWrapperCreate(REFIID riid, void **object)
{
  if (!object) {
    return E_POINTER;
  }
  *object = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  return E_NOINTERFACE;
}
