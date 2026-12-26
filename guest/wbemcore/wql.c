#include "wbemcore.h"

typedef enum QKind { Q_EOF, Q_WORD, Q_STRING, Q_NUMBER, Q_OP, Q_ERROR } QKind;

typedef struct QTok {
  QKind kind;
  WCHAR *text;
} QTok;

typedef struct Query {
  const WCHAR *src;
  SIZE_T pos;
  QTok tok;
  HRESULT error;
} Query;

static void q_free_tok(QTok *t)
{
  wb_free(t->text);
  t->text = nullptr;
}

static void q_next(Query *q)
{
  q_free_tok(&q->tok);
  while (q->src[q->pos] == ' ' || q->src[q->pos] == '\t' ||
         q->src[q->pos] == '\r' || q->src[q->pos] == '\n') {
    q->pos++;
  }
  WCHAR c = q->src[q->pos];
  if (!c) {
    q->tok.kind = Q_EOF;
    return;
  }
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
      c > 0x7F) {
    SIZE_T start = q->pos;
    while ((q->src[q->pos] >= 'a' && q->src[q->pos] <= 'z') ||
           (q->src[q->pos] >= 'A' && q->src[q->pos] <= 'Z') ||
           (q->src[q->pos] >= '0' && q->src[q->pos] <= '9') ||
           q->src[q->pos] == '_' || q->src[q->pos] > 0x7F ||
           (q->src[q->pos] == '.' && q->src[q->pos + 1] != ' ')) {
      q->pos++;
    }
    q->tok.kind = Q_WORD;
    q->tok.text = wb_wcsndup(q->src + start, q->pos - start);
    return;
  }
  if (c == '\'' || c == '"') {
    WBuf buf = {};
    q->pos++;
    for (;;) {
      WCHAR d = q->src[q->pos];
      if (!d) {
        wb_free(buf.text);
        q->tok.kind = Q_ERROR;
        return;
      }
      q->pos++;
      if (d == c) {
        break;
      }
      if (d == '\\' && q->src[q->pos]) {
        d = q->src[q->pos++];
        if (d == 'n') {
          d = '\n';
        }
        else if (d == 't') {
          d = '\t';
        }
      }
      wb_buf_addc(&buf, d);
    }
    q->tok.kind = Q_STRING;
    q->tok.text = wb_buf_take(&buf);
    return;
  }
  if ((c >= '0' && c <= '9') ||
      ((c == '-' || c == '+') && q->src[q->pos + 1] >= '0' &&
       q->src[q->pos + 1] <= '9')) {
    SIZE_T start = q->pos;
    q->pos++;
    while ((q->src[q->pos] >= '0' && q->src[q->pos] <= '9') ||
           q->src[q->pos] == '.' || q->src[q->pos] == 'x' ||
           q->src[q->pos] == 'X' ||
           (q->src[q->pos] >= 'a' && q->src[q->pos] <= 'f') ||
           (q->src[q->pos] >= 'A' && q->src[q->pos] <= 'F')) {
      q->pos++;
    }
    q->tok.kind = Q_NUMBER;
    q->tok.text = wb_wcsndup(q->src + start, q->pos - start);
    return;
  }
  SIZE_T start = q->pos++;
  if ((c == '<' && (q->src[q->pos] == '>' || q->src[q->pos] == '=')) ||
      (c == '>' && q->src[q->pos] == '=') ||
      (c == '!' && q->src[q->pos] == '=')) {
    q->pos++;
  }
  q->tok.kind = Q_OP;
  q->tok.text = wb_wcsndup(q->src + start, q->pos - start);
}

static BOOL q_word(Query *q, const WCHAR *word)
{
  return q->tok.kind == Q_WORD && wb_eq(q->tok.text, word);
}

static BOOL q_op(Query *q, const WCHAR *op)
{
  return q->tok.kind == Q_OP && !wcscmp(q->tok.text, op);
}

typedef enum NodeKind {
  N_AND,
  N_OR,
  N_NOT,
  N_COMPARE,
  N_ISNULL,
  N_ISA,
} NodeKind;

typedef struct Node {
  NodeKind kind;
  struct Node *left, *right;
  WCHAR *prop;
  WCHAR *op;
  WCHAR *literal;
  BOOL literal_is_string, literal_is_null, negate;
  BOOL literal_bool;
} Node;

static void node_free(Node *n)
{
  if (!n) {
    return;
  }
  node_free(n->left);
  node_free(n->right);
  wb_free(n->prop);
  wb_free(n->op);
  wb_free(n->literal);
  wb_free(n);
}

static Node *parse_or(Query *q);

static Node *new_node(NodeKind kind)
{
  Node *n = wb_alloc(sizeof(Node));
  n->kind = kind;
  return n;
}

