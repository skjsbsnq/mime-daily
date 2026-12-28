/*
 * the typed values of headers: one object of this file for each class of Windows.Web.Http.Headers, its fields read
 * and written through its interface, its parameters kept as a vector of name value pairs, written back as the text
 * of a header. a value in a collection bound to a header tells the collection when it changes, which writes the
 * header again. texts are parsed as RFC 9110 has them: tokens, quoted strings, parameters after ";", lists split on
 * ",", the cookie header on ";" and products on spaces.
 */
#include "windows_web_http_private.h"
#include <rtl.h>

typedef struct VALUE_WATCHER {
    void (*Callback)(void *context);
    void *Context;
    UINT32 Count;
} VALUE_WATCHER;

struct VALUE {
    WRT_AGILE Object;
    VALUE_KIND Kind;
    SRWLOCK Lock;
    WCHAR *A, *B;
    BOOL HasB, HasQuality, HasDate, HasDelta;
    double Quality;
    INT64 Date, Delta;
    IUnknown *Parameters, *Product;
    VALUE_WATCHER *Watchers;
    UINT32 WatcherCount, WatcherCapacity;
};

static VALUE *value_of(void *iface)
{
    return (VALUE *)((WRT_IFACE *)iface)->Owner;
}

static WCHAR *dup(const WCHAR *text, SIZE_T length)
{
    WCHAR *out = HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(WCHAR));
    if (out) {
        if (length)
            memcpy(out, text, length * sizeof(WCHAR));
        out[length] = 0;
    }
    return out;
}

static WCHAR *dup_string(HSTRING s)
{
    UINT32 n;
    const WCHAR *text = WindowsGetStringRawBuffer(s, &n);
    return dup(text, n);
}

static void changed(VALUE *v)
{
    VALUE_WATCHER stack[8];
    VALUE_WATCHER *copy = stack;
    UINT32 count = 0;
    AcquireSRWLockShared(&v->Lock);
    if (v->WatcherCount > RTL_NUMBER_OF(stack))
        copy = HeapAlloc(GetProcessHeap(), 0, v->WatcherCount * sizeof(*copy));
    if (!copy) {
        ReleaseSRWLockShared(&v->Lock);
        return;
    }
    /* bound.c registers vectors with WRT_AGILE first. Unwatch needs this
     * lock, so we can pin live vectors here without reviving a dying one. */
    for (UINT32 i = 0; i < v->WatcherCount; i++)
        if (WrtAgileTryAddRef(v->Watchers[i].Context))
            copy[count++] = v->Watchers[i];
    ReleaseSRWLockShared(&v->Lock);
    for (UINT32 i = 0; i < count; i++) {
        copy[i].Callback(copy[i].Context);
        WrtAgileRelease((WRT_IFACE *)WrtAgileIface(copy[i].Context));
    }
    if (copy != stack)
        HeapFree(GetProcessHeap(), 0, copy);
}

void HttpValueWatch(VALUE *v, void (*callback)(void *context), void *context)
{
    if (!callback)
        return;
    AcquireSRWLockExclusive(&v->Lock);
    for (UINT32 i = 0; i < v->WatcherCount; i++) {
        if (v->Watchers[i].Callback == callback && v->Watchers[i].Context == context) {
            v->Watchers[i].Count++;
            ReleaseSRWLockExclusive(&v->Lock);
            return;
        }
    }
    if (v->WatcherCount == v->WatcherCapacity) {
        UINT32 cap = v->WatcherCapacity ? v->WatcherCapacity * 2 : 4;
        if (cap <= v->WatcherCapacity || (SIZE_T)cap > (SIZE_T)-1 / sizeof(*v->Watchers)) {
            ReleaseSRWLockExclusive(&v->Lock);
            return;
        }
        VALUE_WATCHER *grown = v->Watchers ? HeapReAlloc(GetProcessHeap(), 0, v->Watchers, cap * sizeof(*grown))
                                           : HeapAlloc(GetProcessHeap(), 0, cap * sizeof(*grown));
        if (!grown) {
            ReleaseSRWLockExclusive(&v->Lock);
            return;
        }
        v->Watchers = grown;
        v->WatcherCapacity = cap;
    }
    v->Watchers[v->WatcherCount++] = (VALUE_WATCHER){callback, context, 1};
    ReleaseSRWLockExclusive(&v->Lock);
}

