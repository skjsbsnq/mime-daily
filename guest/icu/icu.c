/*
 * the system ICU library of Windows 10 1903 and later, for the text breaking interface.
 *
 * Europa Universalis IV's Harmony patch loads System32\icu.dll and uses UText with the
 * line break iterator (utext_openUTF8, utext_close, ubrk_open, ubrk_setUText, ubrk_first,
 * ubrk_next, ubrk_getRuleStatus, ubrk_close) to wrap localisation text.  these implement
 * the UTF-8 reading UText and Unicode line breaking rules enough for those callers.
 */
#include <mime/win32/winbase.h>

#define ICU_U_ZERO_ERROR 0
#define ICU_U_ILLEGAL_ARGUMENT_ERROR 1
#define ICU_U_MEMORY_ALLOCATION_ERROR 7
#define ICU_U_UNSUPPORTED_ERROR 16

#define UBRK_LINE 2
#define UBRK_LINE_SOFT 0
#define UBRK_LINE_HARD 100
#define UBRK_DONE (-1)

typedef struct MimeUText {
  const unsigned char *bytes;
  int64_t length;
  BOOLEAN heap;
  void *owned;
} MimeUText;

typedef struct MimeUBreakIterator {
  int32_t type;
  const unsigned char *bytes;
  int64_t length;
  int64_t current;
  int32_t status;
  int started;
} MimeUBreakIterator;

static int set_status(int32_t *status, int32_t code)
{
  if (status && *status <= ICU_U_ZERO_ERROR)
    *status = code;
  return code == ICU_U_ZERO_ERROR;
}

static void *icu_alloc(SIZE_T size)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
}

static void icu_free(void *p)
{
  if (p)
    HeapFree(GetProcessHeap(), 0, p);
}

static BOOLEAN is_continuation(unsigned char c)
{
  return (c & 0xc0) == 0x80;
}

/* decodes one UTF-8 code point, replacing malformed bytes like ICU's converter does. */
static int32_t decode_utf8(const unsigned char *s, int64_t length, int64_t pos, int64_t *advance)
{
  unsigned char c = s[pos];
  if (c < 0x80) {
    *advance = 1;
    return c;
  }
  if ((c & 0xe0) == 0xc0 && pos + 1 < length && is_continuation(s[pos + 1])) {
    int32_t cp = ((int32_t)(c & 0x1f) << 6) | (s[pos + 1] & 0x3f);
    if (cp >= 0x80) {
      *advance = 2;
      return cp;
    }
  } else if ((c & 0xf0) == 0xe0 && pos + 2 < length && is_continuation(s[pos + 1]) &&
             is_continuation(s[pos + 2])) {
    int32_t cp = ((int32_t)(c & 0x0f) << 12) | ((int32_t)(s[pos + 1] & 0x3f) << 6) | (s[pos + 2] & 0x3f);
    if (cp >= 0x800 && !(cp >= 0xd800 && cp <= 0xdfff)) {
      *advance = 3;
      return cp;
    }
  } else if ((c & 0xf8) == 0xf0 && pos + 3 < length && is_continuation(s[pos + 1]) &&
             is_continuation(s[pos + 2]) && is_continuation(s[pos + 3])) {
    int64_t cp = ((int64_t)(c & 0x07) << 18) | ((int64_t)(s[pos + 1] & 0x3f) << 12) |
                 ((int64_t)(s[pos + 2] & 0x3f) << 6) | (s[pos + 3] & 0x3f);
    if (cp >= 0x10000 && cp <= 0x10ffff) {
      *advance = 4;
      return (int32_t)cp;
    }
  }
  *advance = 1;
  return 0xfffd;
}

enum break_class {
  BC_AL,
  BC_NU,
  BC_ID,
  BC_SP,
  BC_HARD,
  BC_CR,
  BC_LF,
  BC_GL,
  BC_CM,
  BC_OP,
  BC_CL,
  BC_NS,
  BC_HY,
  BC_ZW,
  BC_ZWJ,
  BC_SL,
};

static BOOLEAN in_range(int32_t cp, int32_t lo, int32_t hi)
{
  return cp >= lo && cp <= hi;
}

