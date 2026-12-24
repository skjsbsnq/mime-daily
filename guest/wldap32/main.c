#include <mime/win32/winbase.h>
#include <rtl.h>

typedef ULONG_PTR ARG;

#define LDAP_SUCCESS 0x00
#define LDAP_SERVER_DOWN 0x51
#define LDAP_LOCAL_ERROR 0x52
#define LDAP_ENCODING_ERROR 0x53
#define LDAP_DECODING_ERROR 0x54
#define LDAP_PARAM_ERROR 0x59
#define LDAP_NO_MEMORY 0x5a
#define LDAP_CONNECT_ERROR 0x5b
#define LDAP_NOT_SUPPORTED 0x5c
#define LDAP_CONTROL_NOT_FOUND 0x5d
#define LDAP_NO_RESULTS_RETURNED 0x5e

#define LDAP_OPT_PROTOCOL_VERSION 0x11
#define LDAP_OPT_HOST_NAME 0x30
#define LDAP_OPT_ERROR_NUMBER 0x31

#define LDAP_RES_BIND 0x61
#define LDAP_RES_SEARCH_ENTRY 0x64
#define LDAP_RES_SEARCH_RESULT 0x65
#define LDAP_RES_MODIFY 0x67
#define LDAP_RES_ADD 0x69
#define LDAP_RES_DELETE 0x6b
#define LDAP_RES_MODRDN 0x6d
#define LDAP_RES_COMPARE 0x6f
#define LDAP_RES_SEARCH_REFERENCE 0x73
#define LDAP_RES_EXTENDED 0x78

#define LBER_ERROR 0xffffffffU
#define LBER_DEFAULT 0xffffffffU
#define LBER_USE_DER 0x01

#define LBER_BOOLEAN 0x01U
#define LBER_INTEGER 0x02U
#define LBER_BITSTRING 0x03U
#define LBER_OCTETSTRING 0x04U
#define LBER_NULL 0x05U
#define LBER_ENUMERATED 0x0aU
#define LBER_SEQUENCE 0x30U
#define LBER_SET 0x31U
#define LBER_CONSTRUCTED 0x20U

#define BER_MAX_DEPTH 32
#define OPTION_COUNT 0xa0

#define LDAP_PAGED_RESULT_OID "1.2.840.113556.1.4.319"
#define LDAP_PAGED_RESULT_OID_W L"1.2.840.113556.1.4.319"
#define LDAP_SERVER_SORT_OID "1.2.840.113556.1.4.473"
#define LDAP_SERVER_SORT_OID_W L"1.2.840.113556.1.4.473"
#define LDAP_SERVER_RESP_SORT_OID "1.2.840.113556.1.4.474"
#define LDAP_SERVER_RESP_SORT_OID_W L"1.2.840.113556.1.4.474"
#define LDAP_VLV_REQ_OID "2.16.840.1.113730.3.4.9"
#define LDAP_VLV_REQ_OID_W L"2.16.840.1.113730.3.4.9"
#define LDAP_VLV_RESP_OID "2.16.840.1.113730.3.4.10"
#define LDAP_VLV_RESP_OID_W L"2.16.840.1.113730.3.4.10"

typedef struct ldap {
  struct {
    ULONG_PTR sb_sd;
    UCHAR Reserved1[41];
    ULONG_PTR sb_naddr;
    UCHAR Reserved2[24];
  } ld_sb;
  PCHAR ld_host;
  ULONG ld_version;
  UCHAR ld_lberoptions;
  ULONG ld_deref;
  ULONG ld_timelimit;
  ULONG ld_sizelimit;
  ULONG ld_errno;
  PCHAR ld_matched;
  PCHAR ld_error;
  ULONG ld_msgid;
  UCHAR Reserved3[25];
  ULONG ld_cldaptries;
  ULONG ld_cldaptimeout;
  ULONG ld_refhopcount;
  ULONG ld_options;
} LDAP;

typedef struct HANDLE_DATA {
  LDAP Public;
  struct HANDLE_DATA *Next;
  ULONG_PTR Options[OPTION_COUNT];
} HANDLE_DATA;

typedef struct berval {
  ULONG bv_len;
  PCHAR bv_val;
} BERVAL, *PBERVAL;

typedef struct ldapcontrol {
  PVOID ldctl_oid;
  BERVAL ldctl_value;
  BOOLEAN ldctl_iscritical;
} LDAPCONTROL, *PLDAPCONTROL;

typedef struct ldapsortkey {
  PVOID sk_attrtype;
  PVOID sk_matchruleoid;
  BOOLEAN sk_reverseorder;
} LDAP_SORT_KEY;

typedef struct ldapvlvinfo {
  INT ldvlv_version;
  ULONG ldvlv_before_count;
  ULONG ldvlv_after_count;
  ULONG ldvlv_offset;
  ULONG ldvlv_count;
  PBERVAL ldvlv_attrvalue;
  PBERVAL ldvlv_context;
  PVOID ldvlv_extradata;
} LDAP_VLV_INFO;

typedef struct ldap_attr {
  struct ldap_attr *Next;
  PCHAR Name;
  ULONG ValueCount;
  PBERVAL *Values;
} LDAP_ATTR;

typedef struct ldapmsg {
  ULONG lm_msgid;
  ULONG lm_msgtype;
  PVOID lm_ber;
  struct ldapmsg *lm_chain;
  struct ldapmsg *lm_next;
  ULONG lm_time;
  LDAP *Connection;
  PVOID Request;
  ULONG lm_returncode;
  USHORT lm_referral;
  BOOLEAN lm_chained;
  BOOLEAN lm_requested;
  BOOLEAN lm_from_ldap_result;
  PCHAR Dn;
  LDAP_ATTR *Attrs;
  PCHAR MatchedDn;
  PCHAR ErrorMessage;
  PCHAR *Referrals;
  LDAPCONTROL **Controls;
} LDAPMessage;

typedef struct {
  ULONG Tag;
  ULONG Start;
} BER_WRITE_FRAME;

typedef struct {
  ULONG PrevEnd;
  BOOL Indefinite;
} BER_READ_FRAME;

typedef struct berelement {
  BYTE *Buf;
  ULONG Len;
  ULONG Cap;
  ULONG Pos;
  ULONG End;
  INT Options;
  BOOL OwnsBuf;
  BOOL HasNextTag;
  ULONG NextTag;
  BER_WRITE_FRAME WriteStack[BER_MAX_DEPTH];
  ULONG WriteDepth;
  BER_READ_FRAME ReadStack[BER_MAX_DEPTH];
  ULONG ReadDepth;
  LDAP_ATTR *AttrCursor;
} BerElement;

typedef struct ldap_search_state {
  struct ldap_search_state *Next;
  LDAP *Ld;
  BOOL Wide;
  PCHAR BaseDn;
  ULONG Scope;
  PCHAR Filter;
  PCHAR *Attrs;
  ULONG AttrsOnly;
  ULONG PageTimeLimit;
  ULONG TotalSizeLimit;
  LDAPCONTROL **ServerControls;
  LDAPCONTROL **ClientControls;
  LDAPCONTROL *SortControl;
  PBERVAL Cookie;
  ULONG TotalCount;
  BOOL Complete;
} LDAPSearch;

static SRWLOCK g_lock = SRWLOCK_INIT;
static HANDLE_DATA *g_handles;
static LDAPSearch *g_searches;
static DWORD g_error_slot = TLS_OUT_OF_INDEXES;