void HttpValueUnwatch(VALUE *v, void (*callback)(void *context), void *context)
{
    if (!callback)
        return;
    AcquireSRWLockExclusive(&v->Lock);
    for (UINT32 i = 0; i < v->WatcherCount; i++) {
        if (v->Watchers[i].Callback == callback && v->Watchers[i].Context == context) {
            if (--v->Watchers[i].Count == 0) {
                memmove(&v->Watchers[i], &v->Watchers[i + 1], (v->WatcherCount - i - 1) * sizeof(*v->Watchers));
                v->WatcherCount--;
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&v->Lock);
}

static void parameters_changed(void *context)
{
    changed(context);
}

/* ------------------------------------------------------------------ text */

typedef struct TEXT {
    WCHAR *Data;
    SIZE_T Length, Capacity;
    BOOL Failed;
} TEXT;

static void put(TEXT *t, const WCHAR *s, SIZE_T n)
{
    if (t->Failed || !n)
        return;
    if (t->Length + n + 1 > t->Capacity) {
        SIZE_T capacity = t->Capacity ? t->Capacity * 2 : 64;
        while (capacity < t->Length + n + 1)
            capacity *= 2;
        WCHAR *grown = t->Data ? HeapReAlloc(GetProcessHeap(), 0, t->Data, capacity * sizeof(WCHAR))
                               : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(WCHAR));
        if (!grown) {
            t->Failed = TRUE;
            return;
        }
        t->Data = grown;
        t->Capacity = capacity;
    }
    memcpy(t->Data + t->Length, s, n * sizeof(WCHAR));
    t->Length += n;
    t->Data[t->Length] = 0;
}

static void puts_(TEXT *t, const WCHAR *s)
{
    if (s)
        put(t, s, wcslen(s));
}

static WCHAR *text_done(TEXT *t)
{
    if (t->Failed) {
        HeapFree(GetProcessHeap(), 0, t->Data);
        return nullptr;
    }
    return t->Data ? t->Data : dup(L"", 0);
}

/* a quality of at most three decimals, written without trailing zeros. */
static void write_quality(TEXT *t, double q)
{
    int thousandths = (int)(q * 1000 + 0.5);
    WCHAR text[8];
    if (thousandths >= 1000) {
        puts_(t, L"1");
        return;
    }
    text[0] = L'0';
    int n = 1;
    if (thousandths) {
        text[n++] = L'.';
        text[n++] = (WCHAR)(L'0' + thousandths / 100);
        text[n++] = (WCHAR)(L'0' + thousandths / 10 % 10);
        text[n++] = (WCHAR)(L'0' + thousandths % 10);
        while (text[n - 1] == L'0')
            n--;
    }
    put(t, text, (SIZE_T)n);
}

static BOOL is_tchar(WCHAR c)
{
    return c > 0x20 && c < 0x7F && !wcschr(L"()<>@,;:\\\"/[]?={}", c);
}

static BOOL is_token(const WCHAR *s)
{
    if (!s || !*s)
        return FALSE;
    for (; *s; s++)
        if (!is_tchar(*s))
            return FALSE;
    return TRUE;
}

/* a token as it is, anything else as a quoted string. */
static void put_word(TEXT *t, const WCHAR *s)
{
    if (is_token(s)) {
        puts_(t, s);
        return;
    }
    put(t, L"\"", 1);
    for (; s && *s; s++) {
        if (*s == L'"' || *s == L'\\')
            put(t, L"\\", 1);
        put(t, s, 1);
    }
    put(t, L"\"", 1);
}

/* RFC 1123 dates, as HTTP writes them. */
void HttpFormatDate(INT64 ticks, WCHAR text[32])
{
    static const WCHAR *const days[] = {L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"};
    static const WCHAR *const months[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                          L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    FILETIME ft = {(DWORD)ticks, (DWORD)((UINT64)ticks >> 32)};
    SYSTEMTIME st = {};
    FileTimeToSystemTime(&ft, &st);
    _snwprintf(text, 32, L"%s, %02u %s %04u %02u:%02u:%02u GMT", days[st.wDayOfWeek % 7], st.wDay,
               months[(st.wMonth + 11) % 12], st.wYear, st.wHour, st.wMinute, st.wSecond);
}

static int month_of(const WCHAR *s)
{
    static const WCHAR *const months[] = {L"jan", L"feb", L"mar", L"apr", L"may", L"jun",
                                          L"jul", L"aug", L"sep", L"oct", L"nov", L"dec"};
    for (int i = 0; i < 12; i++)
        if (!_wcsnicmp(s, months[i], 3))
            return i + 1;
    return 0;
}

static const WCHAR *read_number(const WCHAR *p, int *out, int digits_max)
{
    int value = 0, n = 0;
    while (*p >= L'0' && *p <= L'9' && n < digits_max) {
        value = value * 10 + (*p++ - L'0');
        n++;
    }
    *out = n ? value : -1;
    return p;
}

/* the three date forms of HTTP: RFC 1123, RFC 850 and asctime, always in GMT. */
BOOL HttpParseDate(const WCHAR *text, INT64 *ticks)
{
    const WCHAR *p = text;
    while (*p == L' ')
        p++;
    SYSTEMTIME st = {};
    int day, month, year, hour, minute, second;
    const WCHAR *comma = wcschr(p, L',');
    if (comma) {
        p = comma + 1;
        while (*p == L' ')
            p++;
        p = read_number(p, &day, 2);
        if (*p == L'-' || *p == L' ')
            p++;
        month = month_of(p);
        p += 3;
        if (*p == L'-' || *p == L' ')
            p++;
        p = read_number(p, &year, 4);
        if (year >= 0 && year < 100)
            year += year < 70 ? 2000 : 1900;
    } else {
        while (*p && *p != L' ')
            p++;
        while (*p == L' ')
            p++;
        month = month_of(p);
        p += 3;
        while (*p == L' ')
            p++;
        p = read_number(p, &day, 2);
        while (*p == L' ')
            p++;
        const WCHAR *time = p;
        while (*p && *p != L' ')
            p++;
        while (*p == L' ')
            p++;
        read_number(p, &year, 4);
        p = time;
    }
    while (*p == L' ')
        p++;
    p = read_number(p, &hour, 2);
    if (*p++ != L':')
        return FALSE;
    p = read_number(p, &minute, 2);
    if (*p++ != L':')
        return FALSE;
    read_number(p, &second, 2);
    if (day < 1 || !month || year < 1601 || hour < 0 || minute < 0 || second < 0)
        return FALSE;
    st.wYear = (WORD)year;
    st.wMonth = (WORD)month;
    st.wDay = (WORD)day;
    st.wHour = (WORD)hour;
    st.wMinute = (WORD)minute;
    st.wSecond = (WORD)second;
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft))
        return FALSE;
    *ticks = (INT64)((UINT64)ft.dwHighDateTime << 32 | ft.dwLowDateTime);
    return TRUE;
}

/* ------------------------------------------------------------------ parsing */

typedef struct PARSER {
    const WCHAR *P, *End;
} PARSER;

static void skip_space(PARSER *p)
{
    while (p->P < p->End && (*p->P == L' ' || *p->P == L'\t'))
        p->P++;
}

static WCHAR *read_token(PARSER *p)
{
    const WCHAR *start = p->P;
    while (p->P < p->End && is_tchar(*p->P))
        p->P++;
    return p->P > start ? dup(start, (SIZE_T)(p->P - start)) : nullptr;
}

/* a quoted string with its quotes, as the value of a parameter keeps it. */
static WCHAR *read_quoted(PARSER *p)
{
    const WCHAR *start = p->P;
    p->P++;
    while (p->P < p->End && *p->P != L'"') {
        if (*p->P == L'\\' && p->P + 1 < p->End)
            p->P++;
        p->P++;
    }
    if (p->P == p->End)
        return nullptr;
    p->P++;
    return dup(start, (SIZE_T)(p->P - start));
}

/* the characters of a quoted string, its escapes undone. */
static WCHAR *read_unquoted(PARSER *p)
{
    WCHAR *quoted = read_quoted(p);
    if (!quoted)
        return nullptr;
    SIZE_T k = 0;
    for (SIZE_T i = 1; quoted[i] && quoted[i + 1]; i++) {
        if (quoted[i] == L'\\' && quoted[i + 2])
            i++;
        quoted[k++] = quoted[i];
    }
    quoted[k] = 0;
    return quoted;
}

static VALUE *value_new(VALUE_KIND kind);
static void value_release(VALUE *v)
{
    if (v)
        HttpRelease(WrtAgileIface(&v->Object));
}

/* name[=value], the value a token or a quoted string. */
static VALUE *parse_name_value(PARSER *p, VALUE_KIND kind)
{
    skip_space(p);
    WCHAR *name = read_token(p);
    if (!name)
        return nullptr;
    VALUE *v = value_new(kind);
    if (!v) {
        HeapFree(GetProcessHeap(), 0, name);
        return nullptr;
    }
    v->A = name;
    skip_space(p);
    if (p->P < p->End && *p->P == L'=') {
        p->P++;
        skip_space(p);
        /* measured on windows 11: a quoted value is kept without its quotes, which writing puts back. */
        v->B = p->P < p->End && *p->P == L'"' ? read_unquoted(p) : read_token(p);
        v->HasB = TRUE;
        if (!v->B && !(v->B = dup(L"", 0))) {
            value_release(v);
            return nullptr;
        }
    }
    return v;
}

static HRESULT vector_append(IUnknown *vector, VALUE *element)
{
    return HttpValueVectorAppend(vector, element);
}

/* parameters after ";", each a name value pair. */
static BOOL parse_parameters(PARSER *p, VALUE *v)
{
    for (;;) {
        skip_space(p);
        if (p->P == p->End || *p->P != L';')
            return TRUE;
        p->P++;
        VALUE *parameter = parse_name_value(p, KIND_NAME_VALUE);
        if (!parameter)
            return FALSE;
        HRESULT hr = vector_append(v->Parameters, parameter);
        value_release(parameter);
        if (FAILED(hr))
            return FALSE;
    }
}

static BOOL read_quality_text(const WCHAR *text, double *out)
{
    if (!text || (*text != L'0' && *text != L'1'))
        return FALSE;
    double value = *text++ - L'0';
    if (*text == L'.') {
        double scale = 0.1;
        for (text++; *text >= L'0' && *text <= L'9'; text++, scale /= 10)
            value += (*text - L'0') * scale;
    }
    if (*text || value > 1)
        return FALSE;
    *out = value;
    return TRUE;
}

/* a value of that kind from the parser's place, nullptr when the text is not one. */
static VALUE *parse_one(PARSER *p, VALUE_KIND kind)
{
    skip_space(p);
    VALUE *v = nullptr;
    switch (kind) {
    case KIND_NAME_VALUE:
    case KIND_COOKIE_PAIR:
        if (kind == KIND_COOKIE_PAIR) {
            v = parse_name_value(p, kind);
            if (v && !v->HasB) {
                value_release(v);
                return nullptr;
            }
            return v;
        }
        return parse_name_value(p, kind);
    case KIND_EXPECTATION:
        v = parse_name_value(p, kind);
        if (v && !parse_parameters(p, v)) {
            value_release(v);
            return nullptr;
        }
        return v;
    case KIND_MEDIA_TYPE:
    case KIND_MEDIA_TYPE_QUALITY: {
        const WCHAR *start = p->P;
        WCHAR *type = read_token(p);
        if (!type || p->P == p->End || *p->P != L'/') {
            HeapFree(GetProcessHeap(), 0, type);
            return nullptr;
        }
        HeapFree(GetProcessHeap(), 0, type);
        p->P++;
        WCHAR *subtype = read_token(p);
        if (!subtype)
            return nullptr;
        HeapFree(GetProcessHeap(), 0, subtype);
        if (!(v = value_new(kind)) || !(v->A = dup(start, (SIZE_T)(p->P - start))) || !parse_parameters(p, v)) {
            value_release(v);
            return nullptr;
        }
        return v;
    }
    case KIND_CODING:
    case KIND_CODING_QUALITY:
    case KIND_LANGUAGE_QUALITY:
    case KIND_CONNECTION:
    case KIND_TRANSFER: {
        WCHAR *token = read_token(p);
        if (!token || !(v = value_new(kind))) {
            HeapFree(GetProcessHeap(), 0, token);
            return nullptr;
        }
        v->A = token;
        if (kind == KIND_TRANSFER) {
            if (!parse_parameters(p, v)) {
                value_release(v);
                return nullptr;
            }
        } else if (kind != KIND_CONNECTION && kind != KIND_CODING) {
            skip_space(p);
            if (p->P < p->End && *p->P == L';') {
                p->P++;
                skip_space(p);
                if (p->End - p->P < 2 || (p->P[0] != L'q' && p->P[0] != L'Q') || p->P[1] != L'=') {
                    value_release(v);
                    return nullptr;
                }
                p->P += 2;
                WCHAR *q = read_token(p);
                BOOL ok = read_quality_text(q, &v->Quality);
                HeapFree(GetProcessHeap(), 0, q);
                if (!ok) {
                    value_release(v);
                    return nullptr;
                }
                v->HasQuality = TRUE;
            }
        }
        return v;
    }
    case KIND_CREDENTIALS:
    case KIND_CHALLENGE: {
        WCHAR *scheme = read_token(p);
        if (!scheme || !(v = value_new(kind))) {
            HeapFree(GetProcessHeap(), 0, scheme);
            return nullptr;
        }
        v->A = scheme;
        skip_space(p);
        /* a token68 when no "=" follows a word, else name value pairs separated by ",". */
        const WCHAR *mark = p->P;
        while (mark < p->End && (is_tchar(*mark) || *mark == L'/' || *mark == L'+') && *mark != L'=')
            mark++;
        BOOL pairs = mark < p->End && *mark == L'=' && mark + 1 < p->End && mark[1] != L'=' && mark > p->P;
        if (!pairs && p->P < p->End && *p->P != L',') {
            const WCHAR *start = p->P;
            while (p->P < p->End && *p->P != L',' && *p->P != L' ')
                p->P++;
            v->B = dup(start, (SIZE_T)(p->P - start));
            v->HasB = TRUE;
            return v;
        }
        while (pairs) {
            VALUE *parameter = parse_name_value(p, KIND_NAME_VALUE);
            if (!parameter)
                break;
            vector_append(v->Parameters, parameter);
            value_release(parameter);
            skip_space(p);
            /* the next pair, unless a new scheme starts after the comma. */
            const WCHAR *save = p->P;
            if (p->P < p->End && *p->P == L',') {
                p->P++;
                skip_space(p);
                const WCHAR *word = p->P;
                while (word < p->End && is_tchar(*word))
                    word++;
                if (word < p->End && *word == L'=')
                    continue;
            }
            p->P = save;
            break;
        }
        return v;
    }
    case KIND_PRODUCT: {
        WCHAR *name = read_token(p);
        if (!name || !(v = value_new(kind))) {
            HeapFree(GetProcessHeap(), 0, name);
            return nullptr;
        }
        v->A = name;
        if (p->P < p->End && *p->P == L'/') {
            p->P++;
            if (!(v->B = read_token(p))) {
                value_release(v);
                return nullptr;
            }
            v->HasB = TRUE;
        }
        return v;
    }
    case KIND_PRODUCT_INFO: {
        if (!(v = value_new(kind)))
            return nullptr;
        if (p->P < p->End && *p->P == L'(') {
            const WCHAR *start = p->P;
            int depth = 0;
            do {
                if (*p->P == L'(')
                    depth++;
                else if (*p->P == L')')
                    depth--;
                p->P++;
            } while (p->P < p->End && depth);
            if (depth) {
                value_release(v);
                return nullptr;
            }
            /* measured on windows 11: the comment is kept without its parentheses. */
            v->B = dup(start + 1, (SIZE_T)(p->P - start) - 2);
            v->HasB = TRUE;
            return v;
        }
        VALUE *product = parse_one(p, KIND_PRODUCT);
        if (!product) {
            value_release(v);
            return nullptr;
        }
        v->Product = (IUnknown *)WrtAgileIface(&product->Object);
        return v;
    }
    case KIND_DISPOSITION: {
        WCHAR *type = read_token(p);
        if (!type || !(v = value_new(kind))) {
            HeapFree(GetProcessHeap(), 0, type);
            return nullptr;
        }
        v->A = type;
        if (!parse_parameters(p, v)) {
            value_release(v);
            return nullptr;
        }
        return v;
    }
    case KIND_DATE_OR_DELTA: {
        if (!(v = value_new(kind)))
            return nullptr;
        const WCHAR *start = p->P;
        while (p->P < p->End && *p->P >= L'0' && *p->P <= L'9')
            p->P++;
        if (p->P > start && (p->P == p->End || *p->P == L' ')) {
            INT64 seconds = 0;
            for (const WCHAR *d = start; d < p->P; d++)
                seconds = seconds * 10 + (*d - L'0');
            v->HasDelta = TRUE;
            v->Delta = seconds * 10000000;
            return v;
        }
        WCHAR *text = dup(start, (SIZE_T)(p->End - start));
        BOOL ok = text && HttpParseDate(text, &v->Date);
        HeapFree(GetProcessHeap(), 0, text);
        if (!ok) {
            value_release(v);
            return nullptr;
        }
        v->HasDate = TRUE;
        p->P = p->End;
        return v;
    }
    default:
        return nullptr;
    }
}

VALUE *HttpValueParse(const WCHAR *text, SIZE_T length, VALUE_KIND kind)
{
    PARSER p = {text, text + length};
    VALUE *v = parse_one(&p, kind);
    skip_space(&p);
    if (v && p.P != p.End) {
        value_release(v);
        return nullptr;
    }
    return v;
}

/* the separator of the elements of a list of that kind: ";" for cookies, a space for products, else ",". */
static WCHAR separator_of(VALUE_KIND kind)
{
    return kind == KIND_COOKIE_PAIR ? L';' : kind == KIND_PRODUCT_INFO ? L' ' : L',';
}

HRESULT HttpValueParseList(const WCHAR *text, SIZE_T length, VALUE_KIND kind, VALUE ***out, UINT32 *count)
{
    *out = nullptr;
    *count = 0;
    UINT32 capacity = 0;
    PARSER p = {text, text + length};
    WCHAR separator = separator_of(kind);
    for (;;) {
        skip_space(&p);
        while (p.P < p.End && *p.P == separator) {
            p.P++;
            skip_space(&p);
        }
        if (p.P == p.End)
            return S_OK;
        VALUE *v = parse_one(&p, kind);
        if (!v)
            break;
        if (*count == capacity) {
            capacity = capacity ? capacity * 2 : 4;
            VALUE **grown = *out ? HeapReAlloc(GetProcessHeap(), 0, *out, capacity * sizeof(VALUE *))
                                 : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(VALUE *));
            if (!grown) {
                value_release(v);
                break;
            }
            *out = grown;
        }
        (*out)[(*count)++] = v;
        skip_space(&p);
        if (p.P < p.End && *p.P != separator && separator != L' ')
            break;
    }
    for (UINT32 i = 0; i < *count; i++)
        value_release((*out)[i]);
    HeapFree(GetProcessHeap(), 0, *out);
    *out = nullptr;
    *count = 0;
    return E_INVALIDARG;
}

