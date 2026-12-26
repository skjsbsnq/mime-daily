/* the services object a client holds for a namespace: classes, instances, queries and methods. */
#include "wbemcore.h"

DECLSPEC_IMPORT BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                                 PSECURITY_DESCRIPTOR *descriptor, PULONG size);
DECLSPEC_IMPORT BOOL WINAPI ConvertSecurityDescriptorToStringSecurityDescriptorW(PSECURITY_DESCRIPTOR descriptor, DWORD revision,
                                                                                 DWORD information, LPWSTR *text, PULONG size);
DECLSPEC_IMPORT DWORD WINAPI GetSecurityDescriptorLength(PSECURITY_DESCRIPTOR descriptor);

#define DEFAULT_NAMESPACE_SD L"O:BAG:BAD:(A;CIID;0x1fffff;;;BA)(A;CIID;0x13;;;NS)(A;CIID;0x13;;;LS)(A;CIID;0x13;;;AU)"

extern void *wq_compile_where(const WCHAR *text, HRESULT *hr_out);
extern HRESULT wq_eval_compiled(
  const void *compiled, const WObj *o, BOOL *result);
extern void wq_free_compiled(void *compiled);

static void cancel_notifs_for(void *owner, IWbemObjectSink *sink);

typedef struct ComSvc {
    const IWbemServicesVtbl *lpVtbl;
    LONG refs;
    WSecurity security;
    WCHAR *ns;
    IWbemContext *context;
} ComSvc;

#define SVC(This) ((ComSvc *)(This))

static HRESULT STDMETHODCALLTYPE sv_QueryInterface(IWbemServices *This, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IClientSecurity))
        return wc_security_query(&SVC(This)->security, riid, out);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IWbemServices)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    return wb_no_interface("sv", riid, out);
}

static ULONG STDMETHODCALLTYPE sv_AddRef(IWbemServices *This)
{
    return (ULONG)InterlockedIncrement(&SVC(This)->refs);
}

static ULONG STDMETHODCALLTYPE sv_Release(IWbemServices *This)
{
  ComSvc *s = SVC(This);
  LONG n = InterlockedDecrement(&s->refs);
  if (!n) {
    cancel_notifs_for(s, nullptr);
    if (s->context) {
      s->context->lpVtbl->Release(s->context);
    }
    wb_free(s->ns);
    wb_free(s);
    InterlockedDecrement(&g_wbem_locks);
  }
  return (ULONG)n;
}

/* the namespace and the relative path of an object path, which may name another namespace. */
static HRESULT resolve(ComSvc *s, const WCHAR *text, WNs **ns, WCHAR **relative)
{
    WPath path;
    wp_init(&path);
    HRESULT hr = wp_parse(&path, text, WBEMPATH_CREATE_ACCEPT_ALL);
    if (FAILED(hr)) {
        wp_free(&path);
        return hr;
    }
    if (path.ns_count) {
        WCHAR *name = wp_text(&path, WBEMPATH_GET_NAMESPACE_ONLY);
        *ns = wr_find_ns(name);
        wb_free(name);
    } else {
        *ns = wr_find_ns(s->ns);
    }
    if (!*ns)
        hr = WBEM_E_INVALID_NAMESPACE;
    else
        *relative = wp_text(&path, WBEMPATH_GET_RELATIVE_ONLY);
    wp_free(&path);
    return hr;
}

static HRESULT result_for(HRESULT status, IWbemClassObject *object, const WCHAR *string, IWbemCallResult **out)
{
    if (!out)
        return S_OK;
    BSTR text = string ? SysAllocString(string) : nullptr;
    HRESULT hr = wc_callresult_new(status, object, text, nullptr, out);
    SysFreeString(text);
    return hr;
}

/* ------------------------------------------------------------------ namespaces and objects */