static enum break_class classify(int32_t cp)
{
  if (cp == '\n')
    return BC_LF;
  if (cp == '\r')
    return BC_CR;
  if (cp == 0x0b || cp == 0x0c || cp == 0x85 || cp == 0x2028 || cp == 0x2029)
    return BC_HARD;
  if (cp == 0x00a0 || cp == 0x2007 || cp == 0x202f || cp == 0x2060 || cp == 0xfeff)
    return BC_GL;
  if (cp == 0x200b)
    return BC_ZW;
  if (cp == 0x200d)
    return BC_ZWJ;
  if (cp == 0x00ad)
    return BC_HY;
  if (cp == ' ' || cp == '\t' || cp == 0x1680 || in_range(cp, 0x2000, 0x200a) || cp == 0x205f || cp == 0x3000)
    return BC_SP;
  if (in_range(cp, 0x0300, 0x036f) || in_range(cp, 0x1ab0, 0x1aff) || in_range(cp, 0x1dc0, 0x1dff) ||
      in_range(cp, 0x20d0, 0x20ff) || in_range(cp, 0xfe00, 0xfe0f) || in_range(cp, 0xfe20, 0xfe2f) ||
      in_range(cp, 0xe0100, 0xe01ef))
    return BC_CM;
  if (cp == '(' || cp == '[' || cp == '{' || cp == 0x00ab || cp == 0x2018 || cp == 0x201c ||
      cp == 0x3008 || cp == 0x300a || cp == 0x300c || cp == 0x300e || cp == 0x3010 || cp == 0x3014 ||
      cp == 0xff08 || cp == 0xff3b || cp == 0xff5b)
    return BC_OP;
  if (cp == ')' || cp == ']' || cp == '}' || cp == '!' || cp == ',' || cp == '.' || cp == ':' || cp == ';' ||
      cp == '?' || cp == 0x00bb || cp == 0x2019 || cp == 0x201d || cp == 0x203a || cp == 0x3001 || cp == 0x3002 ||
      cp == 0x3009 || cp == 0x300b || cp == 0x300d || cp == 0x300f || cp == 0x3011 || cp == 0x3015 ||
      cp == 0xff01 || cp == 0xff09 || cp == 0xff0c || cp == 0xff0e || cp == 0xff1a || cp == 0xff1b ||
      cp == 0xff1f || cp == 0xff3d || cp == 0xff5d)
    return BC_CL;
  if (cp == '%' || cp == 0x00b0 || cp == 0x2030 || cp == 0x2031 || cp == 0x2103 || cp == 0x2109)
    return BC_NS;
  if (cp == '-' || cp == 0x2010 || cp == 0x2011 || cp == 0x2012 || cp == 0x2013 || cp == 0x2014 || cp == 0x2212)
    return BC_HY;
  if (cp == '/')
    return BC_SL;
  if (in_range(cp, '0', '9'))
    return BC_NU;
  if (in_range(cp, 0x2e80, 0x2fff) || in_range(cp, 0x3000, 0x303f) || in_range(cp, 0x3040, 0x30ff) ||
      in_range(cp, 0x3100, 0x31ff) || in_range(cp, 0x3200, 0x33ff) || in_range(cp, 0x3400, 0x4dbf) ||
      in_range(cp, 0x4e00, 0x9fff) || in_range(cp, 0xa000, 0xa4cf) || in_range(cp, 0xac00, 0xd7a3) ||
      in_range(cp, 0xf900, 0xfaff) || in_range(cp, 0xfe30, 0xfe4f) || in_range(cp, 0xff66, 0xff9f) ||
      in_range(cp, 0xffe0, 0xffe6) || in_range(cp, 0x1f300, 0x1faff) || in_range(cp, 0x20000, 0x3ffff))
    return BC_ID;
  if ((cp & 0x7f) < 0x20 || cp == 0x7f)
    return BC_NS;
  return BC_AL;
}

static BOOLEAN is_hard_class(enum break_class c)
{
  return c == BC_HARD || c == BC_CR || c == BC_LF;
}

/* whether a line break opportunity lies between prev and next. */
static BOOLEAN breakable(int32_t prev, enum break_class pc, int32_t next, enum break_class nc, int32_t prev2)
{
  if (pc == BC_CR && nc == BC_LF)
    return FALSE;
  if (is_hard_class(pc))
    return TRUE;
  if (pc == BC_ZW)
    return TRUE;
  if (nc == BC_CM || nc == BC_ZWJ)
    return FALSE;
  if (pc == BC_GL || nc == BC_GL)
    return FALSE;
  if (pc == BC_SP) {
    if (nc == BC_SP)
      return FALSE;
    return TRUE;
  }
  if (nc == BC_SP)
    return FALSE;
  if (pc == BC_OP || nc == BC_CL || nc == BC_NS)
    return FALSE;
  if (pc == BC_CL)
    return TRUE;
  if (pc == BC_HY) {
    if (prev2 >= '0' && prev2 <= '9' && next >= '0' && next <= '9')
      return FALSE;
    return TRUE;
  }
  if (pc == BC_SL)
    return TRUE;
  if (pc == BC_NU && nc == BC_NU)
    return FALSE;
  if ((pc == BC_AL && nc == BC_NU) || (pc == BC_NU && nc == BC_AL))
    return FALSE;
  if (pc == BC_ID || nc == BC_ID)
    return TRUE;
  return FALSE;
}