/* ------------------------------------------------------------------ formatting */

static void put_parameters(TEXT *t, VALUE *v, const WCHAR *before)
{
    VALUE **items;
    UINT32 count;
    if (!v->Parameters || FAILED(HttpValueVectorItems(v->Parameters, &items, &count)))
        return;
    for (UINT32 i = 0; i < count; i++) {
        WCHAR *text = HttpValueText(items[i]);
        if (i || before)
            puts_(t, i ? (v->Kind == KIND_CREDENTIALS || v->Kind == KIND_CHALLENGE ? L", " : L"; ") : before);
        puts_(t, text);
        HeapFree(GetProcessHeap(), 0, text);
        value_release(items[i]);
    }
    HeapFree(GetProcessHeap(), 0, items);
}

WCHAR *HttpValueText(VALUE *v)
{
    TEXT t = {};
    AcquireSRWLockShared(&v->Lock);
    switch (v->Kind) {
    case KIND_NAME_VALUE:
    case KIND_COOKIE_PAIR:
    case KIND_EXPECTATION:
        puts_(&t, v->A);
        if (v->HasB && (v->Kind == KIND_COOKIE_PAIR || (v->B && *v->B))) {
            put(&t, L"=", 1);
            if (v->Kind == KIND_COOKIE_PAIR)
                puts_(&t, v->B);
            else
                put_word(&t, v->B);
        }
        if (v->Kind == KIND_EXPECTATION)
            put_parameters(&t, v, L"; ");
        break;
    case KIND_MEDIA_TYPE:
    case KIND_MEDIA_TYPE_QUALITY:
    case KIND_DISPOSITION:
    case KIND_TRANSFER:
        puts_(&t, v->A);
        put_parameters(&t, v, L"; ");
        break;
    case KIND_CODING:
    case KIND_CONNECTION:
        puts_(&t, v->A);
        break;
    case KIND_CODING_QUALITY:
    case KIND_LANGUAGE_QUALITY:
        puts_(&t, v->A);
        if (v->HasQuality) {
            puts_(&t, L"; q=");
            write_quality(&t, v->Quality);
        }
        break;
    case KIND_CREDENTIALS:
    case KIND_CHALLENGE:
        puts_(&t, v->A);
        if (v->HasB && v->B) {
            put(&t, L" ", 1);
            puts_(&t, v->B);
        } else {
            put_parameters(&t, v, L" ");
        }
        break;
    case KIND_PRODUCT:
        puts_(&t, v->A);
        if (v->HasB && v->B && *v->B) {
            put(&t, L"/", 1);
            puts_(&t, v->B);
        }
        break;
    case KIND_PRODUCT_INFO:
        if (v->Product) {
            WCHAR *product = HttpValueText(value_of(v->Product));
            puts_(&t, product);
            HeapFree(GetProcessHeap(), 0, product);
        } else {
            put(&t, L"(", 1);
            puts_(&t, v->B);
            put(&t, L")", 1);
        }
        break;
    case KIND_DATE_OR_DELTA:
        if (v->HasDate) {
            WCHAR date[32];
            HttpFormatDate(v->Date, date);
            puts_(&t, date);
        } else {
            WCHAR seconds[24];
            _snwprintf(seconds, RTL_NUMBER_OF(seconds), L"%I64d", v->Delta / 10000000);
            puts_(&t, seconds);
        }
        break;
    case KIND_LANGUAGE:
    case KIND_HOST:
        puts_(&t, v->A);
        break;
    default:
        break;
    }
    ReleaseSRWLockShared(&v->Lock);
    return text_done(&t);
}