static HRESULT STDMETHODCALLTYPE sv_OpenNamespace(IWbemServices *This, const BSTR name, LONG flags, IWbemContext *context,
                                                  IWbemServices **services, IWbemCallResult **result)
{
    ComSvc *s = SVC(This);
    if (!name || !services)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    WCHAR *full = wb_format(L"%s\\%s", s->ns, name);
    WNs *ns = wr_find_ns(full);
    HRESULT hr = ns ? S_OK : WBEM_E_NOT_FOUND;
    if (SUCCEEDED(hr))
        hr = wc_services_new(ns->path, context ? context : s->context, services);
    wb_free(full);
    wr_unlock();
    if (SUCCEEDED(hr) && result)
        hr = wc_callresult_new(S_OK, nullptr, nullptr, *services, result);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_CancelAsyncCall(
  IWbemServices *This, IWbemObjectSink *sink)
{
  if (!sink) {
    return WBEM_E_INVALID_PARAMETER;
  }
  cancel_notifs_for(nullptr, sink);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sv_QueryObjectSink(IWbemServices *This, LONG flags, IWbemObjectSink **sink)
{
    return WBEM_E_NOT_SUPPORTED;
}

static HRESULT get_object(ComSvc *s, const WCHAR *path, IWbemClassObject **object)
{
    if (!path || !*path)
        return wc_object(wo_new(TRUE, nullptr, nullptr), &IID_IWbemClassObject, (void **)object);
    wr_lock();
    WNs *ns;
    WCHAR *relative = nullptr;
    HRESULT hr = resolve(s, path, &ns, &relative);
    WObj *found = nullptr;
    if (SUCCEEDED(hr)) {
        if (!relative || !*relative)
            hr = WBEM_E_INVALID_OBJECT_PATH;
        else
            hr = wprov_get(ns, relative, &found);
    }
    wb_free(relative);
    wr_unlock();
    if (SUCCEEDED(hr))
        hr = wc_object(found, &IID_IWbemClassObject, (void **)object);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_GetObject(IWbemServices *This, const BSTR path, LONG flags, IWbemContext *context,
                                              IWbemClassObject **object, IWbemCallResult **result)
{
    IWbemClassObject *o = nullptr;
    HRESULT hr = get_object(SVC(This), path, &o);
    if (result) {
        HRESULT made = result_for(hr, o, nullptr, result);
        if (FAILED(made)) {
            if (o)
                o->lpVtbl->Release(o);
            return made;
        }
        if (!object) {
            if (o)
                o->lpVtbl->Release(o);
            return hr;
        }
    }
    if (object)
        *object = o;
    else if (o)
        o->lpVtbl->Release(o);
    return hr;
}

static void finish(IWbemObjectSink *sink, HRESULT hr, IWbemClassObject *object)
{
    if (sink)
        sink->lpVtbl->SetStatus(sink, WBEM_STATUS_COMPLETE, hr, nullptr, object);
}

static HRESULT STDMETHODCALLTYPE sv_GetObjectAsync(IWbemServices *This, const BSTR path, LONG flags, IWbemContext *context,
                                                   IWbemObjectSink *sink)
{
    if (!sink)
        return WBEM_E_INVALID_PARAMETER;
    IWbemClassObject *o = nullptr;
    HRESULT hr = get_object(SVC(This), path, &o);
    if (o) {
        sink->lpVtbl->Indicate(sink, 1, &o);
        o->lpVtbl->Release(o);
    }
    finish(sink, hr, nullptr);
    return S_OK;
}

static HRESULT put_class(ComSvc *s, IWbemClassObject *object, LONG flags, WCHAR **path)
{
    WObj *o = wc_unwrap(object);
    if (!o || !o->is_class)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    wr_write_begin();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? wr_put_class(ns, o, flags) : WBEM_E_INVALID_NAMESPACE;
    if (SUCCEEDED(hr) && path)
        *path = wb_wcsdup(o->name);
    wr_write_end();
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_PutClass(IWbemServices *This, IWbemClassObject *object, LONG flags, IWbemContext *context,
                                             IWbemCallResult **result)
{
    WCHAR *path = nullptr;
    HRESULT hr = put_class(SVC(This), object, flags, &path);
    HRESULT made = result_for(hr, nullptr, path, result);
    wb_free(path);
    return SUCCEEDED(hr) ? made : hr;
}

static HRESULT STDMETHODCALLTYPE sv_PutClassAsync(IWbemServices *This, IWbemClassObject *object, LONG flags,
                                                  IWbemContext *context, IWbemObjectSink *sink)
{
    HRESULT hr = put_class(SVC(This), object, flags, nullptr);
    finish(sink, hr, nullptr);
    return S_OK;
}

static HRESULT delete_class(ComSvc *s, const WCHAR *name)
{
    if (!name)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    wr_write_begin();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? wr_delete_class(ns, name) : WBEM_E_INVALID_NAMESPACE;
    wr_write_end();
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_DeleteClass(IWbemServices *This, const BSTR name, LONG flags, IWbemContext *context,
                                                IWbemCallResult **result)
{
    HRESULT hr = delete_class(SVC(This), name);
    HRESULT made = result_for(hr, nullptr, nullptr, result);
    return SUCCEEDED(hr) ? made : hr;
}

static HRESULT STDMETHODCALLTYPE sv_DeleteClassAsync(IWbemServices *This, const BSTR name, LONG flags, IWbemContext *context,
                                                     IWbemObjectSink *sink)
{
    finish(sink, delete_class(SVC(This), name), nullptr);
    return S_OK;
}

/* ------------------------------------------------------------------ enumerations */

static HRESULT class_list(ComSvc *s, const WCHAR *super, LONG flags, WList *list)
{
    wr_lock();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? S_OK : WBEM_E_INVALID_NAMESPACE;
    if (SUCCEEDED(hr) && super && *super && !wr_find_class(ns, super))
        hr = WBEM_E_INVALID_CLASS;
    if (SUCCEEDED(hr)) {
        WObj **subs;
        UINT n = wr_subclasses(ns, super, !(flags & WBEM_FLAG_SHALLOW), &subs);
        for (UINT i = 0; i < n; i++)
            wl_emit(list, subs[i]);
        wb_free(subs);
    }
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_CreateClassEnum(IWbemServices *This, const BSTR super, LONG flags, IWbemContext *context,
                                                    IEnumWbemClassObject **enumerator)
{
    if (!enumerator)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = class_list(SVC(This), super, flags, &list);
    if (SUCCEEDED(hr))
        hr = wc_enum_new(&list, enumerator);
    wl_free(&list);
    return hr;
}

static void indicate_list(IWbemObjectSink *sink, WList *list)
{
    for (UINT i = 0; i < list->count; i++) {
        IWbemClassObject *o;
        if (SUCCEEDED(wc_object(wo_clone(list->items[i]), &IID_IWbemClassObject, (void **)&o))) {
            sink->lpVtbl->Indicate(sink, 1, &o);
            o->lpVtbl->Release(o);
        }
    }
}

static HRESULT STDMETHODCALLTYPE sv_CreateClassEnumAsync(IWbemServices *This, const BSTR super, LONG flags,
                                                         IWbemContext *context, IWbemObjectSink *sink)
{
    if (!sink)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = class_list(SVC(This), super, flags, &list);
    indicate_list(sink, &list);
    wl_free(&list);
    finish(sink, hr, nullptr);
    return S_OK;
}

static HRESULT put_instance(ComSvc *s, IWbemClassObject *object, LONG flags, WCHAR **path)
{
    WObj *o = wc_unwrap(object);
    if (!o || o->is_class)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    wr_write_begin();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? wprov_put(ns, o, flags) : WBEM_E_INVALID_NAMESPACE;
    if (SUCCEEDED(hr) && path) {
        WCHAR *rel = wo_relpath(o);
        *path = rel ? rel : wb_wcsdup(o->name);
    }
    wr_write_end();
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_PutInstance(IWbemServices *This, IWbemClassObject *object, LONG flags, IWbemContext *context,
                                                IWbemCallResult **result)
{
    WCHAR *path = nullptr;
    HRESULT hr = put_instance(SVC(This), object, flags, &path);
    HRESULT made = result_for(hr, nullptr, path, result);
    wb_free(path);
    return SUCCEEDED(hr) ? made : hr;
}

static HRESULT STDMETHODCALLTYPE sv_PutInstanceAsync(IWbemServices *This, IWbemClassObject *object, LONG flags,
                                                     IWbemContext *context, IWbemObjectSink *sink)
{
    finish(sink, put_instance(SVC(This), object, flags, nullptr), nullptr);
    return S_OK;
}

static HRESULT delete_instance(ComSvc *s, const WCHAR *path)
{
    if (!path)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    wr_write_begin();
    WNs *ns;
    WCHAR *relative = nullptr;
    HRESULT hr = resolve(s, path, &ns, &relative);
    if (SUCCEEDED(hr))
        hr = wprov_delete(ns, relative);
    wb_free(relative);
    wr_write_end();
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_DeleteInstance(IWbemServices *This, const BSTR path, LONG flags, IWbemContext *context,
                                                   IWbemCallResult **result)
{
    HRESULT hr = delete_instance(SVC(This), path);
    HRESULT made = result_for(hr, nullptr, nullptr, result);
    return SUCCEEDED(hr) ? made : hr;
}

static HRESULT STDMETHODCALLTYPE sv_DeleteInstanceAsync(IWbemServices *This, const BSTR path, LONG flags,
                                                        IWbemContext *context, IWbemObjectSink *sink)
{
    finish(sink, delete_instance(SVC(This), path), nullptr);
    return S_OK;
}

static HRESULT instance_list(ComSvc *s, const WCHAR *class_name, LONG flags, WList *list)
{
    if (!class_name || !*class_name)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? wprov_enum(ns, class_name, !(flags & WBEM_FLAG_SHALLOW), wl_emit, list) : WBEM_E_INVALID_NAMESPACE;
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_CreateInstanceEnum(IWbemServices *This, const BSTR class_name, LONG flags,
                                                       IWbemContext *context, IEnumWbemClassObject **enumerator)
{
    if (!enumerator)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = instance_list(SVC(This), class_name, flags, &list);
    if (SUCCEEDED(hr))
        hr = wc_enum_new(&list, enumerator);
    wl_free(&list);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_CreateInstanceEnumAsync(IWbemServices *This, const BSTR class_name, LONG flags,
                                                            IWbemContext *context, IWbemObjectSink *sink)
{
    if (!sink)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = instance_list(SVC(This), class_name, flags, &list);
    indicate_list(sink, &list);
    wl_free(&list);
    finish(sink, hr, nullptr);
    return S_OK;
}

static HRESULT query_list(ComSvc *s, const WCHAR *language, const WCHAR *query, LONG flags, WList *list,
                          BOOL take_ownership)
{
    if (!language || !query)
        return WBEM_E_INVALID_PARAMETER;
    if (!wb_eq(language, L"WQL"))
        return WBEM_E_INVALID_QUERY_TYPE;
    wr_lock();
    WNs *ns = wr_find_ns(s->ns);
    HRESULT hr = ns ? wq_execute(ns, query, flags, wl_emit, list, take_ownership) : WBEM_E_INVALID_NAMESPACE;
    wr_unlock();
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_ExecQuery(IWbemServices *This, const BSTR language, const BSTR query, LONG flags,
                                              IWbemContext *context, IEnumWbemClassObject **enumerator)
{
    if (!enumerator)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = query_list(SVC(This), language, query, flags, &list, TRUE);
    if (SUCCEEDED(hr))
        hr = wc_enum_new(&list, enumerator);
    wl_free(&list);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_ExecQueryAsync(IWbemServices *This, const BSTR language, const BSTR query, LONG flags,
                                                   IWbemContext *context, IWbemObjectSink *sink)
{
    if (!sink)
        return WBEM_E_INVALID_PARAMETER;
    WList list = {0};
    HRESULT hr = query_list(SVC(This), language, query, flags, &list, FALSE);
    indicate_list(sink, &list);
    wl_free(&list);
    finish(sink, hr, nullptr);
    return S_OK;
}

#define EV_CREATE 1u
#define EV_DELETE 2u
#define EV_MODIFY 4u

typedef struct NotifState {
  WCHAR *ns_path;
  WCHAR *target_class;
  void *where;
  ULONG mask;
  DWORD poll_ms;
  WList prev;
} NotifState;

static void notif_free(NotifState *st)
{
  wb_free(st->ns_path);
  wb_free(st->target_class);
  wq_free_compiled(st->where);
  wl_free(&st->prev);
  memset(st, 0, sizeof(*st));
}

static BOOL is_wspace(WCHAR c)
{
  return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

static BOOL is_wident(WCHAR c)
{
  return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
    (c >= L'0' && c <= L'9') || c == L'_';
}

static const WCHAR *skip_ws(const WCHAR *p)
{
  while (*p && is_wspace(*p)) {
    p++;
  }
  return p;
}

static BOOL match_kw(const WCHAR **pp, const WCHAR *kw)
{
  const WCHAR *p = skip_ws(*pp);
  SIZE_T n = wcslen(kw);
  if (!_wcsnicmp(p, kw, n) && !is_wident(p[n])) {
    *pp = p + n;
    return TRUE;
  }
  return FALSE;
}

static WCHAR *read_ident(const WCHAR **pp)
{
  const WCHAR *p = skip_ws(*pp);
  const WCHAR *s = p;
  while (is_wident(*p)) {
    p++;
  }
  if (p == s) {
    return nullptr;
  }
  *pp = p;
  return wb_wcsndup(s, (SIZE_T)(p - s));
}

static WCHAR *extract_isa_target(const WCHAR *where)
{
  if (!where) {
    return nullptr;
  }
  for (const WCHAR *p = where; *p; p++) {
    if (*p == L'\'' || *p == L'"') {
      WCHAR q = *p++;
      while (*p && *p != q) {
        if (*p == L'\\' && p[1]) {
          p++;
        }
        p++;
      }
      if (!*p) {
        break;
      }
      continue;
    }
    if ((p == where || !is_wident(p[-1])) &&
        !_wcsnicmp(p, L"TargetInstance", 14) && !is_wident(p[14])) {
      const WCHAR *c = p + 14;
      if (match_kw(&c, L"ISA")) {
        c = skip_ws(c);
        if (*c == L'\'' || *c == L'"') {
          WCHAR q = *c++;
          const WCHAR *s = c;
          while (*c && *c != q) {
            c++;
          }
          if (*c == q && c > s) {
            return wb_wcsndup(s, (SIZE_T)(c - s));
          }
        }
        else {
          return read_ident(&c);
        }
      }
    }
  }
  return nullptr;
}

static DWORD parse_within_ms(const WCHAR **pp, BOOL *ok)
{
  const WCHAR *p = skip_ws(*pp);
  if (*p < L'0' || *p > L'9') {
    *ok = FALSE;
    return 1000;
  }
  ULONGLONG whole = 0;
  while (*p >= L'0' && *p <= L'9') {
    whole = whole * 10 + (ULONGLONG)(*p - L'0');
    p++;
  }
  ULONGLONG frac_ms = 0;
  if (*p == L'.') {
    p++;
    ULONGLONG scale = 100;
    while (*p >= L'0' && *p <= L'9') {
      if (scale) {
        frac_ms += (ULONGLONG)(*p - L'0') * scale;
        scale /= 10;
      }
      p++;
    }
  }
  *pp = p;
  *ok = TRUE;
  ULONGLONG ms = whole * 1000 + frac_ms;
  if (ms < 50) {
    ms = 50;
  }
  else if (ms > 60000) {
    ms = 60000;
  }
  return (DWORD)ms;
}

static HRESULT notif_init(
  ComSvc *s, const WCHAR *language, const WCHAR *query, NotifState *st)
{
  memset(st, 0, sizeof(*st));
  if (!language || !query) {
    return WBEM_E_INVALID_PARAMETER;
  }
  if (!wb_eq(language, L"WQL")) {
    return WBEM_E_INVALID_QUERY_TYPE;
  }
  const WCHAR *p = query;
  if (!match_kw(&p, L"SELECT")) {
    return WBEM_E_INVALID_QUERY;
  }
  p = skip_ws(p);
  if (*p == L'*') {
    p++;
  }
  else {
    for (;;) {
      WCHAR *col = read_ident(&p);
      if (!col) {
        return WBEM_E_INVALID_QUERY;
      }
      wb_free(col);
      p = skip_ws(p);
      if (*p == L',') {
        p++;
        continue;
      }
      break;
    }
  }
  if (!match_kw(&p, L"FROM")) {
    return WBEM_E_INVALID_QUERY;
  }
  WCHAR *ev_class = read_ident(&p);
  if (!ev_class) {
    return WBEM_E_INVALID_QUERY;
  }
  DWORD poll_ms = 1000;
  if (match_kw(&p, L"WITHIN")) {
    BOOL ok = FALSE;
    poll_ms = parse_within_ms(&p, &ok);
    if (!ok) {
      wb_free(ev_class);
      return WBEM_E_INVALID_QUERY;
    }
  }
  const WCHAR *where_text = nullptr;
  if (match_kw(&p, L"WHERE")) {
    where_text = skip_ws(p);
    if (!*where_text) {
      wb_free(ev_class);
      return WBEM_E_INVALID_QUERY;
    }
  }
  else {
    p = skip_ws(p);
    if (*p) {
      wb_free(ev_class);
      return WBEM_E_INVALID_QUERY;
    }
  }

  HRESULT hr = S_OK;
  void *compiled = nullptr;
  if (where_text) {
    compiled = wq_compile_where(where_text, &hr);
    if (FAILED(hr)) {
      wb_free(ev_class);
      return hr;
    }
  }
  WCHAR *target = extract_isa_target(where_text);

  wr_lock();
  WNs *ns = wr_find_ns(s->ns);
  if (!ns) {
    hr = WBEM_E_INVALID_NAMESPACE;
  }
  else {
    WObj *ec = wr_find_class(ns, ev_class);
    if (!ec) {
      hr = WBEM_E_INVALID_CLASS;
    }
    else if (!wo_inherits(ec, L"__Event")) {
      hr = WBEM_E_NOT_EVENT_CLASS;
    }
    else if (target && !wr_find_class(ns, target)) {
      hr = WBEM_E_INVALID_CLASS;
    }
    else {
      ULONG mask = 0;
      if (wb_eq(ev_class, L"__InstanceCreationEvent")) {
        mask = EV_CREATE;
      }
      else if (wb_eq(ev_class, L"__InstanceDeletionEvent")) {
        mask = EV_DELETE;
      }
      else if (wb_eq(ev_class, L"__InstanceModificationEvent")) {
        mask = EV_MODIFY;
      }
      else if (wb_eq(ev_class, L"__InstanceOperationEvent")) {
        mask = EV_CREATE | EV_DELETE | EV_MODIFY;
      }
      st->ns_path = wb_wcsdup(ns->path);
      st->target_class = target;
      target = nullptr;
      st->where = compiled;
      compiled = nullptr;
      st->mask = mask;
      st->poll_ms = poll_ms;
      if (st->target_class && st->mask) {
        wprov_enum(ns, st->target_class, TRUE, wl_emit, &st->prev);
      }
    }
  }
  wr_unlock();
  wb_free(ev_class);
  wb_free(target);
  wq_free_compiled(compiled);
  return hr;
}

static WObj *make_instance_event(
  WNs *ns, const WCHAR *ev_name, const WObj *target, const WObj *previous)
{
  WObj *cls = wr_find_class(ns, ev_name);
  if (!cls) {
    return nullptr;
  }
  WObj *ev = wo_spawn(cls);
  if (!ev) {
    return nullptr;
  }
  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  ULONGLONG now = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  WProp *tp = wo_prop(ev, L"TIME_CREATED");
  if (tp) {
    WCHAR num[32];
    _snwprintf(num, RTL_NUMBER_OF(num) - 1, L"%I64u", now);
    num[RTL_NUMBER_OF(num) - 1] = 0;
    VARIANT raw;
    VariantInit(&raw);
    raw.vt = VT_BSTR;
    raw.bstrVal = SysAllocString(num);
    wv_coerce(&tp->value, &raw, tp->type);
    VariantClear(&raw);
  }
  WProp *ti = wo_prop(ev, L"TargetInstance");
  if (ti && target) {
    IWbemClassObject *co = nullptr;
    if (SUCCEEDED(wc_object(wo_clone(target), &IID_IWbemClassObject,
                            (void **)&co))) {
      VariantClear(&ti->value);
      ti->value.vt = VT_UNKNOWN;
      ti->value.punkVal = (IUnknown *)co;
    }
  }
  WProp *pi = wo_prop(ev, L"PreviousInstance");
  if (pi && previous) {
    IWbemClassObject *co = nullptr;
    if (SUCCEEDED(wc_object(wo_clone(previous), &IID_IWbemClassObject,
                            (void **)&co))) {
      VariantClear(&pi->value);
      pi->value.vt = VT_UNKNOWN;
      pi->value.punkVal = (IUnknown *)co;
    }
  }
  return ev;
}

static void notif_try_emit(
  NotifState *st, WNs *ns, const WCHAR *ev_name, const WObj *target,
  const WObj *previous, WList *out)
{
  WObj *ev = make_instance_event(ns, ev_name, target, previous);
  if (!ev) {
    return;
  }
  BOOL keep = TRUE;
  if (SUCCEEDED(wq_eval_compiled(st->where, ev, &keep)) && keep) {
    wl_emit(out, ev);
  }
  wo_free(ev);
}

static void notif_poll(NotifState *st, WList *out)
{
  if (!st->target_class || !st->mask) {
    return;
  }
  WList cur = {};
  wr_lock();
  WNs *ns = wr_find_ns(st->ns_path);
  if (!ns) {
    wr_unlock();
    return;
  }
  wprov_enum(ns, st->target_class, TRUE, wl_emit, &cur);

  UINT pc = st->prev.count;
  UINT cc = cur.count;
  WCHAR **pkeys = pc ? wb_alloc(pc * sizeof(WCHAR *)) : nullptr;
  BOOL *pmatched = pc ? wb_alloc(pc * sizeof(BOOL)) : nullptr;
  for (UINT j = 0; j < pc; j++) {
    pkeys[j] = wo_relpath(st->prev.items[j]);
  }
  for (UINT i = 0; i < cc; i++) {
    WCHAR *ckey = wo_relpath(cur.items[i]);
    INT found = -1;
    for (UINT j = 0; j < pc; j++) {
      if (!pmatched[j] && ckey && pkeys[j] && wb_eq(ckey, pkeys[j])) {
        found = (INT)j;
        pmatched[j] = TRUE;
        break;
      }
    }
    if (found < 0) {
      if (st->mask & EV_CREATE) {
        notif_try_emit(
          st, ns, L"__InstanceCreationEvent", cur.items[i], nullptr, out);
      }
    }
    else if (st->mask & EV_MODIFY) {
      if (!wo_equal(
            st->prev.items[found], cur.items[i],
            WBEM_FLAG_IGNORE_QUALIFIERS | WBEM_FLAG_IGNORE_OBJECT_SOURCE)) {
        notif_try_emit(
          st, ns, L"__InstanceModificationEvent", cur.items[i],
          st->prev.items[found], out);
      }
    }
    wb_free(ckey);
  }
  if (st->mask & EV_DELETE) {
    for (UINT j = 0; j < pc; j++) {
      if (!pmatched[j]) {
        notif_try_emit(
          st, ns, L"__InstanceDeletionEvent", st->prev.items[j], nullptr, out);
      }
    }
  }
  wr_unlock();

  for (UINT j = 0; j < pc; j++) {
    wb_free(pkeys[j]);
  }
  wb_free(pkeys);
  wb_free(pmatched);
  wl_free(&st->prev);
  st->prev = cur;
}

typedef struct ComNotifEnum {
  const IEnumWbemClassObjectVtbl *lpVtbl;
  LONG refs;
  WSecurity security;
  CRITICAL_SECTION lock;
  NotifState state;
  WList pending;
  UINT pos;
} ComNotifEnum;

#define NENUM(This) ((ComNotifEnum *)(This))

static HRESULT STDMETHODCALLTYPE ne_QueryInterface(
  IEnumWbemClassObject *This, REFIID riid, void **out)
{
  if (IsEqualIID(riid, &IID_IClientSecurity)) {
    return wc_security_query(&NENUM(This)->security, riid, out);
  }
  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IEnumWbemClassObject)) {
    *out = This;
    This->lpVtbl->AddRef(This);
    return S_OK;
  }
  return wb_no_interface("ne", riid, out);
}

static ULONG STDMETHODCALLTYPE ne_AddRef(IEnumWbemClassObject *This)
{
  return (ULONG)InterlockedIncrement(&NENUM(This)->refs);
}

static ULONG STDMETHODCALLTYPE ne_Release(IEnumWbemClassObject *This)
{
  ComNotifEnum *e = NENUM(This);
  LONG n = InterlockedDecrement(&e->refs);
  if (!n) {
    notif_free(&e->state);
    wl_free(&e->pending);
    DeleteCriticalSection(&e->lock);
    wb_free(e);
    InterlockedDecrement(&g_wbem_locks);
  }
  return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE ne_Reset(IEnumWbemClassObject *This)
{
  (void)This;
  return WBEM_E_INVALID_OPERATION;
}

static void ne_compact(ComNotifEnum *e)
{
  if (e->pos >= e->pending.count) {
    wl_free(&e->pending);
    e->pos = 0;
  }
}

static HRESULT STDMETHODCALLTYPE ne_Next(
  IEnumWbemClassObject *This, LONG timeout, ULONG count,
  IWbemClassObject **objects, ULONG *returned)
{
  ComNotifEnum *e = NENUM(This);
  if (!objects || !returned || !count) {
    return WBEM_E_INVALID_PARAMETER;
  }
  *returned = 0;
  ULONGLONG start = GetTickCount64();
  BOOL infinite = timeout == (LONG)WBEM_INFINITE;
  ULONGLONG limit = infinite ? 0 : (timeout > 0 ? (ULONGLONG)timeout : 0);

  ULONG got = 0;
  HRESULT hr = S_OK;
  for (;;) {
    EnterCriticalSection(&e->lock);
    if (e->pos >= e->pending.count) {
      ne_compact(e);
      notif_poll(&e->state, &e->pending);
    }
    while (got < count && e->pos < e->pending.count) {
      hr = wc_object(
        wo_clone(e->pending.items[e->pos]), &IID_IWbemClassObject,
        (void **)&objects[got]);
      if (FAILED(hr)) {
        break;
      }
      e->pos++;
      got++;
    }
    ne_compact(e);
    LeaveCriticalSection(&e->lock);
    if (FAILED(hr) || got >= count) {
      break;
    }
    if (!infinite) {
      ULONGLONG elapsed = GetTickCount64() - start;
      if (elapsed >= limit) {
        break;
      }
      ULONGLONG rem = limit - elapsed;
      DWORD step = e->state.poll_ms;
      if ((ULONGLONG)step > rem) {
        step = (DWORD)rem;
      }
      Sleep(step ? step : 1);
    }
    else {
      Sleep(e->state.poll_ms);
    }
  }
  if (FAILED(hr)) {
    for (ULONG i = 0; i < got; i++) {
      objects[i]->lpVtbl->Release(objects[i]);
    }
    *returned = 0;
    return hr;
  }
  *returned = got;
  return got == count ? S_OK : WBEM_S_TIMEDOUT;
}

static HRESULT STDMETHODCALLTYPE ne_NextAsync(
  IEnumWbemClassObject *This, ULONG count, IWbemObjectSink *sink)
{
  if (!sink || !count) {
    return WBEM_E_INVALID_PARAMETER;
  }
  IWbemClassObject **objs = wb_alloc(count * sizeof(IWbemClassObject *));
  if (!objs) {
    return E_OUTOFMEMORY;
  }
  ULONG got = 0;
  HRESULT hr = ne_Next(This, 0, count, objs, &got);
  if (got) {
    sink->lpVtbl->Indicate(sink, (LONG)got, objs);
    for (ULONG i = 0; i < got; i++) {
      objs[i]->lpVtbl->Release(objs[i]);
    }
  }
  wb_free(objs);
  finish(sink, SUCCEEDED(hr) ? WBEM_S_NO_ERROR : hr, nullptr);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ne_Clone(
  IEnumWbemClassObject *This, IEnumWbemClassObject **copy)
{
  (void)This;
  (void)copy;
  return WBEM_E_NOT_SUPPORTED;
}

static HRESULT STDMETHODCALLTYPE ne_Skip(
  IEnumWbemClassObject *This, LONG timeout, ULONG count)
{
  if (!count) {
    return S_OK;
  }
  IWbemClassObject **objs = wb_alloc(count * sizeof(IWbemClassObject *));
  if (!objs) {
    return E_OUTOFMEMORY;
  }
  ULONG got = 0;
  HRESULT hr = ne_Next(This, timeout, count, objs, &got);
  for (ULONG i = 0; i < got; i++) {
    objs[i]->lpVtbl->Release(objs[i]);
  }
  wb_free(objs);
  return hr;
}

static const IEnumWbemClassObjectVtbl NOTIF_ENUM_VTBL = {
  ne_QueryInterface, ne_AddRef,    ne_Release, ne_Reset,
  ne_Next,           ne_NextAsync, ne_Clone,   ne_Skip,
};

typedef struct AsyncNotif {
  struct AsyncNotif *next;
  LONG refs;
  void *owner;
  IWbemObjectSink *sink;
  HANDLE stop_event;
  HANDLE thread;
  DWORD thread_id;
  NotifState state;
} AsyncNotif;

static void async_notif_release(AsyncNotif *an)
{
  if (InterlockedDecrement(&an->refs) == 0) {
    if (an->stop_event) {
      CloseHandle(an->stop_event);
    }
    if (an->sink) {
      an->sink->lpVtbl->Release(an->sink);
    }
    notif_free(&an->state);
    wb_free(an);
    InterlockedDecrement(&g_wbem_locks);
  }
}

static CRITICAL_SECTION g_notif_lock;
static LONG g_notif_lock_init;
static AsyncNotif *g_async_notifs;

static void notif_list_lock(void)
{
  if (InterlockedCompareExchange(&g_notif_lock_init, 1, 0) == 0) {
    InitializeCriticalSection(&g_notif_lock);
    InterlockedExchange(&g_notif_lock_init, 2);
  }
  else {
    while (InterlockedCompareExchange(&g_notif_lock_init, 2, 2) != 2) {
      Sleep(1);
    }
  }
  EnterCriticalSection(&g_notif_lock);
}

static void notif_list_unlock(void)
{
  LeaveCriticalSection(&g_notif_lock);
}

static DWORD WINAPI async_notif_worker(void *param)
{
  AsyncNotif *an = param;
  for (;;) {
    DWORD wait = WaitForSingleObject(an->stop_event, an->state.poll_ms);
    if (wait != WAIT_TIMEOUT) {
      break;
    }
    WList events = {};
    notif_poll(&an->state, &events);
    for (UINT i = 0; i < events.count; i++) {
      if (WaitForSingleObject(an->stop_event, 0) == WAIT_OBJECT_0) {
        break;
      }
      IWbemClassObject *co = nullptr;
      if (SUCCEEDED(wc_object(wo_clone(events.items[i]),
                              &IID_IWbemClassObject, (void **)&co))) {
        an->sink->lpVtbl->Indicate(an->sink, 1, &co);
        co->lpVtbl->Release(co);
      }
    }
    wl_free(&events);
  }
  finish(an->sink, WBEM_E_CALL_CANCELLED, nullptr);
  async_notif_release(an);
  return 0;
}

static void cancel_notifs_for(void *owner, IWbemObjectSink *sink)
{
  AsyncNotif *detached = nullptr;
  notif_list_lock();
  AsyncNotif **pp = &g_async_notifs;
  while (*pp) {
    AsyncNotif *cur = *pp;
    BOOL match = (owner && cur->owner == owner) || (sink && cur->sink == sink);
    if (match) {
      *pp = cur->next;
      cur->next = detached;
      detached = cur;
    }
    else {
      pp = &cur->next;
    }
  }
  notif_list_unlock();

  DWORD self = GetCurrentThreadId();
  while (detached) {
    AsyncNotif *cur = detached;
    detached = cur->next;
    SetEvent(cur->stop_event);
    if (cur->thread) {
      if (cur->thread_id != self) {
        WaitForSingleObject(cur->thread, 5000);
      }
      CloseHandle(cur->thread);
      cur->thread = nullptr;
    }
    async_notif_release(cur);
  }
}

static HRESULT STDMETHODCALLTYPE sv_ExecNotificationQuery(
  IWbemServices *This, const BSTR language, const BSTR query, LONG flags,
  IWbemContext *context, IEnumWbemClassObject **enumerator)
{
  (void)flags;
  (void)context;
  if (!enumerator) {
    return WBEM_E_INVALID_PARAMETER;
  }
  *enumerator = nullptr;
  ComNotifEnum *e = wb_alloc(sizeof(ComNotifEnum));
  if (!e) {
    return E_OUTOFMEMORY;
  }
  HRESULT hr = notif_init(SVC(This), language, query, &e->state);
  if (FAILED(hr)) {
    wb_free(e);
    return hr;
  }
  e->lpVtbl = &NOTIF_ENUM_VTBL;
  e->refs = 1;
  wc_security_init(&e->security, (IUnknown *)e);
  InitializeCriticalSection(&e->lock);
  InterlockedIncrement(&g_wbem_locks);
  *enumerator = (IEnumWbemClassObject *)e;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sv_ExecNotificationQueryAsync(
  IWbemServices *This, const BSTR language, const BSTR query, LONG flags,
  IWbemContext *context, IWbemObjectSink *sink)
{
  (void)flags;
  (void)context;
  if (!sink) {
    return WBEM_E_INVALID_PARAMETER;
  }
  AsyncNotif *an = wb_alloc(sizeof(AsyncNotif));
  if (!an) {
    return E_OUTOFMEMORY;
  }
  HRESULT hr = notif_init(SVC(This), language, query, &an->state);
  if (FAILED(hr)) {
    wb_free(an);
    return hr;
  }
  an->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!an->stop_event) {
    notif_free(&an->state);
    wb_free(an);
    return E_OUTOFMEMORY;
  }
  an->refs = 2;
  an->owner = SVC(This);
  an->sink = sink;
  sink->lpVtbl->AddRef(sink);
  InterlockedIncrement(&g_wbem_locks);

  HANDLE thread = CreateThread(
    nullptr, 0, async_notif_worker, an, 0, &an->thread_id);
  if (!thread) {
    an->refs = 1;
    async_notif_release(an);
    return WBEM_E_FAILED;
  }
  an->thread = thread;

  notif_list_lock();
  an->next = g_async_notifs;
  g_async_notifs = an;
  notif_list_unlock();
  return S_OK;
}

/* ------------------------------------------------------------------ methods */

static HRESULT system_security(WNs *ns, const WCHAR *method, WObj *in, WObj **out)
{
    WObj *class_object = wr_find_class(ns, L"__SystemSecurity");
    WMeth *m = class_object ? wo_meth(class_object, method) : nullptr;
    if (!m)
        return WBEM_E_METHOD_NOT_IMPLEMENTED;
    WObj *result = m->out ? wo_spawn(m->out) : wo_new(FALSE, L"__PARAMETERS", nullptr);
    DWORD status = 0;
    if (wb_eq(method, L"GetSD")) {
        PSECURITY_DESCRIPTOR sd;
        ULONG size;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(ns->sddl ? ns->sddl : DEFAULT_NAMESPACE_SD, 1, &sd, &size)) {
            DWORD length = GetSecurityDescriptorLength(sd);
            SAFEARRAY *array = SafeArrayCreateVector(VT_UI1, 0, length);
            void *data;
            if (array && SUCCEEDED(SafeArrayAccessData(array, &data))) {
                memcpy(data, sd, length);
                SafeArrayUnaccessData(array);
            }
            WProp *p = wo_prop(result, L"SD");
            if (p && array) {
                VariantClear(&p->value);
                p->value.vt = VT_ARRAY | VT_UI1;
                p->value.parray = array;
            }
            LocalFree(sd);
        } else {
            status = GetLastError();
        }
    } else if (wb_eq(method, L"SetSD")) {
        WProp *p = in ? wo_prop(in, L"SD") : nullptr;
        if (!p || !(p->value.vt & VT_ARRAY) || !p->value.parray) {
            wo_free(result);
            return WBEM_E_INVALID_METHOD_PARAMETERS;
        }
        void *data;
        LONG low, high;
        SafeArrayGetLBound(p->value.parray, 1, &low);
        SafeArrayGetUBound(p->value.parray, 1, &high);
        if (SUCCEEDED(SafeArrayAccessData(p->value.parray, &data))) {
            LPWSTR text;
            if (ConvertSecurityDescriptorToStringSecurityDescriptorW(data, 1, 0xF, &text, nullptr)) {
                wb_free(ns->sddl);
                ns->sddl = wb_wcsdup(text);
                wr_save();
                LocalFree(text);
            } else {
                status = GetLastError();
            }
            SafeArrayUnaccessData(p->value.parray);
        }
    }
    WProp *rv = wo_prop(result, L"ReturnValue");
    if (rv) {
        VariantClear(&rv->value);
        rv->value.vt = VT_I4;
        rv->value.lVal = (LONG)status;
    }
    *out = result;
    return S_OK;
}

static HRESULT exec_method(ComSvc *s, const WCHAR *object, const WCHAR *method, IWbemClassObject *in, IWbemClassObject **out)
{
    if (!object || !method)
        return WBEM_E_INVALID_PARAMETER;
    wr_lock();
    wr_write_begin();
    WNs *ns;
    WCHAR *relative = nullptr;
    HRESULT hr = resolve(s, object, &ns, &relative);
    WObj *result = nullptr;
    WObj *input = in ? wc_unwrap(in) : nullptr;
    if (SUCCEEDED(hr)) {
        WPath path;
        wp_init(&path);
        if (SUCCEEDED(wp_parse(&path, relative, WBEMPATH_CREATE_ACCEPT_ALL)) && path.class_name &&
            wb_eq(path.class_name, L"__SystemSecurity"))
            hr = system_security(ns, method, input, &result);
        else
            hr = wprov_exec(ns, relative, method, input, &result);
        wp_free(&path);
    }
    wb_free(relative);
    wr_write_end();
    wr_unlock();
    if (SUCCEEDED(hr)) {
        if (out)
            hr = wc_object(result, &IID_IWbemClassObject, (void **)out);
        else
            wo_free(result);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_ExecMethod(IWbemServices *This, const BSTR object, const BSTR method, LONG flags,
                                               IWbemContext *context, IWbemClassObject *in, IWbemClassObject **out,
                                               IWbemCallResult **result)
{
    IWbemClassObject *o = nullptr;
    HRESULT hr = exec_method(SVC(This), object, method, in, &o);
    if (result) {
        HRESULT made = result_for(hr, o, nullptr, result);
        if (FAILED(made)) {
            if (o)
                o->lpVtbl->Release(o);
            return made;
        }
    }
    if (out)
        *out = o;
    else if (o)
        o->lpVtbl->Release(o);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sv_ExecMethodAsync(IWbemServices *This, const BSTR object, const BSTR method, LONG flags,
                                                    IWbemContext *context, IWbemClassObject *in, IWbemObjectSink *sink)
{
    IWbemClassObject *o = nullptr;
    HRESULT hr = exec_method(SVC(This), object, method, in, &o);
    if (sink) {
        if (o)
            sink->lpVtbl->Indicate(sink, 1, &o);
        finish(sink, hr, nullptr);
    }
    if (o)
        o->lpVtbl->Release(o);
    return S_OK;
}

static const IWbemServicesVtbl SERVICES_VTBL = {
    sv_QueryInterface,     sv_AddRef,           sv_Release,         sv_OpenNamespace,      sv_CancelAsyncCall,
    sv_QueryObjectSink,    sv_GetObject,        sv_GetObjectAsync,  sv_PutClass,           sv_PutClassAsync,
    sv_DeleteClass,        sv_DeleteClassAsync, sv_CreateClassEnum, sv_CreateClassEnumAsync, sv_PutInstance,
    sv_PutInstanceAsync,   sv_DeleteInstance,   sv_DeleteInstanceAsync, sv_CreateInstanceEnum, sv_CreateInstanceEnumAsync,
    sv_ExecQuery,          sv_ExecQueryAsync,   sv_ExecNotificationQuery, sv_ExecNotificationQueryAsync, sv_ExecMethod,
    sv_ExecMethodAsync,
};

HRESULT wc_services_new(const WCHAR *ns, IWbemContext *context, IWbemServices **out)
{
    wr_lock();
    WNs *found = wr_find_ns(ns);
    WCHAR *path = found ? wb_wcsdup(found->path) : nullptr;
    wr_unlock();
    if (!path)
        return WBEM_E_INVALID_NAMESPACE;
    ComSvc *s = wb_alloc(sizeof(ComSvc));
    if (!s) {
        wb_free(path);
        return E_OUTOFMEMORY;
    }
    s->lpVtbl = &SERVICES_VTBL;
    s->refs = 1;
    wc_security_init(&s->security, (IUnknown *)s);
    s->ns = path;
    s->context = context;
    if (context)
        context->lpVtbl->AddRef(context);
    InterlockedIncrement(&g_wbem_locks);
    *out = (IWbemServices *)s;
    return S_OK;
}