static PVOID heap_alloc(SIZE_T size) {
  return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

static PVOID heap_zalloc(SIZE_T size) {
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

static void heap_free(PVOID ptr) {
  if (ptr) {
    HeapFree(GetProcessHeap(), 0, ptr);
  }
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_error_slot = TlsAlloc();
  }
  else if (reason == DLL_PROCESS_DETACH &&
           g_error_slot != TLS_OUT_OF_INDEXES) {
    TlsFree(g_error_slot);
  }

  return TRUE;
}

static ULONG set_last_error(ULONG error) {
  if (g_error_slot != TLS_OUT_OF_INDEXES) {
    TlsSetValue(g_error_slot, (PVOID)(ULONG_PTR)(error + 1));
  }

  return error;
}

ULONG LdapGetLastError(void) {
  ULONG_PTR value = 0;

  if (g_error_slot != TLS_OUT_OF_INDEXES) {
    value = (ULONG_PTR)TlsGetValue(g_error_slot);
  }

  return value ? (ULONG)(value - 1) : LDAP_LOCAL_ERROR;
}

ULONG LdapMapErrorToWin32(ULONG error) {
  switch (error) {
    case 0:
      return 0;
    case 1:
      return 110;
    case 2:
      return 124;
    case 3:
      return 1460;
    case 4:
    case 9:
    case 10:
    case 94:
    case 95:
      return 234;
    case 7:
    case 8:
    case 0x30:
    case 0x32:
    case 0x43:
    case 0x45:
      return 5;
    case 11:
      return 1816;
    case 12:
    case 0x35:
    case 0x42:
    case 0x47:
    case 0x5c:
      return 1003;
    case 16:
    case 0x12:
    case 0x13:
    case 0x22:
    case 0x40:
    case 0x41:
    case 0x57:
    case 0x59:
      return 87;
    case 0x14:
    case 0x44:
      return 183;
    case 0x15:
      return 123;
    case 0x20:
      return 2;
    case 0x31:
      return 1326;
    case 0x33:
      return 170;
    case 0x34:
      return 55;
    case 0x3c:
      return 8261;
    case 0x3d:
      return 8262;
    case 0x46:
      return 122;
    case 0x51:
      return 58;
    case 0x53:
    case 0x54:
      return 59;
    case 0x55:
      return 1053;
    case 0x56:
      return 1323;
    case 0x58:
      return 1223;
    case 0x5a:
      return 8;
    case 0x5b:
      return 1225;
    case 0x5d:
      return 1168;
  }

  return 8341;
}

static const char *const g_messages[] = {
  "Success",
  "Operations Error",
  "Protocol Error",
  "Timelimit Exceeded",
  "Sizelimit Exceeded",
  "Compare False",
  "Compare True",
  "Authentication Method Not Supported",
  "Strong Authentication Required",
  "Referral (v2)",
  "Referral",
  "Administrative Limit Exceeded",
  "Unavailable Critical Extension",
  "Confidentiality Required",
  "SASL Bind In Progress",
};

static const struct {
  ULONG Code;
  const char *Text;
} g_more_messages[] = {
  { 0x10, "No Such Attribute" },
  { 0x11, "Undefined Attribute Type" },
  { 0x12, "Inappropriate Matching" },
  { 0x13, "Constraint Violation" },
  { 0x14, "Attribute Or Value Exists" },
  { 0x15, "Invalid Syntax" },
  { 0x20, "No Such Object" },
  { 0x21, "Alias Problem" },
  { 0x22, "Invalid DN Syntax" },
  { 0x23, "Is Leaf" },
  { 0x24, "Alias Dereference Problem" },
  { 0x30, "Inappropriate Authentication" },
  { 0x31, "Invalid Credentials" },
  { 0x32, "Insufficient Rights" },
  { 0x33, "Busy" },
  { 0x34, "Unavailable" },
  { 0x35, "Unwilling To Perform" },
  { 0x36, "Loop Detected" },
  { 0x3c, "Sort Control Missing" },
  { 0x3d, "Index range error" },
  { 0x40, "Naming Violation" },
  { 0x41, "Object Class Violation" },
  { 0x42, "Not allowed on Non-leaf" },
  { 0x43, "Not allowed on RDN" },
  { 0x44, "Already Exists" },
  { 0x45, "No Object Class Mods" },
  { 0x46, "Results Too Large" },
  { 0x47, "Affects Multiple DSAs" },
  { 0x4c, "Virtual List View Error" },
  { 0x50, "Other" },
  { 0x51, "Server Down" },
  { 0x52, "Local Error" },
  { 0x53, "Encoding Error" },
  { 0x54, "Decoding Error" },
  { 0x55, "Timeout" },
  { 0x56, "Auth Unknown" },
  { 0x57, "Filter Error" },
  { 0x58, "User Cancelled" },
  { 0x59, "Parameter Error" },
  { 0x5a, "No Memory" },
  { 0x5b, "Can't connect to the LDAP server" },
  { 0x5c, "Operation not supported by this version of the LDAP protocol" },
  { 0x5d, "Control not found" },
  { 0x5e, "No result message returned" },
  { 0x5f, "More results to return" },
  { 0x60, "Client Loop" },
  { 0x61, "Referral Limit Exceeded" },
};

static const char *error_text(ULONG error) {
  if (error < RTL_NUMBER_OF(g_messages)) {
    return g_messages[error];
  }

  for (ULONG i = 0; i < RTL_NUMBER_OF(g_more_messages); i++) {
    if (g_more_messages[i].Code == error) {
      return g_more_messages[i].Text;
    }
  }

  return "Unknown Error";
}

PCHAR ldap_err2stringA(ULONG error) {
  return (PCHAR)error_text(error);
}

PCHAR ldap_err2string(ULONG error) {
  return (PCHAR)error_text(error);
}

PWCHAR ldap_err2stringW(ULONG error) {
  static WCHAR text[96][64];
  ULONG slot = error < 96 ? error : 95;

  if (!text[slot][0]) {
    const char *narrow = error_text(error);
    for (int i = 0; narrow[i] && i < 63; i++) {
      text[slot][i] = (WCHAR)(BYTE)narrow[i];
    }
  }

  return text[slot];
}

void ldap_perror(LDAP *ld, const PCHAR message) {
}

static PCHAR dup_ansi(const char *src) {
  if (!src) {
    return nullptr;
  }

  SIZE_T len = strlen(src);
  PCHAR out = heap_alloc(len + 1);
  if (!out) {
    return nullptr;
  }

  memcpy(out, src, len + 1);
  return out;
}

static PCHAR dup_ansi_n(const char *src, ULONG len) {
  PCHAR out = heap_alloc((SIZE_T)len + 1);
  if (!out) {
    return nullptr;
  }

  if (len && src) {
    memcpy(out, src, len);
  }

  out[len] = 0;
  return out;
}

static PWCHAR dup_wide(const WCHAR *src) {
  if (!src) {
    return nullptr;
  }

  SIZE_T len = wcslen(src);
  PWCHAR out = heap_alloc((len + 1) * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }

  memcpy(out, src, (len + 1) * sizeof(WCHAR));
  return out;
}

static PCHAR wide_to_utf8(const WCHAR *src) {
  if (!src) {
    return nullptr;
  }

  int needed = WideCharToMultiByte(
    CP_UTF8, 0, src, -1, nullptr, 0, nullptr, nullptr
  );
  if (needed <= 0) {
    return dup_ansi("");
  }

  PCHAR out = heap_alloc((SIZE_T)needed);
  if (!out) {
    return nullptr;
  }

  WideCharToMultiByte(CP_UTF8, 0, src, -1, out, needed, nullptr, nullptr);
  return out;
}

static PWCHAR utf8_to_wide_n(const char *src, int len) {
  if (!src) {
    return nullptr;
  }

  if (len == 0) {
    PWCHAR empty = heap_zalloc(sizeof(WCHAR));
    return empty;
  }

  int needed = MultiByteToWideChar(CP_UTF8, 0, src, len, nullptr, 0);
  if (needed <= 0) {
    needed = MultiByteToWideChar(CP_ACP, 0, src, len, nullptr, 0);
    if (needed <= 0) {
      return heap_zalloc(sizeof(WCHAR));
    }

    int alloc_chars = len < 0 ? needed : needed + 1;
    PWCHAR out = heap_zalloc((SIZE_T)alloc_chars * sizeof(WCHAR));
    if (!out) {
      return nullptr;
    }

    MultiByteToWideChar(CP_ACP, 0, src, len, out, needed);
    return out;
  }

  int alloc_chars = len < 0 ? needed : needed + 1;
  PWCHAR out = heap_zalloc((SIZE_T)alloc_chars * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }

  MultiByteToWideChar(CP_UTF8, 0, src, len, out, needed);
  return out;
}

static PVOID dup_utf8_as(const char *src, BOOL wide) {
  if (!src) {
    return nullptr;
  }

  if (wide) {
    return utf8_to_wide_n(src, -1);
  }

  return dup_ansi(src);
}

static PCHAR dup_input_str(const void *src, BOOL wide) {
  if (!src) {
    return nullptr;
  }

  if (wide) {
    return wide_to_utf8((const WCHAR *)src);
  }

  return dup_ansi((const char *)src);
}

static PVOID dup_oid_str(const char *oid_a, const WCHAR *oid_w, BOOL wide) {
  if (wide) {
    return dup_wide(oid_w);
  }

  return dup_ansi(oid_a);
}

static BOOL oid_matches(
  const void *oid, const char *target_a, const WCHAR *target_w, BOOL wide
) {
  if (!oid) {
    return FALSE;
  }

  if (wide) {
    return wcscmp((const WCHAR *)oid, target_w) == 0;
  }

  return strcmp((const char *)oid, target_a) == 0;
}

static ULONG free_control(LDAPCONTROL *control) {
  if (control) {
    heap_free(control->ldctl_oid);
    heap_free(control->ldctl_value.bv_val);
    heap_free(control);
  }

  return LDAP_SUCCESS;
}

static LDAPCONTROL *clone_control(
  const LDAPCONTROL *src, BOOL src_wide, BOOL dst_wide
) {
  if (!src) {
    return nullptr;
  }

  LDAPCONTROL *dst = heap_zalloc(sizeof(*dst));
  if (!dst) {
    return nullptr;
  }

  if (src->ldctl_oid) {
    if (src_wide == dst_wide) {
      dst->ldctl_oid = dst_wide
        ? (PVOID)dup_wide((const WCHAR *)src->ldctl_oid)
        : (PVOID)dup_ansi((const char *)src->ldctl_oid);
    }
    else if (src_wide) {
      dst->ldctl_oid = wide_to_utf8((const WCHAR *)src->ldctl_oid);
    }
    else {
      dst->ldctl_oid = utf8_to_wide_n((const char *)src->ldctl_oid, -1);
    }

    if (!dst->ldctl_oid) {
      free_control(dst);
      return nullptr;
    }
  }

  if (src->ldctl_value.bv_val || src->ldctl_value.bv_len) {
    dst->ldctl_value.bv_val = heap_alloc(src->ldctl_value.bv_len + 1);
    if (!dst->ldctl_value.bv_val) {
      free_control(dst);
      return nullptr;
    }

    if (src->ldctl_value.bv_len && src->ldctl_value.bv_val) {
      memcpy(
        dst->ldctl_value.bv_val,
        src->ldctl_value.bv_val,
        src->ldctl_value.bv_len
      );
    }

    dst->ldctl_value.bv_val[src->ldctl_value.bv_len] = 0;
    dst->ldctl_value.bv_len = src->ldctl_value.bv_len;
  }

  dst->ldctl_iscritical = src->ldctl_iscritical;
  return dst;
}

static LDAPCONTROL **clone_controls(
  LDAPCONTROL *const *src, BOOL src_wide, BOOL dst_wide
) {
  if (!src) {
    return nullptr;
  }

  ULONG count = 0;
  while (src[count]) {
    count++;
  }

  LDAPCONTROL **out = heap_zalloc((SIZE_T)(count + 1) * sizeof(*out));
  if (!out) {
    return nullptr;
  }

  for (ULONG i = 0; i < count; i++) {
    out[i] = clone_control(src[i], src_wide, dst_wide);
    if (!out[i]) {
      for (ULONG j = 0; j < i; j++) {
        free_control(out[j]);
      }

      heap_free(out);
      return nullptr;
    }
  }

  return out;
}

static void free_controls_array(LDAPCONTROL **controls) {
  if (!controls) {
    return;
  }

  for (ULONG i = 0; controls[i]; i++) {
    free_control(controls[i]);
  }

  heap_free(controls);
}

static BOOL ber_ensure(BerElement *ber, ULONG extra) {
  if (extra > 0x7fffffffU - ber->Len) {
    return FALSE;
  }

  ULONG needed = ber->Len + extra;
  if (needed <= ber->Cap) {
    return TRUE;
  }

  ULONG next = ber->Cap ? ber->Cap : 64;
  while (next < needed) {
    if (next > 0x3fffffffU) {
      next = needed;
      break;
    }

    next *= 2;
  }

  BYTE *grown = nullptr;
  if (ber->Buf) {
    grown = HeapReAlloc(GetProcessHeap(), 0, ber->Buf, next);
  }
  else {
    grown = HeapAlloc(GetProcessHeap(), 0, next);
  }

  if (!grown) {
    return FALSE;
  }

  ber->Buf = grown;
  ber->Cap = next;
  ber->OwnsBuf = TRUE;
  return TRUE;
}

static ULONG ber_encode_tag(BYTE *out, ULONG tag) {
  ULONG n = 0;

  if (tag > 0xffffffU) {
    out[n++] = (BYTE)(tag >> 24);
  }

  if (tag > 0xffffU) {
    out[n++] = (BYTE)(tag >> 16);
  }

  if (tag > 0xffU) {
    out[n++] = (BYTE)(tag >> 8);
  }

  out[n++] = (BYTE)tag;
  return n;
}

static ULONG ber_encode_len(BYTE *out, ULONG len) {
  if (len < 0x80) {
    out[0] = (BYTE)len;
    return 1;
  }

  ULONG bytes = len > 0xffffffU ? 4 : len > 0xffffU ? 3 : len > 0xffU ? 2 : 1;
  out[0] = (BYTE)(0x80 | bytes);
  for (ULONG i = 0; i < bytes; i++) {
    out[1 + i] = (BYTE)(len >> (8 * (bytes - 1 - i)));
  }

  return 1 + bytes;
}

static ULONG ber_take_tag(BerElement *ber, ULONG default_tag) {
  if (ber->HasNextTag) {
    ber->HasNextTag = FALSE;
    return ber->NextTag;
  }

  return default_tag;
}

static BOOL ber_write_tlv(
  BerElement *ber, ULONG tag, const void *data, ULONG len
) {
  BYTE hdr[10];
  ULONG hlen = ber_encode_tag(hdr, tag);
  hlen += ber_encode_len(hdr + hlen, len);

  if (!ber_ensure(ber, hlen + len)) {
    return FALSE;
  }

  memcpy(ber->Buf + ber->Len, hdr, hlen);
  ber->Len += hlen;

  if (len && data) {
    memcpy(ber->Buf + ber->Len, data, len);
    ber->Len += len;
  }

  return TRUE;
}

static BOOL ber_write_int(BerElement *ber, ULONG tag, INT val) {
  BYTE raw[4];
  raw[0] = (BYTE)((UINT)val >> 24);
  raw[1] = (BYTE)((UINT)val >> 16);
  raw[2] = (BYTE)((UINT)val >> 8);
  raw[3] = (BYTE)((UINT)val);

  ULONG off = 0;
  while (off < 3) {
    if (raw[off] == 0x00 && (raw[off + 1] & 0x80) == 0) {
      off++;
    }
    else if (raw[off] == 0xff && (raw[off + 1] & 0x80) != 0) {
      off++;
    }
    else {
      break;
    }
  }

  return ber_write_tlv(ber, tag, raw + off, 4 - off);
}

static BOOL ber_decode_tl(
  const BerElement *ber,
  ULONG start,
  ULONG *out_tag,
  ULONG *out_len,
  BOOL *out_indef,
  ULONG *out_next
) {
  if (start >= ber->End) {
    return FALSE;
  }

  ULONG p = start;
  BYTE first = ber->Buf[p++];
  ULONG tag = first;

  if ((first & 0x1f) == 0x1f) {
    ULONG count = 1;
    for (;;) {
      if (p >= ber->End || count >= 4) {
        return FALSE;
      }

      BYTE b = ber->Buf[p++];
      tag = (tag << 8) | b;
      count++;
      if ((b & 0x80) == 0) {
        break;
      }
    }
  }

  if (p >= ber->End) {
    return FALSE;
  }

  BYTE lbyte = ber->Buf[p++];
  ULONG len = 0;
  BOOL indef = FALSE;

  if ((lbyte & 0x80) == 0) {
    len = lbyte;
  }
  else if (lbyte == 0x80) {
    if ((first & LBER_CONSTRUCTED) == 0) {
      return FALSE;
    }

    indef = TRUE;
    len = 0;
  }
  else {
    ULONG n = lbyte & 0x7f;
    if (n == 0 || n > 4 || n > ber->End - p) {
      return FALSE;
    }

    for (ULONG i = 0; i < n; i++) {
      len = (len << 8) | ber->Buf[p++];
    }
  }

  if (!indef && len > ber->End - p) {
    return FALSE;
  }

  *out_tag = tag;
  *out_len = len;
  *out_indef = indef;
  *out_next = p;
  return TRUE;
}

static BOOL ber_skip_element(BerElement *ber) {
  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return FALSE;
  }

  ber->Pos = next;
  if (!indef) {
    ber->Pos += len;
    return TRUE;
  }

  while (ber->Pos + 2 <= ber->End) {
    if (ber->Buf[ber->Pos] == 0x00 && ber->Buf[ber->Pos + 1] == 0x00) {
      ber->Pos += 2;
      return TRUE;
    }

    if (!ber_skip_element(ber)) {
      return FALSE;
    }
  }

  return FALSE;
}

static BOOL ber_read_int(BerElement *ber, INT *out_val) {
  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return FALSE;
  }

  if ((tag & LBER_CONSTRUCTED) != 0 || indef || len == 0 || len > 4) {
    return FALSE;
  }

  const BYTE *p = ber->Buf + next;
  UINT val = (p[0] & 0x80) ? 0xffffffffU : 0U;
  for (ULONG i = 0; i < len; i++) {
    val = (val << 8) | p[i];
  }

  ber->Pos = next + len;
  if (out_val) {
    *out_val = (INT)val;
  }

  return TRUE;
}

static BOOL ber_read_bool(BerElement *ber, INT *out_val) {
  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return FALSE;
  }

  if ((tag & LBER_CONSTRUCTED) != 0 || indef || len != 1) {
    return FALSE;
  }

  BYTE b = ber->Buf[next];
  ber->Pos = next + 1;
  if (out_val) {
    *out_val = b ? 1 : 0;
  }

  return TRUE;
}

static BOOL ber_read_bytes(
  BerElement *ber, const BYTE **out_ptr, ULONG *out_len
) {
  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return FALSE;
  }

  if ((tag & LBER_CONSTRUCTED) != 0 || indef) {
    return FALSE;
  }

  *out_ptr = ber->Buf + next;
  *out_len = len;
  ber->Pos = next + len;
  return TRUE;
}