/* ------------------------------------------------------------------ parameters of a value */

/* the parameter of that name, case ignored, referenced; nullptr when there is none. */
static VALUE *find_parameter(VALUE *v, const WCHAR *name)
{
    VALUE **items;
    UINT32 count;
    VALUE *found = nullptr;
    if (!v->Parameters || FAILED(HttpValueVectorItems(v->Parameters, &items, &count)))
        return nullptr;
    for (UINT32 i = 0; i < count; i++) {
        if (!found && !_wcsicmp(items[i]->A, name))
            found = items[i];
        else
            value_release(items[i]);
    }
    HeapFree(GetProcessHeap(), 0, items);
    return found;
}

/* a parameter set to a value, quoted when it has to be, or removed for a null one. */
static HRESULT set_parameter(VALUE *v, const WCHAR *name, const WCHAR *value)
{
    VALUE *found = find_parameter(v, name);
    if (found) {
        HttpValueVectorRemove(v->Parameters, found);
        value_release(found);
    }
    if (!value)
        return S_OK;
    VALUE *parameter = value_new(KIND_NAME_VALUE);
    if (!parameter || !(parameter->A = dup(name, wcslen(name)))) {
        value_release(parameter);
        return E_OUTOFMEMORY;
    }
    parameter->HasB = TRUE;
    parameter->B = dup(value, wcslen(value));
    HRESULT hr = parameter->B ? vector_append(v->Parameters, parameter) : E_OUTOFMEMORY;
    value_release(parameter);
    return hr;
}

/* the value of a parameter without its quotes. */
static WCHAR *parameter_text(VALUE *v, const WCHAR *name)
{
    VALUE *found = find_parameter(v, name);
    if (!found)
        return nullptr;
    const WCHAR *value = found->B ? found->B : L"";
    WCHAR *out = dup(value, wcslen(value));
    value_release(found);
    return out;
}

/* ------------------------------------------------------------------ accessors */

static HRESULT give(const WCHAR *text, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    return HttpString(text, text ? wcslen(text) : 0, out);
}

static HRESULT get_a(void *This, HSTRING *out)
{
    VALUE *v = value_of(This);
    AcquireSRWLockShared(&v->Lock);
    HRESULT hr = give(v->A, out);
    ReleaseSRWLockShared(&v->Lock);
    return hr;
}

static HRESULT get_b(void *This, HSTRING *out)
{
    VALUE *v = value_of(This);
    AcquireSRWLockShared(&v->Lock);
    HRESULT hr = give(v->HasB ? v->B : nullptr, out);
    ReleaseSRWLockShared(&v->Lock);
    return hr;
}

static HRESULT set_field(VALUE *v, WCHAR **field, HSTRING value, BOOL has)
{
    WCHAR *copy = dup_string(value);
    if (!copy)
        return E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&v->Lock);
    WCHAR *old = *field;
    *field = copy;
    if (field == &v->B)
        v->HasB = has;
    ReleaseSRWLockExclusive(&v->Lock);
    HeapFree(GetProcessHeap(), 0, old);
    changed(v);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_first(void *This, HSTRING *out)
{
    return get_a(This, out);
}

static HRESULT STDMETHODCALLTYPE get_second(void *This, HSTRING *out)
{
    return get_b(This, out);
}

static HRESULT STDMETHODCALLTYPE put_second(void *This, HSTRING value)
{
    return set_field(value_of(This), &value_of(This)->B, value, TRUE);
}

