#include "windows_globalization_private.h"

static const WCHAR g_lang_class_name[] = L"Windows.Globalization.Language";

typedef struct LANGUAGE_OBJ {
  WRT_AGILE Object;
  HSTRING Tag;
} LANGUAGE_OBJ;

static LANGUAGE_OBJ *lang_of(void *iface)
{
  return (LANGUAGE_OBJ *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE lang_get_tag(void *This, HSTRING *out)
{
  if (!out) {
    return E_POINTER;
  }
  return WindowsDuplicateString(lang_of(This)->Tag, out);
}

static HRESULT lang_locale_string(LANGUAGE_OBJ *l, LCTYPE type, HSTRING *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  const WCHAR *tag = WindowsGetStringRawBuffer(l->Tag, nullptr);
  WCHAR buf[128] = {};
  int n = GetLocaleInfoEx(tag, type, buf, RTL_NUMBER_OF(buf));
  if (n > 1) {
    return WindowsCreateString(buf, (UINT32)(n - 1), out);
  }
  return WindowsDuplicateString(l->Tag, out);
}

static HRESULT STDMETHODCALLTYPE lang_get_display(void *This, HSTRING *out)
{
  return lang_locale_string(lang_of(This), LOCALE_SLOCALIZEDDISPLAYNAME, out);
}

static HRESULT STDMETHODCALLTYPE lang_get_native(void *This, HSTRING *out)
{
  return lang_locale_string(lang_of(This), LOCALE_SNATIVEDISPLAYNAME, out);
}

static HRESULT STDMETHODCALLTYPE lang_get_script(void *This, HSTRING *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  const WCHAR *tag = WindowsGetStringRawBuffer(lang_of(This)->Tag, nullptr);
  WCHAR buf[32] = {};
  int n = GetLocaleInfoEx(tag, LOCALE_SSCRIPTS, buf, RTL_NUMBER_OF(buf));
  if (n > 1) {
    UINT32 len = 0;
    while (buf[len] && buf[len] != L';') {
      len++;
    }
    if (len) {
      return WindowsCreateString(buf, len, out);
    }
  }
  return WindowsCreateString(L"Latn", 4, out);
}

static const void *const g_lang_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  lang_get_tag,
  lang_get_display,
  lang_get_native,
  lang_get_script,
};

static void lang_destroy(WRT_OBJECT *object)
{
  LANGUAGE_OBJ *l = (LANGUAGE_OBJ *)object;
  if (l->Tag) {
    WindowsDeleteString(l->Tag);
  }
  HeapFree(GetProcessHeap(), 0, l);
}

static const WRT_CLASS g_lang_class = {
  g_lang_class_name,
  1,
  {&IID_ILanguage},
  0,
  lang_destroy,
};

static BOOL tag_valid(const WCHAR *s, UINT32 len)
{
  if (!s || !len || len > LOCALE_NAME_MAX_LENGTH) {
    return FALSE;
  }
  for (UINT32 i = 0; i < len; i++) {
    WCHAR ch = s[i];
    BOOL ok = (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
      (ch >= L'0' && ch <= L'9') || ch == L'-';
    if (!ok) {
      return FALSE;
    }
  }
  return s[0] != L'-' && s[len - 1] != L'-';
}

static HRESULT STDMETHODCALLTYPE factory_activate(
  void *This,
  IInspectable **out
)
{
  if (out) {
    *out = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE factory_create(
  void *This,
  HSTRING tag,
  void **out
)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  UINT32 len = 0;
  const WCHAR *raw = WindowsGetStringRawBuffer(tag, &len);
  if (!tag_valid(raw, len)) {
    return E_INVALIDARG;
  }

  LANGUAGE_OBJ *l = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*l));
  if (!l) {
    return E_OUTOFMEMORY;
  }
  HRESULT hr = WindowsDuplicateString(tag, &l->Tag);
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, l);
    return hr;
  }
  const void *vtables[] = {g_lang_vtbl};
  WrtAgileInit(&l->Object, &g_lang_class, vtables);
  *out = WrtAgileIface(&l->Object);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE statics_is_well_formed(
  void *This,
  HSTRING tag,
  BOOLEAN *out
)
{
  if (!out) {
    return E_POINTER;
  }
  UINT32 len = 0;
  const WCHAR *raw = WindowsGetStringRawBuffer(tag, &len);
  *out = tag_valid(raw, len);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE statics_current_input(
  void *This,
  HSTRING *out
)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  WCHAR locale[LOCALE_NAME_MAX_LENGTH] = {};
  if (GetUserDefaultLocaleName(locale, RTL_NUMBER_OF(locale)) <= 1) {
    wcscpy(locale, L"en-US");
  }
  return WindowsCreateString(locale, (UINT32)wcslen(locale), out);
}

static HRESULT STDMETHODCALLTYPE statics2_try_set_input(
  void *This,
  HSTRING tag,
  BOOLEAN *out
)
{
  if (!out) {
    return E_POINTER;
  }
  *out = FALSE;
  return S_OK;
}

static const void *const g_factory_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_activate,
};

static const void *const g_lang_factory_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_create,
};

static const void *const g_statics_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  statics_is_well_formed,
  statics_current_input,
};

static const void *const g_statics2_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  statics2_try_set_input,
};

static void factory_destroy(WRT_OBJECT *object)
{
  HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_factory_class = {
  nullptr,
  4,
  {
    &IID_IActivationFactory,
    &IID_ILanguageFactory,
    &IID_ILanguageStatics,
    &IID_ILanguageStatics2,
  },
  0,
  factory_destroy,
};

HRESULT LanguageFactory(IActivationFactory **out)
{
  WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
  if (!f) {
    return E_OUTOFMEMORY;
  }
  const void *vtables[] = {
    g_factory_vtbl,
    g_lang_factory_vtbl,
    g_statics_vtbl,
    g_statics2_vtbl,
  };
  WrtAgileInit(f, &g_factory_class, vtables);
  *out = (IActivationFactory *)WrtAgileIface(f);
  return S_OK;
}