BerElement *ber_alloc_t(INT options) {
  BerElement *ber = heap_zalloc(sizeof(*ber));
  if (!ber) {
    return nullptr;
  }

  ber->Options = options;
  ber->OwnsBuf = TRUE;
  return ber;
}

BerElement *ber_init(PBERVAL bv) {
  BerElement *ber = heap_zalloc(sizeof(*ber));
  if (!ber) {
    return nullptr;
  }

  ber->OwnsBuf = TRUE;
  if (bv && bv->bv_len > 0) {
    if (!bv->bv_val) {
      heap_free(ber);
      return nullptr;
    }

    ber->Buf = heap_alloc(bv->bv_len);
    if (!ber->Buf) {
      heap_free(ber);
      return nullptr;
    }

    memcpy(ber->Buf, bv->bv_val, bv->bv_len);
    ber->Len = bv->bv_len;
    ber->Cap = bv->bv_len;
    ber->End = bv->bv_len;
  }

  return ber;
}

void ber_free(BerElement *ber, INT free_buffer) {
  if (!ber) {
    return;
  }

  if (free_buffer && ber->Buf && ber->OwnsBuf) {
    heap_free(ber->Buf);
  }

  heap_free(ber);
}

void ber_bvfree(PBERVAL value) {
  if (value) {
    heap_free(value->bv_val);
    heap_free(value);
  }
}

void ber_bvecfree(PBERVAL *values) {
  if (!values) {
    return;
  }

  for (ULONG i = 0; values[i]; i++) {
    ber_bvfree(values[i]);
  }

  heap_free(values);
}

PBERVAL ber_bvdup(PBERVAL src) {
  if (!src) {
    return nullptr;
  }

  PBERVAL dst = heap_zalloc(sizeof(*dst));
  if (!dst) {
    return nullptr;
  }

  dst->bv_val = dup_ansi_n(src->bv_val, src->bv_len);
  if (!dst->bv_val) {
    heap_free(dst);
    return nullptr;
  }

  dst->bv_len = src->bv_len;
  return dst;
}

INT ber_flatten(BerElement *ber, PBERVAL *out_bv) {
  if (!out_bv) {
    return -1;
  }

  *out_bv = nullptr;
  if (!ber || ber->WriteDepth != 0) {
    return -1;
  }

  PBERVAL bv = heap_zalloc(sizeof(*bv));
  if (!bv) {
    return -1;
  }

  bv->bv_val = dup_ansi_n((const char *)ber->Buf, ber->Len);
  if (!bv->bv_val) {
    heap_free(bv);
    return -1;
  }

  bv->bv_len = ber->Len;
  *out_bv = bv;
  return 0;
}

ULONG ber_peek_tag(BerElement *ber, PULONG out_len) {
  if (!ber || !out_len) {
    return LBER_DEFAULT;
  }

  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return LBER_DEFAULT;
  }

  *out_len = len;
  return tag;
}

ULONG ber_skip_tag(BerElement *ber, PULONG out_len) {
  if (!ber || !out_len) {
    return LBER_DEFAULT;
  }

  ULONG tag = 0;
  ULONG len = 0;
  BOOL indef = FALSE;
  ULONG next = 0;

  if (!ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next)) {
    return LBER_DEFAULT;
  }

  ber->Pos = next;
  *out_len = len;
  return tag;
}

ULONG ber_first_element(BerElement *ber, PULONG out_len, PCHAR *opaque) {
  if (!ber || !out_len || !opaque) {
    return LDAP_PARAM_ERROR;
  }

  ULONG len = 0;
  if (ber_skip_tag(ber, &len) == LBER_DEFAULT) {
    return LBER_DEFAULT;
  }

  *opaque = (PCHAR)(ber->Buf + ber->Pos + len);
  if (len == 0) {
    return LBER_DEFAULT;
  }

  return ber_peek_tag(ber, out_len);
}

ULONG ber_next_element(BerElement *ber, PULONG out_len, PCHAR opaque) {
  if (!ber || !out_len || !opaque) {
    return LDAP_PARAM_ERROR;
  }

  if (ber->Buf + ber->Pos >= (BYTE *)opaque) {
    return LBER_DEFAULT;
  }

  return ber_peek_tag(ber, out_len);
}

static INT ber_vprintf(BerElement *ber, PCSTR fmt, va_list ap) {
  if (!ber || !fmt) {
    return -1;
  }

  for (PCSTR p = fmt; *p; p++) {
    switch (*p) {
      case 't': {
        ULONG tag = va_arg(ap, ULONG);
        if (tag != 0) {
          ber->NextTag = tag;
          ber->HasNextTag = TRUE;
        }

        break;
      }

      case 'i': {
        INT val = va_arg(ap, INT);
        ULONG tag = ber_take_tag(ber, LBER_INTEGER);
        if (!ber_write_int(ber, tag, val)) {
          return -1;
        }

        break;
      }

      case 'e': {
        INT val = va_arg(ap, INT);
        ULONG tag = ber_take_tag(ber, LBER_ENUMERATED);
        if (!ber_write_int(ber, tag, val)) {
          return -1;
        }

        break;
      }

      case 'b': {
        INT val = va_arg(ap, INT);
        ULONG tag = ber_take_tag(ber, LBER_BOOLEAN);
        BYTE b = val ? 0xff : 0x00;
        if (!ber_write_tlv(ber, tag, &b, 1)) {
          return -1;
        }

        break;
      }

      case 'n': {
        ULONG tag = ber_take_tag(ber, LBER_NULL);
        if (!ber_write_tlv(ber, tag, nullptr, 0)) {
          return -1;
        }

        break;
      }

      case 'o': {
        const char *str = va_arg(ap, const char *);
        ULONG len = va_arg(ap, ULONG);
        ULONG tag = ber_take_tag(ber, LBER_OCTETSTRING);
        if (len && !str) {
          return -1;
        }

        if (!ber_write_tlv(ber, tag, str, len)) {
          return -1;
        }

        break;
      }

      case 'O': {
        const BERVAL *bv = va_arg(ap, const BERVAL *);
        ULONG tag = ber_take_tag(ber, LBER_OCTETSTRING);
        const char *str = bv ? bv->bv_val : nullptr;
        ULONG len = bv ? bv->bv_len : 0;
        if (!ber_write_tlv(ber, tag, str, len)) {
          return -1;
        }

        break;
      }

      case 's': {
        const char *str = va_arg(ap, const char *);
        ULONG tag = ber_take_tag(ber, LBER_OCTETSTRING);
        ULONG len = str ? (ULONG)strlen(str) : 0;
        if (!ber_write_tlv(ber, tag, str, len)) {
          return -1;
        }

        break;
      }

      case 'X': {
        const char *bits = va_arg(ap, const char *);
        ULONG len = va_arg(ap, ULONG);
        ULONG tag = ber_take_tag(ber, LBER_BITSTRING);
        if (len && !bits) {
          return -1;
        }

        if (!ber_write_tlv(ber, tag, bits, len)) {
          return -1;
        }

        break;
      }

      case 'v': {
        PCHAR *vec = va_arg(ap, PCHAR *);
        ber->HasNextTag = FALSE;
        for (ULONG i = 0; vec && vec[i]; i++) {
          ULONG len = (ULONG)strlen(vec[i]);
          if (!ber_write_tlv(ber, LBER_OCTETSTRING, vec[i], len)) {
            return -1;
          }
        }

        break;
      }

      case 'V': {
        PBERVAL *vec = va_arg(ap, PBERVAL *);
        ber->HasNextTag = FALSE;
        for (ULONG i = 0; vec && vec[i]; i++) {
          if (!ber_write_tlv(
                ber, LBER_OCTETSTRING, vec[i]->bv_val, vec[i]->bv_len
              )) {
            return -1;
          }
        }

        break;
      }

      case '{':
      case '[': {
        if (ber->WriteDepth >= BER_MAX_DEPTH) {
          return -1;
        }

        ULONG def = (*p == '{') ? LBER_SEQUENCE : LBER_SET;
        ULONG tag = ber_take_tag(ber, def);
        ber->WriteStack[ber->WriteDepth].Tag = tag;
        ber->WriteStack[ber->WriteDepth].Start = ber->Len;
        ber->WriteDepth++;
        break;
      }

      case '}':
      case ']': {
        if (ber->WriteDepth == 0) {
          return -1;
        }

        ber->WriteDepth--;
        BER_WRITE_FRAME frame = ber->WriteStack[ber->WriteDepth];
        ULONG payload_len = ber->Len - frame.Start;
        BYTE hdr[10];
        ULONG hlen = ber_encode_tag(hdr, frame.Tag);
        hlen += ber_encode_len(hdr + hlen, payload_len);

        if (!ber_ensure(ber, hlen)) {
          return -1;
        }

        memmove(
          ber->Buf + frame.Start + hlen,
          ber->Buf + frame.Start,
          payload_len
        );
        memcpy(ber->Buf + frame.Start, hdr, hlen);
        ber->Len += hlen;
        break;
      }

      default:
        return -1;
    }
  }

  return 0;
}

INT ber_printf(BerElement *ber, PCSTR fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  INT rc = ber_vprintf(ber, fmt, ap);
  va_end(ap);
  return rc;
}