static HRESULT STDMETHODCALLTYPE get_parameters(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = value_of(This)->Parameters;
    HttpAddRef(*out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_quality(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    VALUE *v = value_of(This);
    if (v->Kind == KIND_MEDIA_TYPE_QUALITY) {
        WCHAR *q = parameter_text(v, L"q");
        double value;
        BOOL ok = read_quality_text(q, &value);
        HeapFree(GetProcessHeap(), 0, q);
        return ok ? HttpBoxDouble(value, out) : S_OK;
    }
    return v->HasQuality ? HttpBoxDouble(v->Quality, out) : S_OK;
}

static HRESULT STDMETHODCALLTYPE put_quality(void *This, IUnknown *value)
{
    VALUE *v = value_of(This);
    if (!value) {
        HRESULT hr = set_parameter(v, L"q", nullptr);
        changed(v);
        return hr;
    }
    double q;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, double *))SLOT(value, 6))(value, &q);
    if (FAILED(hr))
        return hr;
    if (q < 0 || q > 1)
        return E_INVALIDARG;
    TEXT t = {};
    write_quality(&t, q);
    WCHAR *text = text_done(&t);
    hr = text ? set_parameter(v, L"q", text) : E_OUTOFMEMORY;
    HeapFree(GetProcessHeap(), 0, text);
    changed(v);
    return hr;
}

static HRESULT get_parameter(void *This, const WCHAR *name, HSTRING *out)
{
    WCHAR *text = parameter_text(value_of(This), name);
    HRESULT hr = give(text, out);
    HeapFree(GetProcessHeap(), 0, text);
    return hr;
}

static HRESULT put_parameter(void *This, const WCHAR *name, HSTRING value)
{
    VALUE *v = value_of(This);
    WCHAR *text = WindowsGetStringLen(value) ? dup_string(value) : nullptr;
    HRESULT hr = set_parameter(v, name, text);
    HeapFree(GetProcessHeap(), 0, text);
    changed(v);
    return hr;
}

static HRESULT STDMETHODCALLTYPE get_charset(void *This, HSTRING *out) { return get_parameter(This, L"charset", out); }
static HRESULT STDMETHODCALLTYPE put_charset(void *This, HSTRING v) { return put_parameter(This, L"charset", v); }
static HRESULT STDMETHODCALLTYPE get_filename(void *This, HSTRING *out)
{
    return get_parameter(This, L"filename", out);
}
static HRESULT STDMETHODCALLTYPE put_filename(void *This, HSTRING v) { return put_parameter(This, L"filename", v); }
static HRESULT STDMETHODCALLTYPE get_filename_star(void *This, HSTRING *out)
{
    return get_parameter(This, L"filename*", out);
}
static HRESULT STDMETHODCALLTYPE put_filename_star(void *This, HSTRING v)
{
    return put_parameter(This, L"filename*", v);
}
static HRESULT STDMETHODCALLTYPE get_name_parameter(void *This, HSTRING *out)
{
    return get_parameter(This, L"name", out);
}
static HRESULT STDMETHODCALLTYPE put_name_parameter(void *This, HSTRING v) { return put_parameter(This, L"name", v); }

static HRESULT STDMETHODCALLTYPE put_first(void *This, HSTRING value)
{
    if (!WindowsGetStringLen(value))
        return E_INVALIDARG;
    return set_field(value_of(This), &value_of(This)->A, value, TRUE);
}

static HRESULT STDMETHODCALLTYPE get_size(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WCHAR *text = parameter_text(value_of(This), L"size");
    UINT64 size = 0;
    BOOL ok = text && *text;
    for (WCHAR *p = text; ok && *p; p++) {
        ok = *p >= L'0' && *p <= L'9';
        size = size * 10 + (UINT64)(*p - L'0');
    }
    HeapFree(GetProcessHeap(), 0, text);
    return ok ? HttpBoxUInt64(size, out) : S_OK;
}

static HRESULT STDMETHODCALLTYPE put_size(void *This, IUnknown *value)
{
    VALUE *v = value_of(This);
    WCHAR text[24] = {};
    if (value) {
        INT64 size;
        HRESULT hr = HttpUnbox64(value, &size);
        if (FAILED(hr))
            return hr;
        _snwprintf(text, RTL_NUMBER_OF(text), L"%I64u", (UINT64)size);
    }
    HRESULT hr = set_parameter(v, L"size", value ? text : nullptr);
    changed(v);
    return hr;
}