static Node *parse_primary(Query *q)
{
  if (q_op(q, L"(")) {
    q_next(q);
    Node *inner = parse_or(q);
    if (!inner) {
      return nullptr;
    }
    if (!q_op(q, L")")) {
      q->error = WBEM_E_INVALID_QUERY;
      node_free(inner);
      return nullptr;
    }
    q_next(q);
    return inner;
  }
  if (q_word(q, L"NOT")) {
    q_next(q);
    Node *n = new_node(N_NOT);
    n->left = parse_primary(q);
    if (!n->left) {
      node_free(n);
      return nullptr;
    }
    return n;
  }
  if (q->tok.kind != Q_WORD) {
    q->error = WBEM_E_INVALID_QUERY;
    return nullptr;
  }
  WCHAR *prop = wb_wcsdup(q->tok.text);
  q_next(q);
  if (q_word(q, L"IS")) {
    q_next(q);
    Node *n = new_node(N_ISNULL);
    n->prop = prop;
    if (q_word(q, L"NOT")) {
      n->negate = TRUE;
      q_next(q);
    }
    if (!q_word(q, L"NULL")) {
      q->error = WBEM_E_INVALID_QUERY;
      node_free(n);
      return nullptr;
    }
    q_next(q);
    return n;
  }
  if (q_word(q, L"ISA")) {
    q_next(q);
    Node *n = new_node(N_ISA);
    n->prop = prop;
    if (q->tok.kind != Q_STRING && q->tok.kind != Q_WORD) {
      q->error = WBEM_E_INVALID_QUERY;
      node_free(n);
      return nullptr;
    }
    n->literal = wb_wcsdup(q->tok.text);
    q_next(q);
    return n;
  }
  Node *n = new_node(N_COMPARE);
  n->prop = prop;
  if (q_word(q, L"NOT")) {
    n->negate = TRUE;
    q_next(q);
  }
  if (q_word(q, L"LIKE")) {
    n->op = wb_wcsdup(L"LIKE");
    q_next(q);
  }
  else if (q->tok.kind == Q_OP &&
           (q_op(q, L"=") || q_op(q, L"<>") || q_op(q, L"!=") ||
            q_op(q, L"<") || q_op(q, L">") || q_op(q, L"<=") ||
            q_op(q, L">="))) {
    n->op = wb_wcsdup(q->tok.text);
    q_next(q);
  }
  else {
    q->error = WBEM_E_INVALID_QUERY;
    node_free(n);
    return nullptr;
  }
  if (q->tok.kind == Q_STRING) {
    n->literal_is_string = TRUE;
    n->literal = wb_wcsdup(q->tok.text);
  }
  else if (q->tok.kind == Q_NUMBER) {
    n->literal = wb_wcsdup(q->tok.text);
  }
  else if (q_word(q, L"TRUE") || q_word(q, L"FALSE")) {
    n->literal_bool = q_word(q, L"TRUE");
    n->literal = wb_wcsdup(q->tok.text);
  }
  else if (q_word(q, L"NULL")) {
    n->literal_is_null = TRUE;
  }
  else {
    q->error = WBEM_E_INVALID_QUERY;
    node_free(n);
    return nullptr;
  }
  q_next(q);
  return n;
}

static Node *parse_and(Query *q)
{
  Node *left = parse_primary(q);
  while (left && q_word(q, L"AND")) {
    q_next(q);
    Node *n = new_node(N_AND);
    n->left = left;
    n->right = parse_primary(q);
    left = n;
    if (!n->right) {
      node_free(left);
      return nullptr;
    }
  }
  return left;
}

static Node *parse_or(Query *q)
{
  Node *left = parse_and(q);
  while (left && q_word(q, L"OR")) {
    q_next(q);
    Node *n = new_node(N_OR);
    n->left = left;
    n->right = parse_and(q);
    left = n;
    if (!n->right) {
      node_free(left);
      return nullptr;
    }
  }
  return left;
}

static BOOL like(const WCHAR *text, const WCHAR *pattern)
{
  for (; *pattern; pattern++) {
    if (*pattern == '%') {
      while (pattern[1] == '%') {
        pattern++;
      }
      if (!pattern[1]) {
        return TRUE;
      }
      for (; *text; text++) {
        if (like(text, pattern + 1)) {
          return TRUE;
        }
      }
      return like(text, pattern + 1);
    }
    if (!*text) {
      return FALSE;
    }
    if (*pattern == '_') {
      text++;
      continue;
    }
    if (*pattern == '[') {
      const WCHAR *end = wcschr(pattern, ']');
      if (end) {
        BOOL negate = pattern[1] == '^';
        BOOL hit = FALSE;
        for (const WCHAR *s = pattern + 1 + (negate ? 1 : 0); s < end; s++) {
          if (s[1] == '-' && s + 2 < end) {
            if (towlower(*text) >= towlower(*s) &&
                towlower(*text) <= towlower(s[2])) {
              hit = TRUE;
            }
            s += 2;
          }
          else if (towlower(*s) == towlower(*text)) {
            hit = TRUE;
          }
        }
        if (hit == negate) {
          return FALSE;
        }
        text++;
        pattern = end;
        continue;
      }
    }
    if (towlower(*pattern) != towlower(*text)) {
      return FALSE;
    }
    text++;
  }
  return !*text;
}