static ULONG ber_vscanf(BerElement *ber, PCSTR fmt, va_list ap) {
  if (!ber || !fmt) {
    return LBER_ERROR;
  }

  for (PCSTR p = fmt; *p; p++) {
    switch (*p) {
      case 't': {
        PULONG out_tag = va_arg(ap, PULONG);
        ULONG len = 0;
        ULONG tag = ber_peek_tag(ber, &len);
        if (tag == LBER_DEFAULT) {
          return LBER_ERROR;
        }

        if (out_tag) {
          *out_tag = tag;
        }

        break;
      }

      case 'i':
      case 'e': {
        PINT out_val = va_arg(ap, PINT);
        if (!ber_read_int(ber, out_val)) {
          return LBER_ERROR;
        }

        break;
      }

      case 'b': {
        PINT out_val = va_arg(ap, PINT);
        if (!ber_read_bool(ber, out_val)) {
          return LBER_ERROR;
        }

        break;
      }

      case 'n': {
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!ber_read_bytes(ber, &ptr, &len) || len != 0) {
          return LBER_ERROR;
        }

        break;
      }

      case 'a': {
        PCHAR *out_str = va_arg(ap, PCHAR *);
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!ber_read_bytes(ber, &ptr, &len)) {
          return LBER_ERROR;
        }

        PCHAR copy = dup_ansi_n((const char *)ptr, len);
        if (!copy) {
          return LBER_ERROR;
        }

        if (out_str) {
          *out_str = copy;
        }
        else {
          heap_free(copy);
        }

        break;
      }

      case 's': {
        PCHAR buf = va_arg(ap, PCHAR);
        PULONG buf_len = va_arg(ap, PULONG);
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!buf || !buf_len || !ber_read_bytes(ber, &ptr, &len)) {
          return LBER_ERROR;
        }

        if (len >= *buf_len) {
          return LBER_ERROR;
        }

        if (len) {
          memcpy(buf, ptr, len);
        }

        buf[len] = 0;
        *buf_len = len;
        break;
      }

      case 'o': {
        PBERVAL bv = va_arg(ap, PBERVAL);
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!bv || !ber_read_bytes(ber, &ptr, &len)) {
          return LBER_ERROR;
        }

        PCHAR copy = dup_ansi_n((const char *)ptr, len);
        if (!copy) {
          return LBER_ERROR;
        }

        bv->bv_val = copy;
        bv->bv_len = len;
        break;
      }

      case 'O': {
        PBERVAL *out_bv = va_arg(ap, PBERVAL *);
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!out_bv || !ber_read_bytes(ber, &ptr, &len)) {
          return LBER_ERROR;
        }

        PBERVAL bv = heap_zalloc(sizeof(*bv));
        if (!bv) {
          return LBER_ERROR;
        }

        bv->bv_val = dup_ansi_n((const char *)ptr, len);
        if (!bv->bv_val) {
          heap_free(bv);
          return LBER_ERROR;
        }

        bv->bv_len = len;
        *out_bv = bv;
        break;
      }

      case 'B':
      case 'X': {
        PCHAR *out_bits = va_arg(ap, PCHAR *);
        PULONG out_len = va_arg(ap, PULONG);
        const BYTE *ptr = nullptr;
        ULONG len = 0;
        if (!out_bits || !out_len || !ber_read_bytes(ber, &ptr, &len)) {
          return LBER_ERROR;
        }

        if (*p == 'B' && len > 0) {
          ULONG unused = ptr[0];
          if (unused > 7) {
            return LBER_ERROR;
          }

          ULONG data_len = len - 1;
          PCHAR copy = dup_ansi_n((const char *)(ptr + 1), data_len);
          if (!copy) {
            return LBER_ERROR;
          }

          *out_bits = copy;
          *out_len = data_len * 8 - (data_len ? unused : 0);
        }
        else {
          PCHAR copy = dup_ansi_n((const char *)ptr, len);
          if (!copy) {
            return LBER_ERROR;
          }

          *out_bits = copy;
          *out_len = len * 8;
        }

        break;
      }

      case 'x': {
        if (!ber_skip_element(ber)) {
          return LBER_ERROR;
        }

        break;
      }

      case 'v': {
        PCHAR **out_vec = va_arg(ap, PCHAR **);
        ULONG elem_len = 0;
        ULONG peek = ber_peek_tag(ber, &elem_len);
        if (!out_vec || peek == LBER_DEFAULT ||
            (peek & LBER_CONSTRUCTED) == 0) {
          return LBER_ERROR;
        }

        *out_vec = nullptr;
        PCHAR opaque = nullptr;
        ULONG tag = ber_first_element(ber, &elem_len, &opaque);
        ULONG count = 0;
        ULONG cap = 0;
        PCHAR *arr = nullptr;

        while (tag != LBER_DEFAULT) {
          const BYTE *ptr = nullptr;
          ULONG len = 0;
          if (!ber_read_bytes(ber, &ptr, &len)) {
            for (ULONG i = 0; i < count; i++) {
              heap_free(arr[i]);
            }

            heap_free(arr);
            return LBER_ERROR;
          }

          if (count + 1 >= cap) {
            ULONG next_cap = cap ? cap * 2 : 8;
            PCHAR *grown = arr
              ? HeapReAlloc(
                  GetProcessHeap(),
                  HEAP_ZERO_MEMORY,
                  arr,
                  next_cap * sizeof(PCHAR)
                )
              : heap_zalloc(next_cap * sizeof(PCHAR));
            if (!grown) {
              for (ULONG i = 0; i < count; i++) {
                heap_free(arr[i]);
              }

              heap_free(arr);
              return LBER_ERROR;
            }

            arr = grown;
            cap = next_cap;
          }

          arr[count] = dup_ansi_n((const char *)ptr, len);
          if (!arr[count]) {
            for (ULONG i = 0; i < count; i++) {
              heap_free(arr[i]);
            }

            heap_free(arr);
            return LBER_ERROR;
          }

          count++;
          arr[count] = nullptr;
          tag = ber_next_element(ber, &elem_len, opaque);
        }

        *out_vec = arr;
        break;
      }

      case 'V': {
        PBERVAL **out_vec = va_arg(ap, PBERVAL **);
        ULONG elem_len = 0;
        ULONG peek = ber_peek_tag(ber, &elem_len);
        if (!out_vec || peek == LBER_DEFAULT ||
            (peek & LBER_CONSTRUCTED) == 0) {
          return LBER_ERROR;
        }

        *out_vec = nullptr;
        PCHAR opaque = nullptr;
        ULONG tag = ber_first_element(ber, &elem_len, &opaque);
        ULONG count = 0;
        ULONG cap = 0;
        PBERVAL *arr = nullptr;

        while (tag != LBER_DEFAULT) {
          const BYTE *ptr = nullptr;
          ULONG len = 0;
          if (!ber_read_bytes(ber, &ptr, &len)) {
            ber_bvecfree(arr);
            return LBER_ERROR;
          }

          if (count + 1 >= cap) {
            ULONG next_cap = cap ? cap * 2 : 8;
            PBERVAL *grown = arr
              ? HeapReAlloc(
                  GetProcessHeap(),
                  HEAP_ZERO_MEMORY,
                  arr,
                  next_cap * sizeof(PBERVAL)
                )
              : heap_zalloc(next_cap * sizeof(PBERVAL));
            if (!grown) {
              ber_bvecfree(arr);
              return LBER_ERROR;
            }

            arr = grown;
            cap = next_cap;
          }

          PBERVAL item = heap_zalloc(sizeof(*item));
          if (!item) {
            ber_bvecfree(arr);
            return LBER_ERROR;
          }

          item->bv_val = dup_ansi_n((const char *)ptr, len);
          if (!item->bv_val) {
            heap_free(item);
            ber_bvecfree(arr);
            return LBER_ERROR;
          }

          item->bv_len = len;
          arr[count++] = item;
          arr[count] = nullptr;
          tag = ber_next_element(ber, &elem_len, opaque);
        }

        *out_vec = arr;
        break;
      }

      case '{':
      case '[': {
        ULONG tag = 0;
        ULONG len = 0;
        BOOL indef = FALSE;
        ULONG next = 0;
        if (ber->ReadDepth >= BER_MAX_DEPTH ||
            !ber_decode_tl(ber, ber->Pos, &tag, &len, &indef, &next) ||
            (tag & LBER_CONSTRUCTED) == 0) {
          return LBER_ERROR;
        }

        ber->ReadStack[ber->ReadDepth].PrevEnd = ber->End;
        ber->ReadStack[ber->ReadDepth].Indefinite = indef;
        ber->ReadDepth++;
        ber->Pos = next;
        if (!indef) {
          ber->End = next + len;
        }

        break;
      }

      case '}':
      case ']': {
        if (ber->ReadDepth == 0) {
          return LBER_ERROR;
        }

        ber->ReadDepth--;
        BER_READ_FRAME frame = ber->ReadStack[ber->ReadDepth];
        if (frame.Indefinite) {
          while (ber->Pos + 2 <= ber->End) {
            if (ber->Buf[ber->Pos] == 0x00 && ber->Buf[ber->Pos + 1] == 0x00) {
              ber->Pos += 2;
              break;
            }

            if (!ber_skip_element(ber)) {
              return LBER_ERROR;
            }
          }
        }
        else {
          ber->Pos = ber->End;
        }

        ber->End = frame.PrevEnd;
        break;
      }

      default:
        return LBER_ERROR;
    }
  }

  return 0;
}

ULONG ber_scanf(BerElement *ber, PCSTR fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ULONG rc = ber_vscanf(ber, fmt, ap);
  va_end(ap);
  return rc;
}

static HANDLE_DATA *handle_of(LDAP *ld) {
  HANDLE_DATA *found = nullptr;

  AcquireSRWLockShared(&g_lock);
  for (HANDLE_DATA *h = g_handles; h; h = h->Next) {
    if (&h->Public == ld) {
      found = h;
      break;
    }
  }

  ReleaseSRWLockShared(&g_lock);
  return found;
}

static LDAPSearch *search_of(LDAPSearch *block) {
  LDAPSearch *found = nullptr;

  AcquireSRWLockShared(&g_lock);
  for (LDAPSearch *s = g_searches; s; s = s->Next) {
    if (s == block) {
      found = s;
      break;
    }
  }

  ReleaseSRWLockShared(&g_lock);
  return found;
}

static void free_search_state(LDAPSearch *s) {
  if (!s) {
    return;
  }

  heap_free(s->BaseDn);
  heap_free(s->Filter);
  if (s->Attrs) {
    for (ULONG i = 0; s->Attrs[i]; i++) {
      heap_free(s->Attrs[i]);
    }

    heap_free(s->Attrs);
  }

  free_controls_array(s->ServerControls);
  free_controls_array(s->ClientControls);
  free_control(s->SortControl);
  ber_bvfree(s->Cookie);
  heap_free(s);
}