static HRESULT STDMETHODCALLTYPE get_product(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = value_of(This)->Product;
    HttpAddRef(*out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_date(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    VALUE *v = value_of(This);
    return v->HasDate ? HttpBoxDateTime(v->Date, out) : S_OK;
}

static HRESULT STDMETHODCALLTYPE get_delta(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    VALUE *v = value_of(This);
    return v->HasDelta ? HttpBoxTimeSpan(v->Delta, out) : S_OK;
}

static HRESULT STDMETHODCALLTYPE language_script(void *This, HSTRING *out)
{
    return give(L"", out);
}

static HRESULT STDMETHODCALLTYPE host_ip_information(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE host_canonical(void *This, HSTRING *out)
{
    VALUE *v = value_of(This);
    WCHAR *lower = dup(v->A, wcslen(v->A));
    if (!lower)
        return E_OUTOFMEMORY;
    for (WCHAR *p = lower; *p; p++)
        if (*p >= L'A' && *p <= L'Z')
            *p = (WCHAR)(*p + 32);
    HRESULT hr = give(lower, out);
    HeapFree(GetProcessHeap(), 0, lower);
    return hr;
}

/* HostNameType: DomainName, Ipv4, Ipv6. */
static HRESULT STDMETHODCALLTYPE host_type(void *This, INT32 *out)
{
    if (!out)
        return E_POINTER;
    const WCHAR *name = value_of(This)->A;
    BOOL digits = *name != 0;
    for (const WCHAR *p = name; *p; p++)
        if ((*p < L'0' || *p > L'9') && *p != L'.')
            digits = FALSE;
    *out = wcschr(name, L':') ? 2 : digits ? 1 : 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE host_is_equal(void *This, IUnknown *other, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    *out = FALSE;
    if (!other)
        return E_INVALIDARG;
    HSTRING mine = nullptr, theirs = nullptr;
    HRESULT hr = host_canonical(This, &mine);
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))SLOT(other, 9))(other, &theirs);
    INT32 order = 1;
    if (SUCCEEDED(hr) && SUCCEEDED(WindowsCompareStringOrdinal(mine, theirs, &order)))
        *out = !order;
    WindowsDeleteString(mine);
    WindowsDeleteString(theirs);
    return hr;
}

static HRESULT STDMETHODCALLTYPE value_to_string(void *This, HSTRING *out)
{
    WCHAR *text = HttpValueText(value_of(This));
    if (!text)
        return E_OUTOFMEMORY;
    HRESULT hr = give(text, out);
    HeapFree(GetProcessHeap(), 0, text);
    return hr;
}

/* ------------------------------------------------------------------ classes */

#define VALUE_IN WRT_SLOTS_INSPECTABLE
static const void *const g_name_value_vtbl[] = {VALUE_IN, get_first, get_second, put_second};
static const void *const g_media_type_vtbl[] = {VALUE_IN, get_charset, put_charset, get_first, put_first, get_parameters};
static const void *const g_media_quality_vtbl[] = {VALUE_IN,       get_charset,    put_charset, get_first,
                                                   put_first, get_parameters, get_quality, put_quality};
static const void *const g_coding_vtbl[] = {VALUE_IN, get_first};
static const void *const g_coding_quality_vtbl[] = {VALUE_IN, get_first, get_quality};
static const void *const g_credentials_vtbl[] = {VALUE_IN, get_parameters, get_first, get_second};
static const void *const g_cookie_pair_vtbl[] = {VALUE_IN, get_first, get_second, put_second};
static const void *const g_expectation_vtbl[] = {VALUE_IN, get_first, get_second, put_second, get_parameters};
static const void *const g_transfer_vtbl[] = {VALUE_IN, get_parameters, get_first};
static const void *const g_product_vtbl[] = {VALUE_IN, get_first, get_second};
static const void *const g_product_info_vtbl[] = {VALUE_IN, get_product, get_second};
static const void *const g_disposition_vtbl[] = {VALUE_IN,           get_first,          put_first,   get_filename,
                                                 put_filename, get_filename_star,  put_filename_star,
                                                 get_name_parameter, put_name_parameter, get_parameters, get_size,
                                                 put_size};
static const void *const g_date_or_delta_vtbl[] = {VALUE_IN, get_date, get_delta};
static const void *const g_language_vtbl[] = {VALUE_IN, get_first, get_first, get_first, language_script};
static const void *const g_host_vtbl[] = {VALUE_IN,         host_ip_information, get_first, get_first, host_canonical,
                                          host_type,  host_is_equal};
static const void *const g_string_vtbl[] = {VALUE_IN, value_to_string};
#undef VALUE_IN

static void value_destroy(WRT_OBJECT *object)
{
    VALUE *v = (VALUE *)object;
    HeapFree(GetProcessHeap(), 0, v->Watchers);
    HeapFree(GetProcessHeap(), 0, v->A);
    HeapFree(GetProcessHeap(), 0, v->B);
    HttpRelease(v->Parameters);
    HttpRelease(v->Product);
    HeapFree(GetProcessHeap(), 0, v);
}

#define VALUE_CLASS(name, iid) {L"Windows.Web.Http.Headers." name, 2, {iid, &IID_IWrtStringable}, 0, value_destroy}
static const WRT_CLASS g_value_classes[] = {
    [KIND_NAME_VALUE] = VALUE_CLASS("HttpNameValueHeaderValue", &IID_IHttpNameValueHeaderValue),
    [KIND_MEDIA_TYPE] = VALUE_CLASS("HttpMediaTypeHeaderValue", &IID_IHttpMediaTypeHeaderValue),
    [KIND_MEDIA_TYPE_QUALITY] = VALUE_CLASS("HttpMediaTypeWithQualityHeaderValue",
                                            &IID_IHttpMediaTypeWithQualityHeaderValue),
    [KIND_CODING] = VALUE_CLASS("HttpContentCodingHeaderValue", &IID_IHttpContentCodingHeaderValue),
    [KIND_CODING_QUALITY] = VALUE_CLASS("HttpContentCodingWithQualityHeaderValue",
                                        &IID_IHttpContentCodingWithQualityHeaderValue),
    [KIND_LANGUAGE_QUALITY] = VALUE_CLASS("HttpLanguageRangeWithQualityHeaderValue",
                                          &IID_IHttpLanguageRangeWithQualityHeaderValue),
    [KIND_CREDENTIALS] = VALUE_CLASS("HttpCredentialsHeaderValue", &IID_IHttpCredentialsHeaderValue),
    [KIND_CHALLENGE] = VALUE_CLASS("HttpChallengeHeaderValue", &IID_IHttpChallengeHeaderValue),
    [KIND_CONNECTION] = VALUE_CLASS("HttpConnectionOptionHeaderValue", &IID_IHttpConnectionOptionHeaderValue),
    [KIND_COOKIE_PAIR] = VALUE_CLASS("HttpCookiePairHeaderValue", &IID_IHttpCookiePairHeaderValue),
    [KIND_EXPECTATION] = VALUE_CLASS("HttpExpectationHeaderValue", &IID_IHttpExpectationHeaderValue),
    [KIND_TRANSFER] = VALUE_CLASS("HttpTransferCodingHeaderValue", &IID_IHttpTransferCodingHeaderValue),
    [KIND_PRODUCT] = VALUE_CLASS("HttpProductHeaderValue", &IID_IHttpProductHeaderValue),
    [KIND_PRODUCT_INFO] = VALUE_CLASS("HttpProductInfoHeaderValue", &IID_IHttpProductInfoHeaderValue),
    [KIND_DISPOSITION] = VALUE_CLASS("HttpContentDispositionHeaderValue", &IID_IHttpContentDispositionHeaderValue),
    [KIND_DATE_OR_DELTA] = VALUE_CLASS("HttpDateOrDeltaHeaderValue", &IID_IHttpDateOrDeltaHeaderValue),
    [KIND_LANGUAGE] = {L"Windows.Globalization.Language", 2, {&IID_ILanguage, &IID_IWrtStringable}, 0, value_destroy},
    [KIND_HOST] = {L"Windows.Networking.HostName", 2, {&IID_IHostName, &IID_IWrtStringable}, 0, value_destroy},
};

static const void *const *const g_value_vtbls[] = {
    [KIND_NAME_VALUE] = g_name_value_vtbl,     [KIND_MEDIA_TYPE] = g_media_type_vtbl,
    [KIND_MEDIA_TYPE_QUALITY] = g_media_quality_vtbl, [KIND_CODING] = g_coding_vtbl,
    [KIND_CODING_QUALITY] = g_coding_quality_vtbl,    [KIND_LANGUAGE_QUALITY] = g_coding_quality_vtbl,
    [KIND_CREDENTIALS] = g_credentials_vtbl,  [KIND_CHALLENGE] = g_credentials_vtbl,
    [KIND_CONNECTION] = g_coding_vtbl,        [KIND_COOKIE_PAIR] = g_cookie_pair_vtbl,
    [KIND_EXPECTATION] = g_expectation_vtbl,  [KIND_TRANSFER] = g_transfer_vtbl,
    [KIND_PRODUCT] = g_product_vtbl,          [KIND_PRODUCT_INFO] = g_product_info_vtbl,
    [KIND_DISPOSITION] = g_disposition_vtbl,  [KIND_DATE_OR_DELTA] = g_date_or_delta_vtbl,
    [KIND_LANGUAGE] = g_language_vtbl,        [KIND_HOST] = g_host_vtbl,
};

static BOOL has_parameters(VALUE_KIND kind)
{
    return kind == KIND_MEDIA_TYPE || kind == KIND_MEDIA_TYPE_QUALITY || kind == KIND_CREDENTIALS ||
           kind == KIND_CHALLENGE || kind == KIND_EXPECTATION || kind == KIND_TRANSFER || kind == KIND_DISPOSITION;
}

static VALUE *value_new(VALUE_KIND kind)
{
    VALUE *v = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*v));
    if (!v)
        return nullptr;
    const void *vtables[] = {g_value_vtbls[kind], g_string_vtbl};
    WrtAgileInit(&v->Object, &g_value_classes[kind], vtables);
    InitializeSRWLock(&v->Lock);
    v->Kind = kind;
    if (has_parameters(kind) &&
        FAILED(HttpValueVectorNew(KIND_NAME_VALUE, nullptr, parameters_changed, v, &v->Parameters))) {
        value_release(v);
        return nullptr;
    }
    return v;
}

VALUE *HttpValueNew(VALUE_KIND kind, const WCHAR *a, const WCHAR *b)
{
    VALUE *v = value_new(kind);
    if (!v)
        return nullptr;
    if ((a && !(v->A = dup(a, wcslen(a)))) || (b && !(v->B = dup(b, wcslen(b))))) {
        value_release(v);
        return nullptr;
    }
    v->HasB = b != nullptr;
    return v;
}

IInspectable *HttpValueIface(VALUE *v)
{
    return WrtAgileIface(&v->Object);
}

VALUE *HttpValueOf(void *iface, VALUE_KIND kind)
{
    if (!iface)
        return nullptr;
    const void *vtbl = ((WRT_IFACE *)iface)->Vtbl;
    return vtbl == g_value_vtbls[kind] && value_of(iface)->Kind == kind ? value_of(iface) : nullptr;
}