static BOOL resolve_prop(
  const WObj *o, const WCHAR *name, VARIANT *value, CIMTYPE *type)
{
  wv_init(value);
  if (!o || !name || !*name) {
    return FALSE;
  }
  const WCHAR *dot = wcschr(name, L'.');
  if (dot) {
    WCHAR *head = wb_wcsndup(name, (SIZE_T)(dot - name));
    const WProp *p = wo_prop(o, head);
    wb_free(head);
    if (!p) {
      return FALSE;
    }
    if (wv_is_null(&p->value)) {
      if (type) {
        *type = CIM_STRING;
      }
      return TRUE;
    }
    if ((p->value.vt == VT_UNKNOWN || p->value.vt == VT_DISPATCH) &&
        p->value.punkVal) {
      WObj *inner = wc_unwrap((IWbemClassObject *)p->value.punkVal);
      if (inner) {
        return resolve_prop(inner, dot + 1, value, type);
      }
    }
    return FALSE;
  }
  const WProp *p = wo_prop(o, name);
  if (p) {
    if (type) {
      *type = p->type;
    }
    wv_copy(value, &p->value);
    return TRUE;
  }
  return wo_system_prop(o, name, value, type);
}

static BOOL compare_order(const WCHAR *op, int order)
{
  if (!wcscmp(op, L"=")) {
    return order == 0;
  }
  if (!wcscmp(op, L"<>") || !wcscmp(op, L"!=")) {
    return order != 0;
  }
  if (!wcscmp(op, L"<")) {
    return order < 0;
  }
  if (!wcscmp(op, L">")) {
    return order > 0;
  }
  if (!wcscmp(op, L"<=")) {
    return order <= 0;
  }
  if (!wcscmp(op, L">=")) {
    return order >= 0;
  }
  return FALSE;
}

static BOOL fetch_array_elem(
  SAFEARRAY *arr, VARTYPE elem_vt, LONG idx, VARIANT *out)
{
  VariantInit(out);
  HRESULT hr;
  if (elem_vt == VT_VARIANT) {
    hr = SafeArrayGetElement(arr, &idx, out);
  }
  else {
    out->vt = elem_vt;
    if (elem_vt == VT_BSTR || elem_vt == VT_UNKNOWN || elem_vt == VT_DISPATCH) {
      hr = SafeArrayGetElement(arr, &idx, &out->bstrVal);
    }
    else if (elem_vt == VT_R8 || elem_vt == VT_I8 || elem_vt == VT_UI8) {
      hr = SafeArrayGetElement(arr, &idx, &out->llVal);
    }
    else {
      hr = SafeArrayGetElement(arr, &idx, &out->lVal);
    }
  }
  if (FAILED(hr)) {
    VariantInit(out);
    return FALSE;
  }
  return TRUE;
}