/* returns the next line boundary after from, or -1 at the end. */
static int64_t next_boundary(MimeUBreakIterator *bi, int32_t *out_status)
{
  if (!bi->bytes)
    return -1;
  const unsigned char *s = bi->bytes;
  int64_t length = bi->length;
  int64_t pos = bi->current;
  if (pos < 0)
    pos = 0;
  if (pos >= length)
    return -1;
  int64_t advance;
  int32_t prev = decode_utf8(s, length, pos, &advance);
  int64_t prev_start = pos;
  enum break_class pc = classify(prev);
  int64_t q = pos + advance;
  while (q < length) {
    int32_t next = decode_utf8(s, length, q, &advance);
    enum break_class nc = classify(next);
    int32_t prev2 = 0;
    if (prev_start > 0) {
      int64_t back = prev_start - 1;
      while (back > 0 && prev_start - back < 4 && is_continuation(s[back]))
        back--;
      int64_t tmp;
      prev2 = decode_utf8(s, length, back, &tmp);
    }
    if (breakable(prev, pc, next, nc, prev2)) {
      *out_status = is_hard_class(pc) ? UBRK_LINE_HARD : UBRK_LINE_SOFT;
      return q;
    }
    prev = next;
    pc = nc;
    prev_start = q;
    q += advance;
  }
  *out_status = is_hard_class(pc) ? UBRK_LINE_HARD : UBRK_LINE_SOFT;
  return length;
}

BOOLEAN WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

void *__cdecl utext_openUTF8(MimeUText *ut, const char *s, int64_t length, int32_t *status)
{
  if (status && *status > ICU_U_ZERO_ERROR)
    return nullptr;
  if (!s && length != 0) {
    set_status(status, ICU_U_ILLEGAL_ARGUMENT_ERROR);
    return nullptr;
  }
  int64_t n = length;
  if (n < 0) {
    n = 0;
    if (s)
      while (s[n])
        n++;
  }
  MimeUText *result = ut;
  BOOLEAN heap = FALSE;
  if (!result) {
    result = icu_alloc(sizeof(*result));
    if (!result) {
      set_status(status, ICU_U_MEMORY_ALLOCATION_ERROR);
      return nullptr;
    }
    heap = TRUE;
  }
  result->bytes = (const unsigned char *)s;
  result->length = n;
  result->heap = heap;
  result->owned = nullptr;
  set_status(status, ICU_U_ZERO_ERROR);
  return result;
}

void __cdecl utext_close(MimeUText *ut)
{
  if (!ut)
    return;
  if (ut->heap)
    icu_free(ut);
  else {
    ut->bytes = nullptr;
    ut->length = 0;
    ut->heap = FALSE;
    ut->owned = nullptr;
  }
}

void *__cdecl ubrk_open(int32_t type, const char *locale, const void *text, int32_t text_length, int32_t *status)
{
  (void)locale;
  (void)text;
  (void)text_length;
  if (status && *status > ICU_U_ZERO_ERROR)
    return nullptr;
  if (type != UBRK_LINE) {
    set_status(status, ICU_U_UNSUPPORTED_ERROR);
    return nullptr;
  }
  MimeUBreakIterator *bi = icu_alloc(sizeof(*bi));
  if (!bi) {
    set_status(status, ICU_U_MEMORY_ALLOCATION_ERROR);
    return nullptr;
  }
  bi->type = type;
  bi->current = 0;
  bi->status = UBRK_LINE_SOFT;
  bi->started = 0;
  set_status(status, ICU_U_ZERO_ERROR);
  return bi;
}

void __cdecl ubrk_setUText(MimeUBreakIterator *bi, MimeUText *text, int32_t *status)
{
  if (status && *status > ICU_U_ZERO_ERROR)
    return;
  if (!bi || !text) {
    set_status(status, ICU_U_ILLEGAL_ARGUMENT_ERROR);
    return;
  }
  /* Only the UTF-8 bytes must outlive the iterator's use of the text. */
  bi->bytes = text->bytes;
  bi->length = text->length;
  bi->current = 0;
  bi->status = UBRK_LINE_SOFT;
  bi->started = 0;
  set_status(status, ICU_U_ZERO_ERROR);
}

int32_t __cdecl ubrk_first(MimeUBreakIterator *bi)
{
  if (!bi)
    return UBRK_DONE;
  bi->current = 0;
  bi->status = UBRK_LINE_SOFT;
  bi->started = 1;
  return 0;
}

int32_t __cdecl ubrk_next(MimeUBreakIterator *bi)
{
  if (!bi)
    return UBRK_DONE;
  if (!bi->started)
    return ubrk_first(bi);
  if (!bi->bytes || bi->current >= bi->length)
    return UBRK_DONE;
  int32_t status = UBRK_LINE_SOFT;
  int64_t next = next_boundary(bi, &status);
  if (next < 0)
    return UBRK_DONE;
  bi->current = next;
  bi->status = status;
  if (next >= bi->length)
    bi->current = bi->length;
  return (int32_t)next;
}

int32_t __cdecl ubrk_getRuleStatus(MimeUBreakIterator *bi)
{
  return bi ? bi->status : UBRK_LINE_SOFT;
}

void __cdecl ubrk_close(MimeUBreakIterator *bi)
{
  icu_free(bi);
}