/* the value of any object of that kind: ours as it is, another program's through its text. */
VALUE *HttpValueFrom(IUnknown *object, VALUE_KIND kind)
{
    if (!object)
        return nullptr;
    IUnknown *typed = nullptr;
    if (FAILED(object->lpVtbl->QueryInterface(object, g_value_classes[kind].Iids[0], (void **)&typed)))
        return nullptr;
    VALUE *v = HttpValueOf(typed, kind);
    if (v) {
        HttpAddRef(typed);
        HttpRelease(typed);
        return v;
    }
    IUnknown *stringable = nullptr;
    HSTRING text = nullptr;
    if (SUCCEEDED(object->lpVtbl->QueryInterface(object, &IID_IWrtStringable, (void **)&stringable)) &&
        SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))SLOT(stringable, 6))(stringable, &text))) {
        UINT32 n;
        const WCHAR *raw = WindowsGetStringRawBuffer(text, &n);
        v = kind == KIND_LANGUAGE || kind == KIND_HOST ? HttpValueNew(kind, raw, nullptr)
                                                       : HttpValueParse(raw, n, kind);
    }
    WindowsDeleteString(text);
    HttpRelease(stringable);
    HttpRelease(typed);
    return v;
}

/* ------------------------------------------------------------------ factories */

typedef struct FACTORY {
    WRT_AGILE Object;
    VALUE_KIND Kind;
} FACTORY;

static VALUE_KIND kind_of_factory(void *iface)
{
    return ((FACTORY *)((WRT_IFACE *)iface)->Owner)->Kind;
}

static HRESULT out_value(VALUE *v, void **out)
{
    *out = v ? (void *)HttpValueIface(v) : nullptr;
    return v ? S_OK : E_OUTOFMEMORY;
}

/* a token for the kinds whose first field must be one. */
static BOOL valid_first(VALUE_KIND kind, const WCHAR *text)
{
    if (kind == KIND_MEDIA_TYPE || kind == KIND_MEDIA_TYPE_QUALITY) {
        const WCHAR *slash = wcschr(text, L'/');
        if (!slash)
            return FALSE;
        WCHAR *type = dup(text, (SIZE_T)(slash - text));
        BOOL ok = type && is_token(type) && is_token(slash + 1);
        HeapFree(GetProcessHeap(), 0, type);
        return ok;
    }
    if (kind == KIND_LANGUAGE_QUALITY)
        return *text != 0;
    return is_token(text);
}

static HRESULT create(void *This, HSTRING first, HSTRING second, BOOL has_second, const double *quality, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    VALUE_KIND kind = kind_of_factory(This);
    WCHAR *a = dup_string(first), *b = has_second ? dup_string(second) : nullptr;
    HRESULT hr = a && (!has_second || b) ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr) && !valid_first(kind, a))
        hr = E_INVALIDARG;
    if (SUCCEEDED(hr) && quality && (*quality < 0 || *quality > 1))
        hr = E_INVALIDARG;
    VALUE *v = nullptr;
    if (SUCCEEDED(hr) && !(v = HttpValueNew(kind, a, b)))
        hr = E_OUTOFMEMORY;
    if (SUCCEEDED(hr) && quality) {
        if (kind == KIND_MEDIA_TYPE_QUALITY) {
            TEXT t = {};
            write_quality(&t, *quality);
            WCHAR *text = text_done(&t);
            hr = text ? set_parameter(v, L"q", text) : E_OUTOFMEMORY;
            HeapFree(GetProcessHeap(), 0, text);
        } else {
            v->HasQuality = TRUE;
            v->Quality = *quality;
        }
    }
    HeapFree(GetProcessHeap(), 0, a);
    HeapFree(GetProcessHeap(), 0, b);
    if (FAILED(hr)) {
        value_release(v);
        return hr;
    }
    return out_value(v, out);
}

static HRESULT STDMETHODCALLTYPE create_one(void *This, HSTRING first, void **out)
{
    return create(This, first, nullptr, FALSE, nullptr, out);
}

static HRESULT STDMETHODCALLTYPE create_two(void *This, HSTRING first, HSTRING second, void **out)
{
    return create(This, first, second, TRUE, nullptr, out);
}

static HRESULT STDMETHODCALLTYPE create_quality(void *This, HSTRING first, double quality, void **out)
{
    return create(This, first, nullptr, FALSE, &quality, out);
}

/* HttpProductInfoHeaderValue: a comment, or a product of a name and a version. */
static HRESULT STDMETHODCALLTYPE create_comment(void *This, HSTRING comment, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WCHAR *text = dup_string(comment);
    if (!text)
        return E_OUTOFMEMORY;
    SIZE_T n = wcslen(text);
    VALUE *v = nullptr;
    if (n >= 2 && text[0] == L'(' && text[n - 1] == L')') {
        text[n - 1] = 0;
        v = HttpValueNew(KIND_PRODUCT_INFO, nullptr, text + 1);
    } else if (n) {
        v = HttpValueNew(KIND_PRODUCT_INFO, nullptr, text);
    }
    HeapFree(GetProcessHeap(), 0, text);
    if (!v)
        return E_INVALIDARG;
    return out_value(v, out);
}

static HRESULT STDMETHODCALLTYPE create_product(void *This, HSTRING name, HSTRING version, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WCHAR *a = dup_string(name), *b = dup_string(version);
    VALUE *product = a && b && is_token(a) && (!*b || is_token(b)) ? HttpValueNew(KIND_PRODUCT, a, *b ? b : nullptr)
                                                                   : nullptr;
    HeapFree(GetProcessHeap(), 0, a);
    HeapFree(GetProcessHeap(), 0, b);
    if (!product)
        return E_INVALIDARG;
    VALUE *v = value_new(KIND_PRODUCT_INFO);
    if (!v) {
        value_release(product);
        return E_OUTOFMEMORY;
    }
    v->Product = (IUnknown *)HttpValueIface(product);
    return out_value(v, out);
}

static HRESULT STDMETHODCALLTYPE statics_parse(void *This, HSTRING input, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    UINT32 n;
    const WCHAR *text = WindowsGetStringRawBuffer(input, &n);
    VALUE *v = HttpValueParse(text, n, kind_of_factory(This));
    if (!v)
        return E_INVALIDARG;
    return out_value(v, out);
}

static HRESULT STDMETHODCALLTYPE statics_try_parse(void *This, HSTRING input, void **out, BOOLEAN *succeeded)
{
    if (!out || !succeeded)
        return E_POINTER;
    HRESULT hr = statics_parse(This, input, out);
    *succeeded = SUCCEEDED(hr);
    return hr == E_OUTOFMEMORY ? hr : S_OK;
}

static HRESULT STDMETHODCALLTYPE no_activation(void *This, IInspectable **out)
{
    if (out)
        *out = nullptr;
    return E_NOTIMPL;
}

#define VALUE_IN WRT_SLOTS_INSPECTABLE
static const void *const g_activate_vtbl[] = {VALUE_IN, no_activation};
static const void *const g_one_vtbl[] = {VALUE_IN, create_one};
static const void *const g_one_two_vtbl[] = {VALUE_IN, create_one, create_two};
static const void *const g_one_quality_vtbl[] = {VALUE_IN, create_one, create_quality};
static const void *const g_product_info_factory_vtbl[] = {VALUE_IN, create_comment, create_product};
static const void *const g_statics_vtbl[] = {VALUE_IN, statics_parse, statics_try_parse};
#undef VALUE_IN

typedef struct FACTORY_TYPE {
    LPCWSTR ClassName;
    VALUE_KIND Kind;
    const IID *Factory, *Statics;
    const void *const *FactoryVtbl;
} FACTORY_TYPE;