static BOOL eval_array_like(const VARIANT *arr_val, const WCHAR *pattern)
{
  if (!(arr_val->vt & VT_ARRAY) || !arr_val->parray) {
    return FALSE;
  }
  LONG low = 0, high = -1;
  SafeArrayGetLBound(arr_val->parray, 1, &low);
  SafeArrayGetUBound(arr_val->parray, 1, &high);
  VARTYPE elem_vt = (VARTYPE)(arr_val->vt & VT_TYPEMASK);
  for (LONG i = low; i <= high; i++) {
    VARIANT elem;
    if (!fetch_array_elem(arr_val->parray, elem_vt, i, &elem)) {
      continue;
    }
    VARIANT text;
    wv_init(&text);
    BOOL hit = SUCCEEDED(wv_coerce(&text, &elem, CIM_STRING)) &&
      text.vt == VT_BSTR && text.bstrVal && like(text.bstrVal, pattern);
    VariantClear(&text);
    VariantClear(&elem);
    if (hit) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL eval_array_compare(
  const VARIANT *arr_val, const VARIANT *lit, CIMTYPE base, const WCHAR *op)
{
  BOOL is_neq = !wcscmp(op, L"<>") || !wcscmp(op, L"!=");
  if (!(arr_val->vt & VT_ARRAY) || !arr_val->parray) {
    return is_neq;
  }
  LONG low = 0, high = -1;
  SafeArrayGetLBound(arr_val->parray, 1, &low);
  SafeArrayGetUBound(arr_val->parray, 1, &high);
  VARTYPE elem_vt = (VARTYPE)(arr_val->vt & VT_TYPEMASK);
  for (LONG i = low; i <= high; i++) {
    VARIANT elem;
    if (!fetch_array_elem(arr_val->parray, elem_vt, i, &elem)) {
      continue;
    }
    VARIANT coerced;
    wv_init(&coerced);
    BOOL ok = SUCCEEDED(wv_coerce(&coerced, &elem, base));
    int order = 0;
    BOOL cmp = ok && wv_compare(&coerced, lit, base, &order);
    VariantClear(&coerced);
    VariantClear(&elem);
    if (!cmp) {
      continue;
    }
    if (is_neq) {
      if (order == 0) {
        return FALSE;
      }
    }
    else if (compare_order(op, order)) {
      return TRUE;
    }
  }
  return is_neq;
}

static HRESULT eval_compare(const Node *n, const WObj *o, BOOL *result)
{
  VARIANT value;
  CIMTYPE type = CIM_STRING;
  if (!resolve_prop(o, n->prop, &value, &type)) {
    return WBEM_E_INVALID_QUERY;
  }
  BOOL answer = FALSE;
  if (n->literal_is_null) {
    BOOL null = wv_is_null(&value);
    answer = !wcscmp(n->op, L"=") ? null : !null;
  }
  else if (!wv_is_null(&value)) {
    BOOL is_arr = (type & CIM_FLAG_ARRAY) != 0 || (value.vt & VT_ARRAY) != 0;
    if (!wcscmp(n->op, L"LIKE")) {
      if (is_arr) {
        answer = eval_array_like(&value, n->literal);
      }
      else {
        VARIANT text;
        wv_init(&text);
        if (SUCCEEDED(wv_coerce(&text, &value, CIM_STRING)) &&
            text.vt == VT_BSTR && text.bstrVal) {
          answer = like(text.bstrVal, n->literal);
        }
        VariantClear(&text);
      }
    }
    else {
      VARIANT raw, lit;
      VariantInit(&raw);
      wv_init(&lit);
      raw.vt = VT_BSTR;
      raw.bstrVal = SysAllocString(n->literal);
      CIMTYPE base = type & ~CIM_FLAG_ARRAY;
      HRESULT hr = wv_coerce(&lit, &raw, base);
      VariantClear(&raw);
      if (FAILED(hr)) {
        VariantClear(&value);
        return WBEM_E_INVALID_QUERY;
      }
      if (is_arr) {
        answer = eval_array_compare(&value, &lit, base, n->op);
      }
      else {
        int order = 0;
        if (wv_compare(&value, &lit, base, &order)) {
          answer = compare_order(n->op, order);
        }
      }
      VariantClear(&lit);
    }
  }
  VariantClear(&value);
  *result = n->negate ? !answer : answer;
  return S_OK;
}

static HRESULT eval(const Node *n, const WObj *o, BOOL *result)
{
  BOOL a, b;
  HRESULT hr;
  switch (n->kind) {
    case N_AND:
    case N_OR:
      hr = eval(n->left, o, &a);
      if (FAILED(hr)) {
        return hr;
      }
      if (n->kind == N_AND && !a) {
        *result = FALSE;
        return S_OK;
      }
      if (n->kind == N_OR && a) {
        *result = TRUE;
        return S_OK;
      }
      hr = eval(n->right, o, &b);
      *result = b;
      return hr;
    case N_NOT:
      hr = eval(n->left, o, &a);
      *result = !a;
      return hr;
    case N_ISNULL: {
      VARIANT value;
      if (!resolve_prop(o, n->prop, &value, nullptr)) {
        return WBEM_E_INVALID_QUERY;
      }
      BOOL null = wv_is_null(&value);
      VariantClear(&value);
      *result = n->negate ? !null : null;
      return S_OK;
    }
    case N_ISA: {
      if (wb_eq(n->prop, L"__CLASS") || wb_eq(n->prop, L"__THIS")) {
        *result = wo_inherits(o, n->literal);
        return S_OK;
      }
      VARIANT value;
      if (!resolve_prop(o, n->prop, &value, nullptr)) {
        return WBEM_E_INVALID_QUERY;
      }
      BOOL match = FALSE;
      if ((value.vt == VT_UNKNOWN || value.vt == VT_DISPATCH) &&
          value.punkVal) {
        WObj *inner = wc_unwrap((IWbemClassObject *)value.punkVal);
        if (inner) {
          match = wo_inherits(inner, n->literal);
        }
      }
      else if (value.vt == VT_BSTR && value.bstrVal) {
        match = wb_eq(value.bstrVal, n->literal);
      }
      VariantClear(&value);
      *result = match;
      return S_OK;
    }
    case N_COMPARE:
      return eval_compare(n, o, result);
  }
  return WBEM_E_INVALID_QUERY;
}

void *wq_compile_where(const WCHAR *text, HRESULT *hr_out)
{
  if (hr_out) {
    *hr_out = S_OK;
  }
  if (!text || !*text) {
    return nullptr;
  }
  Query q = {};
  q.src = text;
  q_next(&q);
  Node *root = parse_or(&q);
  HRESULT hr = S_OK;
  if (!root) {
    hr = FAILED(q.error) ? q.error : WBEM_E_INVALID_QUERY;
  }
  else if (q.tok.kind != Q_EOF) {
    hr = WBEM_E_INVALID_QUERY;
    node_free(root);
    root = nullptr;
  }
  q_free_tok(&q.tok);
  if (hr_out) {
    *hr_out = hr;
  }
  return root;
}

HRESULT wq_eval_compiled(const void *compiled, const WObj *o, BOOL *result)
{
  if (!compiled) {
    *result = TRUE;
    return S_OK;
  }
  return eval((const Node *)compiled, o, result);
}

void wq_free_compiled(void *compiled)
{
  node_free((Node *)compiled);
}

typedef struct SelectState {
  Node *where;
  WCHAR **select;
  UINT select_count;
  BOOL all;
  BOOL take_ownership;
  WEmit emit;
  void *context;
  HRESULT error;
} SelectState;

static BOOL selected(const SelectState *s, const WCHAR *name)
{
  for (UINT i = 0; i < s->select_count; i++) {
    if (wb_eq(s->select[i], name)) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL select_emit(void *context, WObj *object)
{
  SelectState *s = context;
  BOOL keep = TRUE;
  if (s->where) {
    HRESULT hr = eval(s->where, object, &keep);
    if (FAILED(hr)) {
      s->error = hr;
      return FALSE;
    }
  }
  if (!keep) {
    return TRUE;
  }
  if (s->all) {
    return s->emit(s->context, object);
  }
  WObj *trimmed = wo_clone(object);
  for (UINT i = trimmed->prop_count; i-- > 0;) {
    WProp *p = &trimmed->props[i];
    if (!selected(s, p->name) && !wq_true(&p->quals, L"key")) {
      wo_remove_prop(trimmed, p->name);
    }
  }
  BOOL more = s->emit(s->context, trimmed);
  wo_free(trimmed);
  return more;
}

BOOL wq_emit_owned(WEmit emit, void *context, WObj **owned)
{
  if (emit == select_emit) {
    SelectState *s = context;
    if (s->take_ownership && s->all && !s->where && s->select_count == 0 && s->emit == wl_emit) {
      if (wl_take(s->context, owned))
        return TRUE;
      s->error = WBEM_E_OUT_OF_MEMORY;
      return FALSE;
    }
  }
  return emit(context, *owned);
}

typedef struct AssocQuery {
  BOOL is_assoc;
  WCHAR *target_path;
  WCHAR *assoc_class;
  WCHAR *result_class;
  WCHAR *role;
  WCHAR *result_role;
  WCHAR *req_qual;
  WCHAR *req_assoc_qual;
  BOOL class_defs_only;
  BOOL schema_only;
} AssocQuery;

static void assoc_query_free(AssocQuery *aq)
{
  wb_free(aq->target_path);
  wb_free(aq->assoc_class);
  wb_free(aq->result_class);
  wb_free(aq->role);
  wb_free(aq->result_role);
  wb_free(aq->req_qual);
  wb_free(aq->req_assoc_qual);
  memset(aq, 0, sizeof(*aq));
}

static BOOL read_braced_path(Query *q, WCHAR **out)
{
  if (!q_op(q, L"{")) {
    return FALSE;
  }
  SIZE_T start = q->pos;
  BOOL in_quote = FALSE;
  WCHAR quote = 0;
  while (q->src[q->pos]) {
    WCHAR c = q->src[q->pos];
    if (in_quote) {
      if (c == L'\\' && q->src[q->pos + 1]) {
        q->pos += 2;
        continue;
      }
      if (c == quote) {
        in_quote = FALSE;
      }
      q->pos++;
      continue;
    }
    if (c == L'"' || c == L'\'') {
      in_quote = TRUE;
      quote = c;
      q->pos++;
      continue;
    }
    if (c == L'}') {
      SIZE_T end = q->pos;
      while (start < end && (q->src[start] == L' ' || q->src[start] == L'\t')) {
        start++;
      }
      while (end > start &&
             (q->src[end - 1] == L' ' || q->src[end - 1] == L'\t')) {
        end--;
      }
      *out = wb_wcsndup(q->src + start, end - start);
      q->pos++;
      q_next(q);
      return TRUE;
    }
    q->pos++;
  }
  return FALSE;
}

static BOOL parse_assoc_kv(Query *q, WCHAR **slot)
{
  q_next(q);
  if (!q_op(q, L"=")) {
    return FALSE;
  }
  q_next(q);
  if (q->tok.kind != Q_WORD && q->tok.kind != Q_STRING) {
    return FALSE;
  }
  wb_free(*slot);
  *slot = wb_wcsdup(q->tok.text);
  q_next(q);
  return TRUE;
}

static HRESULT parse_assoc_query(Query *q, BOOL is_assoc, AssocQuery *aq)
{
  memset(aq, 0, sizeof(*aq));
  aq->is_assoc = is_assoc;
  q_next(q);
  if (!q_word(q, L"OF")) {
    return WBEM_E_INVALID_QUERY;
  }
  q_next(q);
  if (!read_braced_path(q, &aq->target_path) || !aq->target_path ||
      !*aq->target_path) {
    return WBEM_E_INVALID_QUERY;
  }
  if (q_word(q, L"WHERE")) {
    q_next(q);
    if (q->tok.kind == Q_EOF) {
      return WBEM_E_INVALID_QUERY;
    }
    while (q->tok.kind != Q_EOF) {
      if (is_assoc && q_word(q, L"AssocClass")) {
        if (!parse_assoc_kv(q, &aq->assoc_class)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (q_word(q, L"ResultClass")) {
        if (!parse_assoc_kv(q, &aq->result_class)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (q_word(q, L"Role")) {
        if (!parse_assoc_kv(q, &aq->role)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (is_assoc && q_word(q, L"ResultRole")) {
        if (!parse_assoc_kv(q, &aq->result_role)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (q_word(q, L"RequiredQualifier")) {
        if (!parse_assoc_kv(q, &aq->req_qual)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (is_assoc && q_word(q, L"RequiredAssocQualifier")) {
        if (!parse_assoc_kv(q, &aq->req_assoc_qual)) {
          return WBEM_E_INVALID_QUERY;
        }
      }
      else if (q_word(q, L"ClassDefsOnly")) {
        aq->class_defs_only = TRUE;
        q_next(q);
      }
      else if (q_word(q, L"SchemaOnly")) {
        aq->schema_only = TRUE;
        q_next(q);
      }
      else {
        return WBEM_E_INVALID_QUERY;
      }
    }
  }
  if (q->tok.kind != Q_EOF) {
    return WBEM_E_INVALID_QUERY;
  }
  if (aq->class_defs_only && aq->schema_only) {
    return WBEM_E_INVALID_QUERY;
  }
  return S_OK;
}

static const WCHAR *ref_target_class(const WProp *p)
{
  const WQual *q = wq_find(&p->quals, L"CIMTYPE");
  if (!q || q->value.vt != VT_BSTR || !q->value.bstrVal) {
    return nullptr;
  }
  if (!_wcsnicmp(q->value.bstrVal, L"ref:", 4) && q->value.bstrVal[4]) {
    return q->value.bstrVal + 4;
  }
  return nullptr;
}

static BOOL wpath_equal(const WPath *a, const WPath *b)
{
  if (!a->class_name || !b->class_name ||
      !wb_eq(a->class_name, b->class_name)) {
    return FALSE;
  }
  if (a->singleton || b->singleton) {
    return a->singleton == b->singleton;
  }
  if (a->key_count != b->key_count) {
    return FALSE;
  }
  for (UINT i = 0; i < a->key_count; i++) {
    const WKey *ka = &a->keys[i];
    const WKey *kb = nullptr;
    if (ka->name) {
      for (UINT j = 0; j < b->key_count; j++) {
        if (b->keys[j].name && wb_eq(ka->name, b->keys[j].name)) {
          kb = &b->keys[j];
          break;
        }
      }
    }
    if (!kb && i < b->key_count) {
      kb = &b->keys[i];
    }
    if (!kb) {
      return FALSE;
    }
    VARIANT va, vb;
    wv_init(&va);
    wv_init(&vb);
    CIMTYPE ct = ka->type ? ka->type : CIM_STRING;
    BOOL ok = SUCCEEDED(wv_coerce(&va, &ka->value, ct)) &&
      SUCCEEDED(wv_coerce(&vb, &kb->value, ct));
    int order = 1;
    BOOL same = ok && wv_compare(&va, &vb, ct, &order) && order == 0;
    VariantClear(&va);
    VariantClear(&vb);
    if (!same) {
      return FALSE;
    }
  }
  return TRUE;
}

typedef struct SeenSet {
  WCHAR **items;
  UINT count;
  UINT cap;
} SeenSet;

static BOOL seen_add(SeenSet *set, const WCHAR *key)
{
  if (!key) {
    return TRUE;
  }
  for (UINT i = 0; i < set->count; i++) {
    if (wb_eq(set->items[i], key)) {
      return FALSE;
    }
  }
  WB_GROW(set->items, set->count, set->cap);
  set->items[set->count++] = wb_wcsdup(key);
  return TRUE;
}

static void seen_free(SeenSet *set)
{
  for (UINT i = 0; i < set->count; i++) {
    wb_free(set->items[i]);
  }
  wb_free(set->items);
  memset(set, 0, sizeof(*set));
}

static BOOL class_matches_ref(WNs *ns, const WObj *cls, const WCHAR *ref_name)
{
  if (!ref_name || !*ref_name) {
    return TRUE;
  }
  if (wo_inherits(cls, ref_name)) {
    return TRUE;
  }
  WObj *ref_cls = wr_find_class(ns, ref_name);
  return ref_cls && wo_inherits(ref_cls, cls->name);
}

static HRESULT exec_assoc_schema(
  WNs *ns, const WObj *target_cls, const AssocQuery *aq, WEmit emit,
  void *context)
{
  SeenSet seen = {};
  BOOL more = TRUE;
  for (UINT i = 0; i < ns->class_count && more; i++) {
    WObj *cls = ns->classes[i];
    if (!wq_true(&cls->quals, L"Association")) {
      continue;
    }
    if (aq->assoc_class && !wo_inherits(cls, aq->assoc_class)) {
      continue;
    }
    if (aq->req_assoc_qual && !wq_find(&cls->quals, aq->req_assoc_qual)) {
      continue;
    }
    for (UINT p = 0; p < cls->prop_count && more; p++) {
      const WProp *src_p = &cls->props[p];
      if ((src_p->type & ~CIM_FLAG_ARRAY) != CIM_REFERENCE) {
        continue;
      }
      if (aq->role && !wb_eq(src_p->name, aq->role)) {
        continue;
      }
      if (!class_matches_ref(ns, target_cls, ref_target_class(src_p))) {
        continue;
      }
      if (!aq->is_assoc) {
        if (aq->result_class && !wo_inherits(cls, aq->result_class)) {
          continue;
        }
        if (aq->req_qual && !wq_find(&cls->quals, aq->req_qual)) {
          continue;
        }
        if (seen_add(&seen, cls->name)) {
          more = emit(context, cls);
        }
        break;
      }
      for (UINT q = 0; q < cls->prop_count && more; q++) {
        if (q == p) {
          continue;
        }
        const WProp *dst_p = &cls->props[q];
        if ((dst_p->type & ~CIM_FLAG_ARRAY) != CIM_REFERENCE) {
          continue;
        }
        if (aq->result_role && !wb_eq(dst_p->name, aq->result_role)) {
          continue;
        }
        const WCHAR *dst_name = ref_target_class(dst_p);
        WObj *dst_cls = dst_name ? wr_find_class(ns, dst_name) : nullptr;
        if (!dst_cls) {
          continue;
        }
        if (aq->result_class && !wo_inherits(dst_cls, aq->result_class)) {
          continue;
        }
        if (aq->req_qual && !wq_find(&dst_cls->quals, aq->req_qual)) {
          continue;
        }
        if (seen_add(&seen, dst_cls->name)) {
          more = emit(context, dst_cls);
        }
      }
    }
  }
  seen_free(&seen);
  return S_OK;
}

static HRESULT exec_assoc(
  WNs *ns, const AssocQuery *aq, WEmit emit, void *context)
{
  WPath target_path;
  wp_init(&target_path);
  HRESULT hr = wp_parse(
    &target_path, aq->target_path, WBEMPATH_CREATE_ACCEPT_ALL);
  if (FAILED(hr) || !target_path.has_class || !target_path.class_name) {
    wp_free(&target_path);
    return WBEM_E_INVALID_OBJECT_PATH;
  }
  WNs *target_ns = ns;
  if (target_path.ns_count) {
    WCHAR *ns_name = wp_text(&target_path, WBEMPATH_GET_NAMESPACE_ONLY);
    target_ns = wr_find_ns(ns_name);
    wb_free(ns_name);
    if (!target_ns) {
      wp_free(&target_path);
      return WBEM_E_INVALID_NAMESPACE;
    }
  }
  WObj *target_cls = wr_find_class(target_ns, target_path.class_name);
  if (!target_cls) {
    wp_free(&target_path);
    return WBEM_E_INVALID_CLASS;
  }
  if (aq->schema_only || (!target_path.key_count && !target_path.singleton)) {
    hr = exec_assoc_schema(target_ns, target_cls, aq, emit, context);
    wp_free(&target_path);
    return hr;
  }
  WCHAR *rel = wp_text(&target_path, WBEMPATH_GET_RELATIVE_ONLY);
  WObj *src_obj = nullptr;
  hr = rel ? wprov_get(target_ns, rel, &src_obj) : WBEM_E_INVALID_OBJECT_PATH;
  wb_free(rel);
  if (FAILED(hr)) {
    wp_free(&target_path);
    return hr;
  }
  WCHAR *src_rel = wo_relpath(src_obj);
  WPath src_canon;
  wp_init(&src_canon);
  if (src_rel) {
    wp_parse(&src_canon, src_rel, WBEMPATH_CREATE_ACCEPT_ALL);
  }
  else {
    wp_copy(&src_canon, &target_path);
  }
  wb_free(src_rel);
  wo_free(src_obj);
  wp_free(&target_path);

  SeenSet seen = {};
  BOOL more = TRUE;
  for (UINT i = 0; i < target_ns->class_count && more; i++) {
    WObj *cls = target_ns->classes[i];
    if (!wq_true(&cls->quals, L"Association") ||
        wq_true(&cls->quals, L"abstract")) {
      continue;
    }
    if (aq->assoc_class && !wo_inherits(cls, aq->assoc_class)) {
      continue;
    }
    if (aq->req_assoc_qual && !wq_find(&cls->quals, aq->req_assoc_qual)) {
      continue;
    }
    WList insts = {};
    wprov_enum(target_ns, cls->name, FALSE, wl_emit, &insts);
    for (UINT k = 0; k < insts.count && more; k++) {
      WObj *assoc = insts.items[k];
      for (UINT p = 0; p < assoc->prop_count && more; p++) {
        const WProp *src_p = &assoc->props[p];
        if ((src_p->type & ~CIM_FLAG_ARRAY) != CIM_REFERENCE ||
            src_p->value.vt != VT_BSTR || !src_p->value.bstrVal) {
          continue;
        }
        if (aq->role && !wb_eq(src_p->name, aq->role)) {
          continue;
        }
        WPath rp;
        wp_init(&rp);
        BOOL matched = SUCCEEDED(
                         wp_parse(
                           &rp, src_p->value.bstrVal,
                           WBEMPATH_CREATE_ACCEPT_ALL)) &&
          wpath_equal(&rp, &src_canon);
        wp_free(&rp);
        if (!matched) {
          continue;
        }
        if (!aq->is_assoc) {
          if (aq->result_class && !wo_inherits(assoc, aq->result_class)) {
            continue;
          }
          if (aq->req_qual && !wq_find(&cls->quals, aq->req_qual)) {
            continue;
          }
          if (aq->class_defs_only) {
            if (seen_add(&seen, cls->name)) {
              more = emit(context, cls);
            }
          }
          else {
            WCHAR *arel = wo_relpath(assoc);
            if (seen_add(&seen, arel ? arel : assoc->name)) {
              more = emit(context, assoc);
            }
            wb_free(arel);
          }
          break;
        }
        for (UINT q = 0; q < assoc->prop_count && more; q++) {
          if (q == p) {
            continue;
          }
          const WProp *dst_p = &assoc->props[q];
          if ((dst_p->type & ~CIM_FLAG_ARRAY) != CIM_REFERENCE ||
              dst_p->value.vt != VT_BSTR || !dst_p->value.bstrVal) {
            continue;
          }
          if (aq->result_role && !wb_eq(dst_p->name, aq->result_role)) {
            continue;
          }
          WPath dp;
          wp_init(&dp);
          if (FAILED(
                wp_parse(
                  &dp, dst_p->value.bstrVal, WBEMPATH_CREATE_ACCEPT_ALL))) {
            wp_free(&dp);
            continue;
          }
          WNs *dst_ns = target_ns;
          if (dp.ns_count) {
            WCHAR *dn = wp_text(&dp, WBEMPATH_GET_NAMESPACE_ONLY);
            dst_ns = wr_find_ns(dn);
            wb_free(dn);
          }
          WCHAR *drel = wp_text(&dp, WBEMPATH_GET_RELATIVE_ONLY);
          wp_free(&dp);
          WObj *dst_obj = nullptr;
          if (dst_ns && drel &&
              SUCCEEDED(wprov_get(dst_ns, drel, &dst_obj)) && dst_obj) {
            WObj *dst_cls = wr_find_class(dst_ns, dst_obj->name);
            BOOL ok = TRUE;
            if (aq->result_class && !wo_inherits(dst_obj, aq->result_class)) {
              ok = FALSE;
            }
            if (ok && aq->req_qual &&
                (!dst_cls || !wq_find(&dst_cls->quals, aq->req_qual))) {
              ok = FALSE;
            }
            if (ok) {
              if (aq->class_defs_only) {
                if (dst_cls && seen_add(&seen, dst_cls->name)) {
                  more = emit(context, dst_cls);
                }
              }
              else {
                WCHAR *key = wo_relpath(dst_obj);
                if (seen_add(&seen, key ? key : dst_obj->name)) {
                  more = emit(context, dst_obj);
                }
                wb_free(key);
              }
            }
            wo_free(dst_obj);
          }
          wb_free(drel);
        }
      }
    }
    wl_free(&insts);
  }
  seen_free(&seen);
  wp_free(&src_canon);
  return S_OK;
}

HRESULT wq_execute(
  WNs *ns, const WCHAR *text, LONG flags, WEmit emit, void *context, BOOL take_ownership)
{
  (void)flags;
  Query q = {};
  q.src = text;
  q_next(&q);
  HRESULT hr = S_OK;
  SelectState state = {};
  state.take_ownership = take_ownership;
  state.emit = emit;
  state.context = context;
  WCHAR *class_name = nullptr;
  if (q_word(&q, L"SELECT")) {
    q_next(&q);
    if (q_op(&q, L"*")) {
      state.all = TRUE;
      q_next(&q);
    }
    else {
      for (;;) {
        if (q.tok.kind != Q_WORD) {
          hr = WBEM_E_INVALID_QUERY;
          break;
        }
        state.select = wb_realloc(
          state.select, (state.select_count + 1) * sizeof(WCHAR *));
        state.select[state.select_count++] = wb_wcsdup(q.tok.text);
        q_next(&q);
        if (q_op(&q, L",")) {
          q_next(&q);
          continue;
        }
        break;
      }
      for (UINT i = 0; i < state.select_count; i++) {
        if (!wcscmp(state.select[i], L"*")) {
          state.all = TRUE;
        }
      }
    }
    if (SUCCEEDED(hr) && !q_word(&q, L"FROM")) {
      hr = WBEM_E_INVALID_QUERY;
    }
    if (SUCCEEDED(hr)) {
      q_next(&q);
      if (q.tok.kind != Q_WORD) {
        hr = WBEM_E_INVALID_QUERY;
      }
      else {
        class_name = wb_wcsdup(q.tok.text);
      }
      q_next(&q);
    }
    if (SUCCEEDED(hr) && q_word(&q, L"WHERE")) {
      q_next(&q);
      state.where = parse_or(&q);
      if (!state.where) {
        hr = FAILED(q.error) ? q.error : WBEM_E_INVALID_QUERY;
      }
    }
    if (SUCCEEDED(hr) && q.tok.kind != Q_EOF) {
      hr = WBEM_E_INVALID_QUERY;
    }
  }
  else if (q_word(&q, L"ASSOCIATORS") || q_word(&q, L"REFERENCES")) {
    BOOL is_assoc = q_word(&q, L"ASSOCIATORS");
    AssocQuery aq;
    hr = parse_assoc_query(&q, is_assoc, &aq);
    if (SUCCEEDED(hr)) {
      hr = exec_assoc(ns, &aq, emit, context);
    }
    assoc_query_free(&aq);
    q_free_tok(&q.tok);
    return hr;
  }
  else {
    hr = WBEM_E_INVALID_QUERY;
  }
  if (SUCCEEDED(hr) && q.tok.kind == Q_ERROR) {
    hr = WBEM_E_INVALID_QUERY;
  }
  if (SUCCEEDED(hr)) {
    if (!wr_find_class(ns, class_name)) {
      hr = WBEM_E_INVALID_CLASS;
    }
    else {
      hr = wprov_enum(ns, class_name, TRUE, select_emit, &state);
      if (SUCCEEDED(hr) && FAILED(state.error)) {
        hr = state.error;
      }
    }
  }
  node_free(state.where);
  for (UINT i = 0; i < state.select_count; i++) {
    wb_free(state.select[i]);
  }
  wb_free(state.select);
  wb_free(class_name);
  q_free_tok(&q.tok);
  return hr;
}