static LDAP *make_handle(const char *host, ULONG port) {
  HANDLE_DATA *h = heap_zalloc(sizeof(*h));
  if (!h) {
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  SIZE_T length = host ? strlen(host) : 0;
  h->Public.ld_host = heap_zalloc(length + 1);
  if (!h->Public.ld_host) {
    heap_free(h);
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  if (length) {
    memcpy(h->Public.ld_host, host, length);
  }

  h->Public.ld_version = 2;
  h->Options[0x11] = 2;
  h->Options[0x08] = 1;

  AcquireSRWLockExclusive(&g_lock);
  h->Next = g_handles;
  g_handles = h;
  ReleaseSRWLockExclusive(&g_lock);
  return &h->Public;
}

static LDAP *make_handle_wide(const WCHAR *host, ULONG port) {
  char narrow[512] = {};
  if (host) {
    WideCharToMultiByte(
      CP_ACP, 0, host, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr
    );
  }

  return make_handle(narrow, port);
}

LDAP *ldap_sslinitA(PSTR host, ULONG port, int secure) {
  return make_handle(host, port);
}

LDAP *ldap_sslinit(PSTR host, ULONG port, int secure) {
  return make_handle(host, port);
}

LDAP *ldap_sslinitW(PWSTR host, ULONG port, int secure) {
  return make_handle_wide(host, port);
}

LDAP *ldap_initA(PSTR host, ULONG port) {
  return make_handle(host, port);
}

LDAP *ldap_init(PSTR host, ULONG port) {
  return make_handle(host, port);
}

LDAP *ldap_initW(PWSTR host, ULONG port) {
  return make_handle_wide(host, port);
}

LDAP *ldap_openA(PSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

LDAP *ldap_open(PSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

LDAP *ldap_openW(PWSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

LDAP *cldap_openA(PSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

LDAP *cldap_open(PSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

LDAP *cldap_openW(PWSTR host, ULONG port) {
  set_last_error(LDAP_SERVER_DOWN);
  return nullptr;
}

ULONG ldap_unbind(LDAP *ld) {
  HANDLE_DATA *h = handle_of(ld);
  if (!h) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  LDAPSearch *orphaned = nullptr;

  AcquireSRWLockExclusive(&g_lock);
  for (HANDLE_DATA **at = &g_handles; *at; at = &(*at)->Next) {
    if (*at == h) {
      *at = h->Next;
      break;
    }
  }

  LDAPSearch **sp = &g_searches;
  while (*sp) {
    if ((*sp)->Ld == ld) {
      LDAPSearch *rem = *sp;
      *sp = rem->Next;
      rem->Next = orphaned;
      orphaned = rem;
    }
    else {
      sp = &(*sp)->Next;
    }
  }

  ReleaseSRWLockExclusive(&g_lock);

  while (orphaned) {
    LDAPSearch *next = orphaned->Next;
    free_search_state(orphaned);
    orphaned = next;
  }

  heap_free(h->Public.ld_host);
  heap_free(h);
  return LDAP_SUCCESS;
}

ULONG ldap_unbind_s(LDAP *ld) {
  return ldap_unbind(ld);
}

static ULONG server_down(LDAP *ld) {
  HANDLE_DATA *h = handle_of(ld);
  if (!h) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  h->Public.ld_errno = LDAP_SERVER_DOWN;
  return set_last_error(LDAP_SERVER_DOWN);
}

static ULONG start_failed(LDAP *ld) {
  server_down(ld);
  return (ULONG)-1;
}

ULONG ldap_connect(LDAP *ld, PVOID timeout) {
  return server_down(ld);
}

ULONG ldap_abandon(LDAP *ld, ULONG message) {
  return handle_of(ld) ? LDAP_SUCCESS : set_last_error(LDAP_PARAM_ERROR);
}

static BOOL option_known(int option) {
  return option >= 0 && option < OPTION_COUNT;
}

static BOOL option_by_value(int option) {
  switch (option) {
    case 0x08:
    case 0x0a:
    case 0x40:
    case 0x91:
    case 0x95:
    case 0x96:
    case 0x98:
    case 0x9a:
      return TRUE;
  }

  return FALSE;
}

ULONG ldap_set_optionW(LDAP *ld, int option, const void *value) {
  HANDLE_DATA *h = handle_of(ld);
  if (!h || !option_known(option) ||
      option == LDAP_OPT_HOST_NAME || option == LDAP_OPT_ERROR_NUMBER) {
    return LDAP_PARAM_ERROR;
  }

  if (option_by_value(option)) {
    h->Options[option] = (ULONG_PTR)value;
  }
  else if (value) {
    h->Options[option] = *(const ULONG *)value;
  }
  else {
    return LDAP_PARAM_ERROR;
  }

  if (option == LDAP_OPT_PROTOCOL_VERSION) {
    h->Public.ld_version = (ULONG)h->Options[option];
  }

  return LDAP_SUCCESS;
}

ULONG ldap_set_optionA(LDAP *ld, int option, const void *value) {
  return ldap_set_optionW(ld, option, value);
}

ULONG ldap_set_option(LDAP *ld, int option, const void *value) {
  return ldap_set_optionW(ld, option, value);
}

ULONG ldap_get_optionW(LDAP *ld, int option, void *value) {
  HANDLE_DATA *h = handle_of(ld);
  if (!value || !option_known(option) || !h) {
    return LDAP_PARAM_ERROR;
  }

  if (option == LDAP_OPT_HOST_NAME) {
    *(PCHAR *)value = h->Public.ld_host;
  }
  else if (option == LDAP_OPT_ERROR_NUMBER) {
    *(ULONG *)value = h->Public.ld_errno;
  }
  else {
    *(ULONG *)value = (ULONG)h->Options[option];
  }

  return LDAP_SUCCESS;
}

ULONG ldap_get_optionA(LDAP *ld, int option, void *value) {
  return ldap_get_optionW(ld, option, value);
}

ULONG ldap_get_option(LDAP *ld, int option, void *value) {
  return ldap_get_optionW(ld, option, value);
}

#define SYNC_2(name) \
  ULONG name(LDAP *ld, ARG a) { \
    return server_down(ld); \
  }
#define SYNC_3(name) \
  ULONG name(LDAP *ld, ARG a, ARG b) { \
    return server_down(ld); \
  }
#define SYNC_4(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c) { \
    return server_down(ld); \
  }
#define SYNC_5(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c, ARG d) { \
    return server_down(ld); \
  }
#define SYNC_7(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, ARG f) { \
    return server_down(ld); \
  }
#define ASYNC_2(name) \
  ULONG name(LDAP *ld, ARG a) { \
    return start_failed(ld); \
  }
#define ASYNC_3(name) \
  ULONG name(LDAP *ld, ARG a, ARG b) { \
    return start_failed(ld); \
  }
#define ASYNC_4(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c) { \
    return start_failed(ld); \
  }
#define ASYNC_6(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e) { \
    return start_failed(ld); \
  }
#define EXT_ASYNC_5(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c, ULONG *msg_num) { \
    if (msg_num) { \
      *msg_num = (ULONG)-1; \
    } \
    return server_down(ld); \
  }
#define EXT_ASYNC_6(name) \
  ULONG name(LDAP *ld, ARG a, ARG b, ARG c, ARG d, ULONG *msg_num) { \
    if (msg_num) { \
      *msg_num = (ULONG)-1; \
    } \
    return server_down(ld); \
  }
#define EXT_ASYNC_8(name) \
  ULONG name( \
    LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, ARG f, ULONG *msg_num \
  ) { \
    if (msg_num) { \
      *msg_num = (ULONG)-1; \
    } \
    return server_down(ld); \
  }
#define EXT_ASYNC_11(name) \
  ULONG name( \
    LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, \
    ARG f, ARG g, ARG h, ARG i, ULONG *msg_num \
  ) { \
    if (msg_num) { \
      *msg_num = (ULONG)-1; \
    } \
    return server_down(ld); \
  }
#define SEARCH_SYNC_7(name) \
  ULONG name( \
    LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, LDAPMessage **res \
  ) { \
    if (res) { \
      *res = nullptr; \
    } \
    return server_down(ld); \
  }
#define SEARCH_SYNC_8(name) \
  ULONG name( \
    LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, ARG f, LDAPMessage **res \
  ) { \
    if (res) { \
      *res = nullptr; \
    } \
    return server_down(ld); \
  }
#define SEARCH_SYNC_11(name) \
  ULONG name( \
    LDAP *ld, ARG a, ARG b, ARG c, ARG d, ARG e, \
    ARG f, ARG g, ARG h, ARG i, LDAPMessage **res \
  ) { \
    if (res) { \
      *res = nullptr; \
    } \
    return server_down(ld); \
  }

ASYNC_4(ldap_bindA)
ASYNC_4(ldap_bindW)
ASYNC_4(ldap_bind)
SYNC_4(ldap_bind_sA)
SYNC_4(ldap_bind_sW)
SYNC_4(ldap_bind_s)
ASYNC_3(ldap_simple_bindA)
ASYNC_3(ldap_simple_bindW)
ASYNC_3(ldap_simple_bind)
SYNC_3(ldap_simple_bind_sA)
SYNC_3(ldap_simple_bind_sW)
SYNC_3(ldap_simple_bind_s)
SYNC_7(ldap_sasl_bindA)
SYNC_7(ldap_sasl_bindW)
SYNC_7(ldap_sasl_bind_sA)
SYNC_7(ldap_sasl_bind_sW)

ASYNC_6(ldap_searchA)
ASYNC_6(ldap_searchW)
ASYNC_6(ldap_search)
SEARCH_SYNC_7(ldap_search_sA)
SEARCH_SYNC_7(ldap_search_sW)
SEARCH_SYNC_7(ldap_search_s)
SEARCH_SYNC_8(ldap_search_stA)
SEARCH_SYNC_8(ldap_search_stW)
SEARCH_SYNC_8(ldap_search_st)
EXT_ASYNC_11(ldap_search_extA)
EXT_ASYNC_11(ldap_search_extW)
EXT_ASYNC_11(ldap_search_ext)
SEARCH_SYNC_11(ldap_search_ext_sA)
SEARCH_SYNC_11(ldap_search_ext_sW)
SEARCH_SYNC_11(ldap_search_ext_s)

ASYNC_3(ldap_addA)
ASYNC_3(ldap_addW)
ASYNC_3(ldap_add)
SYNC_3(ldap_add_sA)
SYNC_3(ldap_add_sW)
SYNC_3(ldap_add_s)
EXT_ASYNC_6(ldap_add_extA)
EXT_ASYNC_6(ldap_add_extW)
EXT_ASYNC_6(ldap_add_ext)
SYNC_5(ldap_add_ext_sA)
SYNC_5(ldap_add_ext_sW)
SYNC_5(ldap_add_ext_s)

ASYNC_3(ldap_modifyA)
ASYNC_3(ldap_modifyW)
ASYNC_3(ldap_modify)
SYNC_3(ldap_modify_sA)
SYNC_3(ldap_modify_sW)
SYNC_3(ldap_modify_s)
EXT_ASYNC_6(ldap_modify_extA)
EXT_ASYNC_6(ldap_modify_extW)
EXT_ASYNC_6(ldap_modify_ext)
SYNC_5(ldap_modify_ext_sA)
SYNC_5(ldap_modify_ext_sW)
SYNC_5(ldap_modify_ext_s)

ASYNC_2(ldap_deleteA)
ASYNC_2(ldap_deleteW)
ASYNC_2(ldap_delete)
SYNC_2(ldap_delete_sA)
SYNC_2(ldap_delete_sW)
SYNC_2(ldap_delete_s)
EXT_ASYNC_5(ldap_delete_extA)
EXT_ASYNC_5(ldap_delete_extW)
EXT_ASYNC_5(ldap_delete_ext)
SYNC_4(ldap_delete_ext_sA)
SYNC_4(ldap_delete_ext_sW)
SYNC_4(ldap_delete_ext_s)

ASYNC_4(ldap_compareA)
ASYNC_4(ldap_compareW)
ASYNC_4(ldap_compare)
SYNC_4(ldap_compare_sA)
SYNC_4(ldap_compare_sW)
SYNC_4(ldap_compare_s)
EXT_ASYNC_8(ldap_compare_extA)
EXT_ASYNC_8(ldap_compare_extW)
EXT_ASYNC_8(ldap_compare_ext)
SYNC_7(ldap_compare_ext_sA)
SYNC_7(ldap_compare_ext_sW)
SYNC_7(ldap_compare_ext_s)

ASYNC_3(ldap_modrdnA)
ASYNC_3(ldap_modrdnW)
ASYNC_3(ldap_modrdn)
SYNC_3(ldap_modrdn_sA)
SYNC_3(ldap_modrdn_sW)
SYNC_3(ldap_modrdn_s)
ASYNC_4(ldap_modrdn2A)
ASYNC_4(ldap_modrdn2W)
ASYNC_4(ldap_modrdn2)
SYNC_4(ldap_modrdn2_sA)
SYNC_4(ldap_modrdn2_sW)
SYNC_4(ldap_modrdn2_s)

EXT_ASYNC_8(ldap_rename_extA)
EXT_ASYNC_8(ldap_rename_extW)
EXT_ASYNC_8(ldap_rename_ext)
SYNC_7(ldap_rename_ext_sA)
SYNC_7(ldap_rename_ext_sW)
SYNC_7(ldap_rename_ext_s)

ULONG ldap_result(
  LDAP *ld, ULONG message, ULONG all, PVOID timeout, LDAPMessage **result
) {
  if (result) {
    *result = nullptr;
  }

  server_down(ld);
  return (ULONG)-1;
}

static void free_attr_list(LDAP_ATTR *attr) {
  while (attr) {
    LDAP_ATTR *next = attr->Next;
    heap_free(attr->Name);
    if (attr->Values) {
      for (ULONG i = 0; i < attr->ValueCount; i++) {
        ber_bvfree(attr->Values[i]);
      }

      heap_free(attr->Values);
    }

    heap_free(attr);
    attr = next;
  }
}

ULONG ldap_msgfree(LDAPMessage *message) {
  ULONG last_type = LDAP_SUCCESS;

  while (message) {
    LDAPMessage *next = message->lm_chain;
    last_type = message->lm_msgtype;
    heap_free(message->Dn);
    free_attr_list(message->Attrs);
    heap_free(message->MatchedDn);
    heap_free(message->ErrorMessage);

    if (message->Referrals) {
      for (ULONG i = 0; message->Referrals[i]; i++) {
        heap_free(message->Referrals[i]);
      }

      heap_free(message->Referrals);
    }

    free_controls_array(message->Controls);
    if (message->lm_ber) {
      ber_free((BerElement *)message->lm_ber, 1);
    }

    heap_free(message);
    message = next;
  }

  return last_type;
}

static LDAPMessage *find_result_message(LDAPMessage *res) {
  LDAPMessage *found = nullptr;

  for (LDAPMessage *m = res; m; m = m->lm_chain) {
    if (m->lm_msgtype != LDAP_RES_SEARCH_ENTRY &&
        m->lm_msgtype != LDAP_RES_SEARCH_REFERENCE) {
      found = m;
    }
  }

  return found;
}

ULONG ldap_result2error(LDAP *ld, LDAPMessage *message, ULONG free_it) {
  HANDLE_DATA *h = handle_of(ld);
  if (!h) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (!message) {
    return set_last_error(LDAP_NO_RESULTS_RETURNED);
  }

  LDAPMessage *res = find_result_message(message);
  ULONG rc = res ? res->lm_returncode : message->lm_returncode;
  h->Public.ld_errno = rc;
  if (free_it) {
    ldap_msgfree(message);
  }

  return set_last_error(rc);
}

static ULONG parse_result_common(
  LDAP *ld,
  LDAPMessage *message,
  PULONG return_code,
  PVOID *matched_dn,
  PVOID *error_message,
  PVOID **referrals,
  LDAPCONTROL ***server_controls,
  BOOLEAN free_it,
  BOOL wide
) {
  if (return_code) {
    *return_code = 0;
  }

  if (matched_dn) {
    *matched_dn = nullptr;
  }

  if (error_message) {
    *error_message = nullptr;
  }

  if (referrals) {
    *referrals = nullptr;
  }

  if (server_controls) {
    *server_controls = nullptr;
  }

  HANDLE_DATA *h = handle_of(ld);
  if (!h) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (!message) {
    return set_last_error(LDAP_NO_RESULTS_RETURNED);
  }

  LDAPMessage *res = find_result_message(message);
  if (!res) {
    if (free_it) {
      ldap_msgfree(message);
    }

    return set_last_error(LDAP_NO_RESULTS_RETURNED);
  }

  if (return_code) {
    *return_code = res->lm_returncode;
  }

  if (matched_dn && res->MatchedDn) {
    *matched_dn = dup_utf8_as(res->MatchedDn, wide);
    if (!*matched_dn) {
      return set_last_error(LDAP_NO_MEMORY);
    }
  }

  if (error_message && res->ErrorMessage) {
    *error_message = dup_utf8_as(res->ErrorMessage, wide);
    if (!*error_message) {
      return set_last_error(LDAP_NO_MEMORY);
    }
  }

  if (referrals && res->Referrals) {
    ULONG count = 0;
    while (res->Referrals[count]) {
      count++;
    }

    PVOID *arr = heap_zalloc((SIZE_T)(count + 1) * sizeof(PVOID));
    if (!arr) {
      return set_last_error(LDAP_NO_MEMORY);
    }

    for (ULONG i = 0; i < count; i++) {
      arr[i] = dup_utf8_as(res->Referrals[i], wide);
      if (!arr[i]) {
        for (ULONG j = 0; j < i; j++) {
          heap_free(arr[j]);
        }

        heap_free(arr);
        return set_last_error(LDAP_NO_MEMORY);
      }
    }

    *referrals = arr;
  }

  if (server_controls && res->Controls) {
    *server_controls = clone_controls(res->Controls, FALSE, wide);
    if (!*server_controls) {
      return set_last_error(LDAP_NO_MEMORY);
    }
  }

  h->Public.ld_errno = res->lm_returncode;
  if (free_it) {
    ldap_msgfree(message);
  }

  return LDAP_SUCCESS;
}

ULONG ldap_parse_resultW(
  LDAP *ld,
  LDAPMessage *message,
  PULONG return_code,
  PWCHAR *matched_dn,
  PWCHAR *error_message,
  PWCHAR **referrals,
  LDAPCONTROL ***server_controls,
  BOOLEAN free_it
) {
  return parse_result_common(
    ld,
    message,
    return_code,
    (PVOID *)matched_dn,
    (PVOID *)error_message,
    (PVOID **)referrals,
    server_controls,
    free_it,
    TRUE
  );
}

ULONG ldap_parse_resultA(
  LDAP *ld,
  LDAPMessage *message,
  PULONG return_code,
  PCHAR *matched_dn,
  PCHAR *error_message,
  PCHAR **referrals,
  LDAPCONTROL ***server_controls,
  BOOLEAN free_it
) {
  return parse_result_common(
    ld,
    message,
    return_code,
    (PVOID *)matched_dn,
    (PVOID *)error_message,
    (PVOID **)referrals,
    server_controls,
    free_it,
    FALSE
  );
}

ULONG ldap_parse_result(
  LDAP *ld,
  LDAPMessage *message,
  PULONG return_code,
  PCHAR *matched_dn,
  PCHAR *error_message,
  PCHAR **referrals,
  LDAPCONTROL ***server_controls,
  BOOLEAN free_it
) {
  return ldap_parse_resultA(
    ld,
    message,
    return_code,
    matched_dn,
    error_message,
    referrals,
    server_controls,
    free_it
  );
}

LDAPMessage *ldap_first_entry(LDAP *ld, LDAPMessage *message) {
  if (!handle_of(ld) || !message) {
    return nullptr;
  }

  for (LDAPMessage *m = message; m; m = m->lm_chain) {
    if (m->lm_msgtype == LDAP_RES_SEARCH_ENTRY) {
      return m;
    }
  }

  return nullptr;
}

LDAPMessage *ldap_next_entry(LDAP *ld, LDAPMessage *entry) {
  if (!handle_of(ld) || !entry) {
    return nullptr;
  }

  for (LDAPMessage *m = entry->lm_chain; m; m = m->lm_chain) {
    if (m->lm_msgtype == LDAP_RES_SEARCH_ENTRY) {
      return m;
    }
  }

  return nullptr;
}

ULONG ldap_count_entries(LDAP *ld, LDAPMessage *message) {
  if (!handle_of(ld)) {
    set_last_error(LDAP_PARAM_ERROR);
    return (ULONG)-1;
  }

  ULONG count = 0;
  for (LDAPMessage *m = message; m; m = m->lm_chain) {
    if (m->lm_msgtype == LDAP_RES_SEARCH_ENTRY) {
      count++;
    }
  }

  return count;
}

static PVOID first_attribute_common(
  LDAP *ld, LDAPMessage *entry, BerElement **element, BOOL wide
) {
  if (element) {
    *element = nullptr;
  }

  if (!handle_of(ld) || !entry || !element) {
    set_last_error(LDAP_PARAM_ERROR);
    return nullptr;
  }

  if (entry->lm_msgtype != LDAP_RES_SEARCH_ENTRY || !entry->Attrs) {
    return nullptr;
  }

  BerElement *ber = heap_zalloc(sizeof(*ber));
  if (!ber) {
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  PVOID name = dup_utf8_as(entry->Attrs->Name, wide);
  if (!name) {
    heap_free(ber);
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  ber->AttrCursor = entry->Attrs->Next;
  *element = ber;
  return name;
}

PCHAR ldap_first_attributeA(LDAP *ld, LDAPMessage *entry, BerElement **elem) {
  return (PCHAR)first_attribute_common(ld, entry, elem, FALSE);
}

PWCHAR ldap_first_attributeW(LDAP *ld, LDAPMessage *entry, BerElement **elem) {
  return (PWCHAR)first_attribute_common(ld, entry, elem, TRUE);
}

PCHAR ldap_first_attribute(LDAP *ld, LDAPMessage *entry, BerElement **elem) {
  return (PCHAR)first_attribute_common(ld, entry, elem, FALSE);
}

static PVOID next_attribute_common(
  LDAP *ld, LDAPMessage *entry, BerElement *element, BOOL wide
) {
  if (!handle_of(ld) || !entry || !element) {
    return nullptr;
  }

  LDAP_ATTR *cur = element->AttrCursor;
  if (!cur) {
    return nullptr;
  }

  element->AttrCursor = cur->Next;
  return dup_utf8_as(cur->Name, wide);
}

PCHAR ldap_next_attributeA(LDAP *ld, LDAPMessage *entry, BerElement *elem) {
  return (PCHAR)next_attribute_common(ld, entry, elem, FALSE);
}

PWCHAR ldap_next_attributeW(LDAP *ld, LDAPMessage *entry, BerElement *elem) {
  return (PWCHAR)next_attribute_common(ld, entry, elem, TRUE);
}

PCHAR ldap_next_attribute(LDAP *ld, LDAPMessage *entry, BerElement *elem) {
  return (PCHAR)next_attribute_common(ld, entry, elem, FALSE);
}

static PVOID get_dn_common(LDAP *ld, LDAPMessage *entry, BOOL wide) {
  if (!handle_of(ld) || !entry || !entry->Dn) {
    return nullptr;
  }

  return dup_utf8_as(entry->Dn, wide);
}

PCHAR ldap_get_dnA(LDAP *ld, LDAPMessage *entry) {
  return (PCHAR)get_dn_common(ld, entry, FALSE);
}

PWCHAR ldap_get_dnW(LDAP *ld, LDAPMessage *entry) {
  return (PWCHAR)get_dn_common(ld, entry, TRUE);
}

PCHAR ldap_get_dn(LDAP *ld, LDAPMessage *entry) {
  return (PCHAR)get_dn_common(ld, entry, FALSE);
}

static LDAP_ATTR *find_attr(LDAPMessage *entry, const void *attr, BOOL wide) {
  if (!entry || !attr) {
    return nullptr;
  }

  PCHAR key = dup_input_str(attr, wide);
  if (!key) {
    return nullptr;
  }

  LDAP_ATTR *found = nullptr;
  for (LDAP_ATTR *a = entry->Attrs; a; a = a->Next) {
    if (a->Name && _stricmp(a->Name, key) == 0) {
      found = a;
      break;
    }
  }

  heap_free(key);
  return found;
}

static PVOID *get_values_common(
  LDAP *ld, LDAPMessage *entry, const void *attr, BOOL wide
) {
  if (!handle_of(ld) || !entry || !attr) {
    return nullptr;
  }

  LDAP_ATTR *a = find_attr(entry, attr, wide);
  if (!a || a->ValueCount == 0 || !a->Values) {
    return nullptr;
  }

  PVOID *arr = heap_zalloc((SIZE_T)(a->ValueCount + 1) * sizeof(PVOID));
  if (!arr) {
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  for (ULONG i = 0; i < a->ValueCount; i++) {
    PBERVAL bv = a->Values[i];
    if (!bv) {
      continue;
    }

    if (wide) {
      arr[i] = utf8_to_wide_n(
        bv->bv_val ? bv->bv_val : "", (int)bv->bv_len
      );
    }
    else {
      arr[i] = dup_ansi_n(bv->bv_val, bv->bv_len);
    }

    if (!arr[i]) {
      for (ULONG j = 0; j < i; j++) {
        heap_free(arr[j]);
      }

      heap_free(arr);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  return arr;
}

PCHAR *ldap_get_valuesA(LDAP *ld, LDAPMessage *entry, PCHAR attribute) {
  return (PCHAR *)get_values_common(ld, entry, attribute, FALSE);
}

PWCHAR *ldap_get_valuesW(LDAP *ld, LDAPMessage *entry, PWCHAR attribute) {
  return (PWCHAR *)get_values_common(ld, entry, attribute, TRUE);
}

PCHAR *ldap_get_values(LDAP *ld, LDAPMessage *entry, PCHAR attribute) {
  return (PCHAR *)get_values_common(ld, entry, attribute, FALSE);
}

static PBERVAL *get_values_len_common(
  LDAP *ld, LDAPMessage *entry, const void *attr, BOOL wide
) {
  if (!handle_of(ld) || !entry || !attr) {
    return nullptr;
  }

  LDAP_ATTR *a = find_attr(entry, attr, wide);
  if (!a || a->ValueCount == 0 || !a->Values) {
    return nullptr;
  }

  PBERVAL *arr = heap_zalloc((SIZE_T)(a->ValueCount + 1) * sizeof(PBERVAL));
  if (!arr) {
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  for (ULONG i = 0; i < a->ValueCount; i++) {
    arr[i] = ber_bvdup(a->Values[i]);
    if (!arr[i]) {
      ber_bvecfree(arr);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  return arr;
}

PBERVAL *ldap_get_values_lenA(LDAP *ld, LDAPMessage *entry, PCHAR attribute) {
  return get_values_len_common(ld, entry, attribute, FALSE);
}

PBERVAL *ldap_get_values_lenW(LDAP *ld, LDAPMessage *entry, PWCHAR attribute) {
  return get_values_len_common(ld, entry, attribute, TRUE);
}

PBERVAL *ldap_get_values_len(LDAP *ld, LDAPMessage *entry, PCHAR attribute) {
  return get_values_len_common(ld, entry, attribute, FALSE);
}

static ULONG count_ptr_array(PVOID *values) {
  if (!values) {
    return 0;
  }

  ULONG count = 0;
  while (values[count]) {
    count++;
  }

  return count;
}

ULONG ldap_count_valuesA(PCHAR *values) {
  return count_ptr_array((PVOID *)values);
}

ULONG ldap_count_valuesW(PWCHAR *values) {
  return count_ptr_array((PVOID *)values);
}

ULONG ldap_count_values(PCHAR *values) {
  return count_ptr_array((PVOID *)values);
}

ULONG ldap_count_values_len(PBERVAL *values) {
  return count_ptr_array((PVOID *)values);
}

static ULONG free_ptr_array(PVOID *values) {
  if (values) {
    for (ULONG i = 0; values[i]; i++) {
      heap_free(values[i]);
    }

    heap_free(values);
  }

  return LDAP_SUCCESS;
}

ULONG ldap_value_freeA(PCHAR *values) {
  return free_ptr_array((PVOID *)values);
}

ULONG ldap_value_freeW(PWCHAR *values) {
  return free_ptr_array((PVOID *)values);
}

ULONG ldap_value_free(PCHAR *values) {
  return free_ptr_array((PVOID *)values);
}

ULONG ldap_value_free_len(PBERVAL *values) {
  ber_bvecfree(values);
  return LDAP_SUCCESS;
}

void ldap_memfreeA(PCHAR memory) {
  heap_free(memory);
}

void ldap_memfreeW(PWCHAR memory) {
  heap_free(memory);
}

void ldap_memfree(PCHAR memory) {
  heap_free(memory);
}

static ULONG encode_sort_control_common(
  LDAP *ld,
  LDAP_SORT_KEY **keys,
  LDAPCONTROL *control,
  BOOLEAN critical,
  BOOL wide
) {
  if (!handle_of(ld) || !keys || !control) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  BerElement *ber = ber_alloc_t(LBER_USE_DER);
  if (!ber) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  if (ber_printf(ber, "{") < 0) {
    ber_free(ber, 1);
    return set_last_error(LDAP_ENCODING_ERROR);
  }

  for (ULONG i = 0; keys[i]; i++) {
    PCHAR attr = dup_input_str(keys[i]->sk_attrtype, wide);
    PCHAR rule = dup_input_str(keys[i]->sk_matchruleoid, wide);
    INT rc = ber_printf(ber, "{s", attr ? attr : "");

    if (rc == 0 && rule && rule[0]) {
      rc = ber_printf(ber, "ts", 0x80U, rule);
    }

    if (rc == 0 && keys[i]->sk_reverseorder) {
      rc = ber_printf(ber, "tb", 0x81U, 1);
    }

    if (rc == 0) {
      rc = ber_printf(ber, "}");
    }

    heap_free(attr);
    heap_free(rule);
    if (rc < 0) {
      ber_free(ber, 1);
      return set_last_error(LDAP_ENCODING_ERROR);
    }
  }

  if (ber_printf(ber, "}") < 0) {
    ber_free(ber, 1);
    return set_last_error(LDAP_ENCODING_ERROR);
  }

  PBERVAL flat = nullptr;
  if (ber_flatten(ber, &flat) < 0) {
    ber_free(ber, 1);
    return set_last_error(LDAP_ENCODING_ERROR);
  }

  ber_free(ber, 1);

  PVOID oid = dup_oid_str(
    LDAP_SERVER_SORT_OID, LDAP_SERVER_SORT_OID_W, wide
  );
  if (!oid) {
    ber_bvfree(flat);
    return set_last_error(LDAP_NO_MEMORY);
  }

  control->ldctl_oid = oid;
  control->ldctl_value.bv_len = flat->bv_len;
  control->ldctl_value.bv_val = flat->bv_val;
  control->ldctl_iscritical = critical;
  heap_free(flat);
  return LDAP_SUCCESS;
}

ULONG ldap_encode_sort_controlA(
  LDAP *ld, LDAP_SORT_KEY **keys, LDAPCONTROL *control, BOOLEAN critical
) {
  return encode_sort_control_common(ld, keys, control, critical, FALSE);
}

ULONG ldap_encode_sort_controlW(
  LDAP *ld, LDAP_SORT_KEY **keys, LDAPCONTROL *control, BOOLEAN critical
) {
  return encode_sort_control_common(ld, keys, control, critical, TRUE);
}

static ULONG create_sort_control_common(
  LDAP *ld,
  LDAP_SORT_KEY **keys,
  BOOLEAN critical,
  LDAPCONTROL **control,
  BOOL wide
) {
  if (!control) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  *control = nullptr;
  LDAPCONTROL *made = heap_zalloc(sizeof(*made));
  if (!made) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  ULONG rc = encode_sort_control_common(ld, keys, made, critical, wide);
  if (rc != LDAP_SUCCESS) {
    heap_free(made);
    return rc;
  }

  *control = made;
  return LDAP_SUCCESS;
}

ULONG ldap_create_sort_controlA(
  LDAP *ld, LDAP_SORT_KEY **keys, BOOLEAN critical, LDAPCONTROL **control
) {
  return create_sort_control_common(ld, keys, critical, control, FALSE);
}

ULONG ldap_create_sort_controlW(
  LDAP *ld, LDAP_SORT_KEY **keys, BOOLEAN critical, LDAPCONTROL **control
) {
  return create_sort_control_common(ld, keys, critical, control, TRUE);
}

ULONG ldap_create_sort_control(
  LDAP *ld, LDAP_SORT_KEY **keys, BOOLEAN critical, LDAPCONTROL **control
) {
  return create_sort_control_common(ld, keys, critical, control, FALSE);
}

static ULONG parse_sort_control_common(
  LDAP *ld,
  LDAPCONTROL **controls,
  PULONG result,
  PVOID *attribute,
  BOOL wide
) {
  if (result) {
    *result = 0;
  }

  if (attribute) {
    *attribute = nullptr;
  }

  if (!handle_of(ld)) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (!controls) {
    return set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  LDAPCONTROL *found = nullptr;
  for (ULONG i = 0; controls[i]; i++) {
    if (oid_matches(
          controls[i]->ldctl_oid,
          LDAP_SERVER_RESP_SORT_OID,
          LDAP_SERVER_RESP_SORT_OID_W,
          wide
        )) {
      found = controls[i];
      break;
    }
  }

  if (!found) {
    return set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  BerElement *ber = ber_init(&found->ldctl_value);
  if (!ber) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  INT sort_res = 0;
  if (ber_scanf(ber, "{e", &sort_res) == LBER_ERROR) {
    ber_free(ber, 1);
    return set_last_error(LDAP_DECODING_ERROR);
  }

  PCHAR attr_a = nullptr;
  ULONG peek_len = 0;
  if (ber_peek_tag(ber, &peek_len) == 0x80U) {
    if (ber_scanf(ber, "a", &attr_a) == LBER_ERROR) {
      ber_free(ber, 1);
      return set_last_error(LDAP_DECODING_ERROR);
    }
  }

  if (ber_scanf(ber, "}") == LBER_ERROR) {
    heap_free(attr_a);
    ber_free(ber, 1);
    return set_last_error(LDAP_DECODING_ERROR);
  }

  ber_free(ber, 1);
  if (result) {
    *result = (ULONG)sort_res;
  }

  if (attribute && attr_a) {
    if (wide) {
      *attribute = utf8_to_wide_n(attr_a, -1);
      heap_free(attr_a);
      if (!*attribute) {
        return set_last_error(LDAP_NO_MEMORY);
      }
    }
    else {
      *attribute = attr_a;
    }
  }
  else {
    heap_free(attr_a);
  }

  return LDAP_SUCCESS;
}

ULONG ldap_parse_sort_controlA(
  LDAP *ld, LDAPCONTROL **controls, PULONG result, PCHAR *attribute
) {
  return parse_sort_control_common(
    ld, controls, result, (PVOID *)attribute, FALSE
  );
}

ULONG ldap_parse_sort_controlW(
  LDAP *ld, LDAPCONTROL **controls, PULONG result, PWCHAR *attribute
) {
  return parse_sort_control_common(
    ld, controls, result, (PVOID *)attribute, TRUE
  );
}

ULONG ldap_parse_sort_control(
  LDAP *ld, LDAPCONTROL **controls, PULONG result, PCHAR *attribute
) {
  return parse_sort_control_common(
    ld, controls, result, (PVOID *)attribute, FALSE
  );
}

static ULONG create_page_control_common(
  LDAP *ld,
  ULONG page_size,
  PBERVAL cookie,
  UCHAR critical,
  LDAPCONTROL **control,
  BOOL wide
) {
  if (!control) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  *control = nullptr;
  if (!handle_of(ld)) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  BerElement *ber = ber_alloc_t(LBER_USE_DER);
  if (!ber) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  const char *cval = (cookie && cookie->bv_val) ? cookie->bv_val : "";
  ULONG clen = cookie ? cookie->bv_len : 0;
  if (ber_printf(ber, "{io}", (INT)page_size, cval, clen) < 0) {
    ber_free(ber, 1);
    return set_last_error(LDAP_ENCODING_ERROR);
  }

  PBERVAL flat = nullptr;
  if (ber_flatten(ber, &flat) < 0) {
    ber_free(ber, 1);
    return set_last_error(LDAP_ENCODING_ERROR);
  }

  ber_free(ber, 1);

  LDAPCONTROL *made = heap_zalloc(sizeof(*made));
  if (!made) {
    ber_bvfree(flat);
    return set_last_error(LDAP_NO_MEMORY);
  }

  made->ldctl_oid = dup_oid_str(
    LDAP_PAGED_RESULT_OID, LDAP_PAGED_RESULT_OID_W, wide
  );
  if (!made->ldctl_oid) {
    ber_bvfree(flat);
    heap_free(made);
    return set_last_error(LDAP_NO_MEMORY);
  }

  made->ldctl_value.bv_len = flat->bv_len;
  made->ldctl_value.bv_val = flat->bv_val;
  made->ldctl_iscritical = critical;
  heap_free(flat);

  *control = made;
  return LDAP_SUCCESS;
}

ULONG ldap_create_page_controlA(
  LDAP *ld, ULONG page_size, PBERVAL cookie, UCHAR crit, LDAPCONTROL **ctrl
) {
  return create_page_control_common(ld, page_size, cookie, crit, ctrl, FALSE);
}

ULONG ldap_create_page_controlW(
  LDAP *ld, ULONG page_size, PBERVAL cookie, UCHAR crit, LDAPCONTROL **ctrl
) {
  return create_page_control_common(ld, page_size, cookie, crit, ctrl, TRUE);
}

ULONG ldap_create_page_control(
  LDAP *ld, ULONG page_size, PBERVAL cookie, UCHAR crit, LDAPCONTROL **ctrl
) {
  return create_page_control_common(ld, page_size, cookie, crit, ctrl, FALSE);
}

static ULONG parse_page_control_common(
  LDAP *ld,
  LDAPCONTROL **controls,
  PULONG total_count,
  PBERVAL *cookie,
  BOOL wide
) {
  if (total_count) {
    *total_count = 0;
  }

  if (cookie) {
    *cookie = nullptr;
  }

  if (!handle_of(ld)) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (!controls) {
    return set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  LDAPCONTROL *found = nullptr;
  for (ULONG i = 0; controls[i]; i++) {
    if (oid_matches(
          controls[i]->ldctl_oid,
          LDAP_PAGED_RESULT_OID,
          LDAP_PAGED_RESULT_OID_W,
          wide
        )) {
      found = controls[i];
      break;
    }
  }

  if (!found) {
    return set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  BerElement *ber = ber_init(&found->ldctl_value);
  if (!ber) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  INT count = 0;
  PBERVAL out_cookie = nullptr;
  if (ber_scanf(ber, "{iO}", &count, &out_cookie) == LBER_ERROR) {
    ber_bvfree(out_cookie);
    ber_free(ber, 1);
    return set_last_error(LDAP_DECODING_ERROR);
  }

  ber_free(ber, 1);
  if (total_count) {
    *total_count = (ULONG)count;
  }

  if (cookie) {
    *cookie = out_cookie;
  }
  else {
    ber_bvfree(out_cookie);
  }

  return LDAP_SUCCESS;
}

ULONG ldap_parse_page_controlA(
  LDAP *ld, LDAPCONTROL **controls, PULONG total_count, PBERVAL *cookie
) {
  return parse_page_control_common(ld, controls, total_count, cookie, FALSE);
}

ULONG ldap_parse_page_controlW(
  LDAP *ld, LDAPCONTROL **controls, PULONG total_count, PBERVAL *cookie
) {
  return parse_page_control_common(ld, controls, total_count, cookie, TRUE);
}

ULONG ldap_parse_page_control(
  LDAP *ld, LDAPCONTROL **controls, PULONG total_count, PBERVAL *cookie
) {
  return parse_page_control_common(ld, controls, total_count, cookie, FALSE);
}

static INT create_vlv_control_common(
  LDAP *ld,
  LDAP_VLV_INFO *vlv,
  UCHAR critical,
  LDAPCONTROL **control,
  BOOL wide
) {
  if (!control) {
    return (INT)set_last_error(LDAP_PARAM_ERROR);
  }

  *control = nullptr;
  if (!handle_of(ld) || !vlv) {
    return (INT)set_last_error(LDAP_PARAM_ERROR);
  }

  BerElement *ber = ber_alloc_t(LBER_USE_DER);
  if (!ber) {
    return (INT)set_last_error(LDAP_NO_MEMORY);
  }

  INT rc = ber_printf(
    ber, "{ii", (INT)vlv->ldvlv_before_count, (INT)vlv->ldvlv_after_count
  );
  if (rc == 0) {
    if (vlv->ldvlv_attrvalue) {
      const char *val = vlv->ldvlv_attrvalue->bv_val
        ? vlv->ldvlv_attrvalue->bv_val
        : "";
      rc = ber_printf(ber, "to", 0x81U, val, vlv->ldvlv_attrvalue->bv_len);
    }
    else {
      rc = ber_printf(
        ber,
        "t{ii}",
        0xa0U,
        (INT)vlv->ldvlv_offset,
        (INT)vlv->ldvlv_count
      );
    }
  }

  if (rc == 0 && vlv->ldvlv_context && vlv->ldvlv_context->bv_val) {
    rc = ber_printf(
      ber, "o", vlv->ldvlv_context->bv_val, vlv->ldvlv_context->bv_len
    );
  }

  if (rc == 0) {
    rc = ber_printf(ber, "}");
  }

  if (rc < 0) {
    ber_free(ber, 1);
    return (INT)set_last_error(LDAP_ENCODING_ERROR);
  }

  PBERVAL flat = nullptr;
  if (ber_flatten(ber, &flat) < 0) {
    ber_free(ber, 1);
    return (INT)set_last_error(LDAP_ENCODING_ERROR);
  }

  ber_free(ber, 1);

  LDAPCONTROL *made = heap_zalloc(sizeof(*made));
  if (!made) {
    ber_bvfree(flat);
    return (INT)set_last_error(LDAP_NO_MEMORY);
  }

  made->ldctl_oid = dup_oid_str(LDAP_VLV_REQ_OID, LDAP_VLV_REQ_OID_W, wide);
  if (!made->ldctl_oid) {
    ber_bvfree(flat);
    heap_free(made);
    return (INT)set_last_error(LDAP_NO_MEMORY);
  }

  made->ldctl_value.bv_len = flat->bv_len;
  made->ldctl_value.bv_val = flat->bv_val;
  made->ldctl_iscritical = critical;
  heap_free(flat);

  *control = made;
  return LDAP_SUCCESS;
}

INT ldap_create_vlv_controlA(
  LDAP *ld, LDAP_VLV_INFO *vlv, UCHAR critical, LDAPCONTROL **control
) {
  return create_vlv_control_common(ld, vlv, critical, control, FALSE);
}

INT ldap_create_vlv_controlW(
  LDAP *ld, LDAP_VLV_INFO *vlv, UCHAR critical, LDAPCONTROL **control
) {
  return create_vlv_control_common(ld, vlv, critical, control, TRUE);
}

static INT parse_vlv_control_common(
  LDAP *ld,
  LDAPCONTROL **controls,
  PULONG target_pos,
  PULONG list_count,
  PBERVAL *context,
  PINT err_code,
  BOOL wide
) {
  if (target_pos) {
    *target_pos = 0;
  }

  if (list_count) {
    *list_count = 0;
  }

  if (context) {
    *context = nullptr;
  }

  if (err_code) {
    *err_code = 0;
  }

  if (!handle_of(ld)) {
    return (INT)set_last_error(LDAP_PARAM_ERROR);
  }

  if (!controls) {
    return (INT)set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  LDAPCONTROL *found = nullptr;
  for (ULONG i = 0; controls[i]; i++) {
    if (oid_matches(
          controls[i]->ldctl_oid, LDAP_VLV_RESP_OID, LDAP_VLV_RESP_OID_W, wide
        )) {
      found = controls[i];
      break;
    }
  }

  if (!found) {
    return (INT)set_last_error(LDAP_CONTROL_NOT_FOUND);
  }

  BerElement *ber = ber_init(&found->ldctl_value);
  if (!ber) {
    return (INT)set_last_error(LDAP_NO_MEMORY);
  }

  INT tpos = 0;
  INT lcount = 0;
  INT vres = 0;
  if (ber_scanf(ber, "{iie", &tpos, &lcount, &vres) == LBER_ERROR) {
    ber_free(ber, 1);
    return (INT)set_last_error(LDAP_DECODING_ERROR);
  }

  PBERVAL ctx = nullptr;
  ULONG peek_len = 0;
  if (ber_peek_tag(ber, &peek_len) == LBER_OCTETSTRING) {
    if (ber_scanf(ber, "O", &ctx) == LBER_ERROR) {
      ber_free(ber, 1);
      return (INT)set_last_error(LDAP_DECODING_ERROR);
    }
  }

  if (ber_scanf(ber, "}") == LBER_ERROR) {
    ber_bvfree(ctx);
    ber_free(ber, 1);
    return (INT)set_last_error(LDAP_DECODING_ERROR);
  }

  ber_free(ber, 1);
  if (target_pos) {
    *target_pos = (ULONG)tpos;
  }

  if (list_count) {
    *list_count = (ULONG)lcount;
  }

  if (err_code) {
    *err_code = vres;
  }

  if (context) {
    *context = ctx;
  }
  else {
    ber_bvfree(ctx);
  }

  return LDAP_SUCCESS;
}

INT ldap_parse_vlv_controlA(
  LDAP *ld,
  LDAPCONTROL **controls,
  PULONG target_pos,
  PULONG list_count,
  PBERVAL *context,
  PINT err_code
) {
  return parse_vlv_control_common(
    ld, controls, target_pos, list_count, context, err_code, FALSE
  );
}

INT ldap_parse_vlv_controlW(
  LDAP *ld,
  LDAPCONTROL **controls,
  PULONG target_pos,
  PULONG list_count,
  PBERVAL *context,
  PINT err_code
) {
  return parse_vlv_control_common(
    ld, controls, target_pos, list_count, context, err_code, TRUE
  );
}

static BOOL is_filter_plain(BYTE c) {
  return (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9');
}

/*
 * Windows escapes every non-alphanumeric byte as \XX and measures
 * dest_length in bytes.
 */
ULONG ldap_escape_filter_elementA(
  PCHAR src, ULONG src_len, PCHAR dst, ULONG dst_len
) {
  static const char hex[] = "0123456789abcdef";
  ULONG needed = 1;

  if (src && src_len) {
    for (ULONG i = 0; i < src_len; i++) {
      ULONG step = is_filter_plain((BYTE)src[i]) ? 1 : 3;
      if (needed > 0xffffffffU - step) {
        return set_last_error(LDAP_PARAM_ERROR);
      }

      needed += step;
    }
  }

  if (!dst) {
    return needed;
  }

  if (!src || dst_len < needed) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  ULONG out = 0;
  for (ULONG i = 0; i < src_len; i++) {
    BYTE c = (BYTE)src[i];
    if (is_filter_plain(c)) {
      dst[out++] = (CHAR)c;
    }
    else {
      dst[out++] = '\\';
      dst[out++] = hex[c >> 4];
      dst[out++] = hex[c & 0x0f];
    }
  }

  dst[out] = 0;
  return LDAP_SUCCESS;
}

ULONG ldap_escape_filter_element(
  PCHAR src, ULONG src_len, PCHAR dst, ULONG dst_len
) {
  return ldap_escape_filter_elementA(src, src_len, dst, dst_len);
}

ULONG ldap_escape_filter_elementW(
  PCHAR src, ULONG src_len, PWCHAR dst, ULONG dst_len
) {
  ULONG narrow_bytes = ldap_escape_filter_elementA(src, src_len, nullptr, 0);
  if (narrow_bytes > 0x7fffffffU) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  ULONG wide_bytes = narrow_bytes * sizeof(WCHAR);
  if (!dst) {
    return wide_bytes;
  }

  if (!src || dst_len < wide_bytes) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  PCHAR temp = heap_alloc(narrow_bytes);
  if (!temp) {
    return set_last_error(LDAP_NO_MEMORY);
  }

  ULONG rc = ldap_escape_filter_elementA(src, src_len, temp, narrow_bytes);
  if (rc == LDAP_SUCCESS) {
    for (ULONG i = 0; i < narrow_bytes; i++) {
      dst[i] = (WCHAR)(BYTE)temp[i];
    }
  }

  heap_free(temp);
  return rc;
}

static LDAPSearch *search_init_page_common(
  LDAP *ld,
  const void *base_dn,
  ULONG scope,
  const void *filter,
  PVOID *attrs,
  ULONG attrs_only,
  LDAPCONTROL **server_controls,
  LDAPCONTROL **client_controls,
  ULONG page_time_limit,
  ULONG total_size_limit,
  LDAP_SORT_KEY **sort_keys,
  BOOL wide
) {
  if (!handle_of(ld)) {
    set_last_error(LDAP_PARAM_ERROR);
    return nullptr;
  }

  LDAPSearch *state = heap_zalloc(sizeof(*state));
  if (!state) {
    set_last_error(LDAP_NO_MEMORY);
    return nullptr;
  }

  state->Ld = ld;
  state->Wide = wide;
  state->Scope = scope;
  state->AttrsOnly = attrs_only;
  state->PageTimeLimit = page_time_limit;
  state->TotalSizeLimit = total_size_limit;

  if (base_dn) {
    state->BaseDn = dup_input_str(base_dn, wide);
    if (!state->BaseDn) {
      free_search_state(state);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  if (filter) {
    state->Filter = dup_input_str(filter, wide);
    if (!state->Filter) {
      free_search_state(state);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  if (attrs) {
    ULONG count = 0;
    while (attrs[count]) {
      count++;
    }

    state->Attrs = heap_zalloc((SIZE_T)(count + 1) * sizeof(PCHAR));
    if (!state->Attrs) {
      free_search_state(state);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }

    for (ULONG i = 0; i < count; i++) {
      state->Attrs[i] = dup_input_str(attrs[i], wide);
      if (!state->Attrs[i]) {
        free_search_state(state);
        set_last_error(LDAP_NO_MEMORY);
        return nullptr;
      }
    }
  }

  if (server_controls) {
    state->ServerControls = clone_controls(server_controls, wide, FALSE);
    if (!state->ServerControls) {
      free_search_state(state);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  if (client_controls) {
    state->ClientControls = clone_controls(client_controls, wide, FALSE);
    if (!state->ClientControls) {
      free_search_state(state);
      set_last_error(LDAP_NO_MEMORY);
      return nullptr;
    }
  }

  if (sort_keys) {
    ULONG rc = create_sort_control_common(
      ld, sort_keys, FALSE, &state->SortControl, wide
    );
    if (rc != LDAP_SUCCESS) {
      free_search_state(state);
      set_last_error(rc);
      return nullptr;
    }
  }

  AcquireSRWLockExclusive(&g_lock);
  state->Next = g_searches;
  g_searches = state;
  ReleaseSRWLockExclusive(&g_lock);
  return state;
}

LDAPSearch *ldap_search_init_pageW(
  LDAP *ld,
  const PWCHAR base_dn,
  ULONG scope,
  const PWCHAR filter,
  PWCHAR attrs[],
  ULONG attrs_only,
  LDAPCONTROL **server_controls,
  LDAPCONTROL **client_controls,
  ULONG page_time_limit,
  ULONG total_size_limit,
  LDAP_SORT_KEY **sort_keys
) {
  return search_init_page_common(
    ld,
    base_dn,
    scope,
    filter,
    (PVOID *)attrs,
    attrs_only,
    server_controls,
    client_controls,
    page_time_limit,
    total_size_limit,
    sort_keys,
    TRUE
  );
}

LDAPSearch *ldap_search_init_pageA(
  LDAP *ld,
  const PCHAR base_dn,
  ULONG scope,
  const PCHAR filter,
  PCHAR attrs[],
  ULONG attrs_only,
  LDAPCONTROL **server_controls,
  LDAPCONTROL **client_controls,
  ULONG page_time_limit,
  ULONG total_size_limit,
  LDAP_SORT_KEY **sort_keys
) {
  return search_init_page_common(
    ld,
    base_dn,
    scope,
    filter,
    (PVOID *)attrs,
    attrs_only,
    server_controls,
    client_controls,
    page_time_limit,
    total_size_limit,
    sort_keys,
    FALSE
  );
}

LDAPSearch *ldap_search_init_page(
  LDAP *ld,
  const PCHAR base_dn,
  ULONG scope,
  const PCHAR filter,
  PCHAR attrs[],
  ULONG attrs_only,
  LDAPCONTROL **server_controls,
  LDAPCONTROL **client_controls,
  ULONG page_time_limit,
  ULONG total_size_limit,
  LDAP_SORT_KEY **sort_keys
) {
  return ldap_search_init_pageA(
    ld,
    base_dn,
    scope,
    filter,
    attrs,
    attrs_only,
    server_controls,
    client_controls,
    page_time_limit,
    total_size_limit,
    sort_keys
  );
}

static LDAPCONTROL **build_page_controls(
  const LDAPSearch *state, LDAPCONTROL *page_ctrl
) {
  ULONG base_count = 0;
  if (state->ServerControls) {
    while (state->ServerControls[base_count]) {
      base_count++;
    }
  }

  ULONG extra = 1 + (state->SortControl ? 1 : 0);
  LDAPCONTROL **ctrls = heap_zalloc(
    (SIZE_T)(base_count + extra + 1) * sizeof(*ctrls)
  );
  if (!ctrls) {
    return nullptr;
  }

  ULONG idx = 0;
  ctrls[idx++] = page_ctrl;
  if (state->SortControl) {
    ctrls[idx++] = state->SortControl;
  }

  for (ULONG i = 0; i < base_count; i++) {
    ctrls[idx++] = state->ServerControls[i];
  }

  return ctrls;
}

ULONG ldap_get_next_page(
  LDAP *ld, LDAPSearch *search_handle, ULONG page_size, PULONG message_number
) {
  if (message_number) {
    *message_number = (ULONG)-1;
  }

  LDAPSearch *state = search_of(search_handle);
  if (!handle_of(ld) || !state || state->Ld != ld || !message_number) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (state->Complete) {
    return set_last_error(LDAP_NO_RESULTS_RETURNED);
  }

  LDAPCONTROL *page_ctrl = nullptr;
  ULONG rc = create_page_control_common(
    ld, page_size, state->Cookie, TRUE, &page_ctrl, FALSE
  );
  if (rc != LDAP_SUCCESS) {
    return rc;
  }

  LDAPCONTROL **ctrls = build_page_controls(state, page_ctrl);
  if (!ctrls) {
    free_control(page_ctrl);
    return set_last_error(LDAP_NO_MEMORY);
  }

  rc = ldap_search_extA(
    ld,
    (ARG)state->BaseDn,
    (ARG)state->Scope,
    (ARG)state->Filter,
    (ARG)state->Attrs,
    (ARG)state->AttrsOnly,
    (ARG)ctrls,
    (ARG)state->ClientControls,
    (ARG)state->PageTimeLimit,
    (ARG)state->TotalSizeLimit,
    message_number
  );
  heap_free(ctrls);
  free_control(page_ctrl);
  return rc;
}

ULONG ldap_get_next_page_s(
  LDAP *ld,
  LDAPSearch *search_handle,
  PVOID timeout,
  ULONG page_size,
  PULONG total_count,
  LDAPMessage **results
) {
  if (total_count) {
    *total_count = 0;
  }

  if (results) {
    *results = nullptr;
  }

  LDAPSearch *state = search_of(search_handle);
  if (!handle_of(ld) || !state || state->Ld != ld || !results) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  if (state->Complete) {
    return set_last_error(LDAP_NO_RESULTS_RETURNED);
  }

  LDAPCONTROL *page_ctrl = nullptr;
  ULONG rc = create_page_control_common(
    ld, page_size, state->Cookie, TRUE, &page_ctrl, FALSE
  );
  if (rc != LDAP_SUCCESS) {
    return rc;
  }

  LDAPCONTROL **ctrls = build_page_controls(state, page_ctrl);
  if (!ctrls) {
    free_control(page_ctrl);
    return set_last_error(LDAP_NO_MEMORY);
  }

  rc = ldap_search_ext_sA(
    ld,
    (ARG)state->BaseDn,
    (ARG)state->Scope,
    (ARG)state->Filter,
    (ARG)state->Attrs,
    (ARG)state->AttrsOnly,
    (ARG)ctrls,
    (ARG)state->ClientControls,
    (ARG)timeout,
    (ARG)state->TotalSizeLimit,
    results
  );
  heap_free(ctrls);
  free_control(page_ctrl);
  return rc;
}

ULONG ldap_get_paged_count(
  LDAP *ld, LDAPSearch *search_block, PULONG total_count, LDAPMessage *results
) {
  if (total_count) {
    *total_count = 0;
  }

  LDAPSearch *state = search_of(search_block);
  if (!handle_of(ld) || !state || state->Ld != ld || !results) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  ULONG res_code = 0;
  LDAPCONTROL **controls = nullptr;
  ULONG rc = ldap_parse_resultA(
    ld, results, &res_code, nullptr, nullptr, nullptr, &controls, FALSE
  );
  if (rc != LDAP_SUCCESS) {
    return rc;
  }

  ULONG count = 0;
  PBERVAL new_cookie = nullptr;
  rc = ldap_parse_page_controlA(ld, controls, &count, &new_cookie);
  free_controls_array(controls);
  if (rc != LDAP_SUCCESS) {
    return rc;
  }

  ber_bvfree(state->Cookie);
  state->Cookie = new_cookie;
  state->TotalCount = count;
  if (!new_cookie || new_cookie->bv_len == 0) {
    state->Complete = TRUE;
  }

  if (total_count) {
    *total_count = count;
  }

  return LDAP_SUCCESS;
}

ULONG ldap_search_abandon_page(LDAP *ld, LDAPSearch *search_block) {
  if (!handle_of(ld) || !search_block) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  LDAPSearch *removed = nullptr;
  AcquireSRWLockExclusive(&g_lock);
  for (LDAPSearch **at = &g_searches; *at; at = &(*at)->Next) {
    if (*at == search_block && (*at)->Ld == ld) {
      removed = *at;
      *at = removed->Next;
      break;
    }
  }

  ReleaseSRWLockExclusive(&g_lock);
  if (!removed) {
    return set_last_error(LDAP_PARAM_ERROR);
  }

  free_search_state(removed);
  return LDAP_SUCCESS;
}

ULONG ldap_control_freeA(LDAPCONTROL *control) {
  return free_control(control);
}

ULONG ldap_control_freeW(LDAPCONTROL *control) {
  return free_control(control);
}

ULONG ldap_control_free(LDAPCONTROL *control) {
  return free_control(control);
}

ULONG ldap_controls_freeA(LDAPCONTROL **controls) {
  free_controls_array(controls);
  return LDAP_SUCCESS;
}

ULONG ldap_controls_freeW(LDAPCONTROL **controls) {
  free_controls_array(controls);
  return LDAP_SUCCESS;
}

ULONG ldap_controls_free(LDAPCONTROL **controls) {
  free_controls_array(controls);
  return LDAP_SUCCESS;
}

ULONG LdapUTF8ToUnicode(
  LPCSTR utf8, int utf8_length, LPWSTR unicode, int unicode_length
) {
  return MultiByteToWideChar(
    CP_UTF8, 0, utf8, utf8_length, unicode, unicode_length
  );
}

ULONG LdapUnicodeToUTF8(
  LPCWSTR unicode, int unicode_length, LPSTR utf8, int utf8_length
) {
  return WideCharToMultiByte(
    CP_UTF8, 0, unicode, unicode_length, utf8, utf8_length, nullptr, nullptr
  );
}