static const FACTORY_TYPE g_factories[] = {
    {L"HttpNameValueHeaderValue", KIND_NAME_VALUE, &IID_IHttpNameValueHeaderValueFactory,
     &IID_IHttpNameValueHeaderValueStatics, g_one_two_vtbl},
    {L"HttpMediaTypeHeaderValue", KIND_MEDIA_TYPE, &IID_IHttpMediaTypeHeaderValueFactory,
     &IID_IHttpMediaTypeHeaderValueStatics, g_one_vtbl},
    {L"HttpMediaTypeWithQualityHeaderValue", KIND_MEDIA_TYPE_QUALITY, &IID_IHttpMediaTypeWithQualityHeaderValueFactory,
     &IID_IHttpMediaTypeWithQualityHeaderValueStatics, g_one_quality_vtbl},
    {L"HttpContentCodingHeaderValue", KIND_CODING, &IID_IHttpContentCodingHeaderValueFactory,
     &IID_IHttpContentCodingHeaderValueStatics, g_one_vtbl},
    {L"HttpContentCodingWithQualityHeaderValue", KIND_CODING_QUALITY,
     &IID_IHttpContentCodingWithQualityHeaderValueFactory, &IID_IHttpContentCodingWithQualityHeaderValueStatics,
     g_one_quality_vtbl},
    {L"HttpLanguageRangeWithQualityHeaderValue", KIND_LANGUAGE_QUALITY,
     &IID_IHttpLanguageRangeWithQualityHeaderValueFactory, &IID_IHttpLanguageRangeWithQualityHeaderValueStatics,
     g_one_quality_vtbl},
    {L"HttpCredentialsHeaderValue", KIND_CREDENTIALS, &IID_IHttpCredentialsHeaderValueFactory,
     &IID_IHttpCredentialsHeaderValueStatics, g_one_two_vtbl},
    {L"HttpChallengeHeaderValue", KIND_CHALLENGE, &IID_IHttpChallengeHeaderValueFactory,
     &IID_IHttpChallengeHeaderValueStatics, g_one_two_vtbl},
    {L"HttpConnectionOptionHeaderValue", KIND_CONNECTION, &IID_IHttpConnectionOptionHeaderValueFactory,
     &IID_IHttpConnectionOptionHeaderValueStatics, g_one_vtbl},
    {L"HttpCookiePairHeaderValue", KIND_COOKIE_PAIR, &IID_IHttpCookiePairHeaderValueFactory,
     &IID_IHttpCookiePairHeaderValueStatics, g_one_two_vtbl},
    {L"HttpExpectationHeaderValue", KIND_EXPECTATION, &IID_IHttpExpectationHeaderValueFactory,
     &IID_IHttpExpectationHeaderValueStatics, g_one_two_vtbl},
    {L"HttpTransferCodingHeaderValue", KIND_TRANSFER, &IID_IHttpTransferCodingHeaderValueFactory,
     &IID_IHttpTransferCodingHeaderValueStatics, g_one_vtbl},
    {L"HttpProductHeaderValue", KIND_PRODUCT, &IID_IHttpProductHeaderValueFactory,
     &IID_IHttpProductHeaderValueStatics, g_one_two_vtbl},
    {L"HttpProductInfoHeaderValue", KIND_PRODUCT_INFO, &IID_IHttpProductInfoHeaderValueFactory,
     &IID_IHttpProductInfoHeaderValueStatics, g_product_info_factory_vtbl},
    {L"HttpContentDispositionHeaderValue", KIND_DISPOSITION, &IID_IHttpContentDispositionHeaderValueFactory,
     &IID_IHttpContentDispositionHeaderValueStatics, g_one_vtbl},
    {L"HttpDateOrDeltaHeaderValue", KIND_DATE_OR_DELTA, nullptr, &IID_IHttpDateOrDeltaHeaderValueStatics, nullptr},
};

typedef struct FACTORY_OBJECT {
    FACTORY Base;
    WRT_CLASS Class;
} FACTORY_OBJECT;

static void factory_destroy(WRT_OBJECT *object)
{
    HeapFree(GetProcessHeap(), 0, object);
}

/* the factory of a header value class, by the name after "Windows.Web.Http.Headers.". */
HRESULT HttpValueFactory(const WCHAR *name, IActivationFactory **out)
{
    *out = nullptr;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_factories); i++) {
        const FACTORY_TYPE *type = &g_factories[i];
        if (wcscmp(type->ClassName, name))
            continue;
        FACTORY_OBJECT *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
        if (!f)
            return E_OUTOFMEMORY;
        if (type->Factory) {
            f->Class = (WRT_CLASS){nullptr, 3, {&IID_IActivationFactory, type->Factory, type->Statics}, 0,
                                   factory_destroy};
            const void *vtables[] = {g_activate_vtbl, type->FactoryVtbl, g_statics_vtbl};
            WrtAgileInit(&f->Base.Object, &f->Class, vtables);
        } else {
            f->Class = (WRT_CLASS){nullptr, 2, {&IID_IActivationFactory, type->Statics}, 0, factory_destroy};
            const void *vtables[] = {g_activate_vtbl, g_statics_vtbl};
            WrtAgileInit(&f->Base.Object, &f->Class, vtables);
        }
        f->Base.Kind = type->Kind;
        *out = (IActivationFactory *)WrtAgileIface(&f->Base.Object);
        return S_OK;
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

/* the vector types of the elements of each kind that is kept in vectors. */
const VECTOR_TYPE *HttpValueVectorType(VALUE_KIND kind)
{
#define T(name)                                                                                                        \
    {&IID_IVector_##name, &IID_IVectorView_##name, &IID_IIterable_##name, &IID_IIterator_##name, nullptr,             \
     L"Windows.Foundation.Collections.IVector`1<Windows.Web.Http.Headers." #name ">",                                 \
     L"Windows.Foundation.Collections.IVectorView`1<Windows.Web.Http.Headers." #name ">",                             \
     L"Windows.Foundation.Collections.IIterator`1<Windows.Web.Http.Headers." #name ">"}
    static const VECTOR_TYPE types[] = {
        [KIND_NAME_VALUE] = T(HttpNameValueHeaderValue),
        [KIND_MEDIA_TYPE_QUALITY] = T(HttpMediaTypeWithQualityHeaderValue),
        [KIND_CODING] = T(HttpContentCodingHeaderValue),
        [KIND_CODING_QUALITY] = T(HttpContentCodingWithQualityHeaderValue),
        [KIND_LANGUAGE_QUALITY] = T(HttpLanguageRangeWithQualityHeaderValue),
        [KIND_CHALLENGE] = T(HttpChallengeHeaderValue),
        [KIND_CONNECTION] = T(HttpConnectionOptionHeaderValue),
        [KIND_COOKIE_PAIR] = T(HttpCookiePairHeaderValue),
        [KIND_EXPECTATION] = T(HttpExpectationHeaderValue),
        [KIND_TRANSFER] = T(HttpTransferCodingHeaderValue),
        [KIND_PRODUCT_INFO] = T(HttpProductInfoHeaderValue),
        [KIND_METHOD] = {&IID_IVector_HttpMethod, &IID_IVectorView_HttpMethod, &IID_IIterable_HttpMethod,
                         &IID_IIterator_HttpMethod, nullptr,
                         L"Windows.Foundation.Collections.IVector`1<Windows.Web.Http.HttpMethod>",
                         L"Windows.Foundation.Collections.IVectorView`1<Windows.Web.Http.HttpMethod>",
                         L"Windows.Foundation.Collections.IIterator`1<Windows.Web.Http.HttpMethod>"},
        [KIND_LANGUAGE] = {&IID_IVector_Language, &IID_IVectorView_Language, &IID_IIterable_Language,
                           &IID_IIterator_Language, nullptr,
                           L"Windows.Foundation.Collections.IVector`1<Windows.Globalization.Language>",
                           L"Windows.Foundation.Collections.IVectorView`1<Windows.Globalization.Language>",
                           L"Windows.Foundation.Collections.IIterator`1<Windows.Globalization.Language>"},
    };
#undef T
    return &types[kind];
}

const IID *HttpValueIid(VALUE_KIND kind)
{
    return kind == KIND_METHOD ? &IID_IHttpMethod : g_value_classes[kind].Iids[0];
}

WCHAR HttpValueSeparator(VALUE_KIND kind)
{
    return separator_of(kind);
}

const WCHAR *HttpValueName(VALUE *v)
{
    return v->A;
}
