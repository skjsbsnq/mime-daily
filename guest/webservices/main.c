int _fltused = 0x9875;
#include <mime/win32/winbase.h>
#include <rtl.h>

#define WS_EXPORT DECLSPEC_EXPORT

#define WS_S_ASYNC                         ((HRESULT)0x003D0000)
#define WS_S_END                           ((HRESULT)0x003D0001)
#define WS_E_INVALID_FORMAT                ((HRESULT)0x803D0000)
#define WS_E_OBJECT_FAULTED                ((HRESULT)0x803D0001)
#define WS_E_NUMERIC_OVERFLOW              ((HRESULT)0x803D0002)
#define WS_E_INVALID_OPERATION             ((HRESULT)0x803D0003)
#define WS_E_OPERATION_ABORTED             ((HRESULT)0x803D0004)
#define WS_E_ENDPOINT_ACCESS_DENIED        ((HRESULT)0x803D0005)
#define WS_E_OPERATION_TIMED_OUT           ((HRESULT)0x803D0006)
#define WS_E_OPERATION_ABANDONED           ((HRESULT)0x803D0007)
#define WS_E_QUOTA_EXCEEDED                ((HRESULT)0x803D0008)
#define WS_E_NO_TRANSLATION_AVAILABLE      ((HRESULT)0x803D0009)
#define WS_E_SECURITY_VERIFICATION_FAILURE ((HRESULT)0x803D000A)
#define WS_E_ADDRESS_IN_USE                ((HRESULT)0x803D000B)
#define WS_E_ADDRESS_NOT_AVAILABLE         ((HRESULT)0x803D000C)
#define WS_E_ENDPOINT_NOT_FOUND            ((HRESULT)0x803D000D)
#define WS_E_ENDPOINT_NOT_AVAILABLE        ((HRESULT)0x803D000E)
#define WS_E_ENDPOINT_FAILURE              ((HRESULT)0x803D000F)
#define WS_E_ENDPOINT_UNREACHABLE          ((HRESULT)0x803D0010)
#define WS_E_ENDPOINT_ACTION_NOT_SUPPORTED ((HRESULT)0x803D0011)
#define WS_E_ENDPOINT_TOO_BUSY             ((HRESULT)0x803D0012)
#define WS_E_ENDPOINT_FAULT_RECEIVED       ((HRESULT)0x803D0013)
#define WS_E_ENDPOINT_DISCONNECTED         ((HRESULT)0x803D0014)
#define WS_E_PROXY_FAILURE                 ((HRESULT)0x803D0015)
#define WS_E_PROXY_ACCESS_DENIED           ((HRESULT)0x803D0016)
#define WS_E_NOT_SUPPORTED                 ((HRESULT)0x803D0017)
#define WS_E_INVALID_ENDPOINT_URL          ((HRESULT)0x803D0020)
#define WS_E_OTHER                         ((HRESULT)0x803D0021)
#define WS_E_SECURITY_TOKEN_EXPIRED        ((HRESULT)0x803D0022)
#define WS_E_SECURITY_SYSTEM_FAILURE       ((HRESULT)0x803D0023)

#define ERROR_MAGIC  0x52455357u
#define HEAP_MAGIC   0x50485357u
#define XMLBUF_MAGIC 0x42585357u
#define READER_MAGIC 0x44525357u
#define WRITER_MAGIC 0x52575357u
#define MSG_MAGIC    0x474D5357u
#define CHAN_MAGIC   0x48435357u
#define LIST_MAGIC   0x534C5357u
#define PROXY_MAGIC  0x58505357u
#define HOST_MAGIC   0x54485357u
#define OPCTX_MAGIC  0x434F5357u
#define META_MAGIC   0x544D5357u
#define POLICY_MAGIC 0x4C505357u
#define TOKEN_MAGIC  0x4B545357u
#define SECCTX_MAGIC 0x43535357u

#define WS_MAX_ERROR_STRINGS 64
#define WS_MAX_DEPTH_DEFAULT 32
#define WS_MAX_ATTRS_DEFAULT 128
#define WS_MAX_NS_STACK      64
#define WS_MAX_HEADERS       64
#define WS_MAX_PROPS         64
#define WS_EPOCH_OFFSET_1601 504911232000000000ULL

typedef struct _WS_STRING {
  ULONG length;
  WCHAR *chars;
} WS_STRING;

typedef struct _WS_BYTES {
  ULONG length;
  BYTE *bytes;
} WS_BYTES;

typedef struct _WS_BUFFERS {
  ULONG bufferCount;
  WS_BYTES *buffers;
} WS_BUFFERS;

typedef struct _WS_XML_DICTIONARY WS_XML_DICTIONARY;
typedef struct _WS_XML_STRING WS_XML_STRING;

struct _WS_XML_DICTIONARY {
  GUID guid;
  WS_XML_STRING *strings;
  ULONG stringCount;
  BOOL isConst;
};

struct _WS_XML_STRING {
  ULONG length;
  BYTE *bytes;
  WS_XML_DICTIONARY *dictionary;
  ULONG id;
};

typedef struct _WS_UNIQUE_ID {
  WS_STRING uri;
  GUID guid;
} WS_UNIQUE_ID;

typedef struct _WS_DATETIME {
  UINT64 ticks;
  DWORD format;
} WS_DATETIME;

typedef struct _WS_TIMESPAN {
  INT64 ticks;
} WS_TIMESPAN;

typedef struct _WS_DURATION {
  BOOL negative;
  ULONG years;
  ULONG months;
  ULONG days;
  ULONG hours;
  ULONG minutes;
  ULONG seconds;
  ULONG milliseconds;
  ULONG ticks;
} WS_DURATION;

typedef struct _WS_DECIMAL_LOCAL {
  USHORT wReserved;
  BYTE scale;
  BYTE sign;
  ULONG Hi32;
  UINT64 Lo64;
} WS_DECIMAL_LOCAL;

typedef struct _WS_PROP_ENTRY {
  DWORD id;
  void *value;
  ULONG valueSize;
} WS_PROP_ENTRY;

typedef struct _WS_PROP_ARRAY {
  WS_PROP_ENTRY *properties;
  ULONG propertyCount;
} WS_PROP_ARRAY;

typedef struct _WS_XML_QNAME {
  WS_XML_STRING localName;
  WS_XML_STRING ns;
} WS_XML_QNAME;

typedef struct _WS_XML_TEXT {
  DWORD textType;
} WS_XML_TEXT;

typedef struct _WS_XML_UTF8_TEXT {
  WS_XML_TEXT text;
  WS_XML_STRING value;
} WS_XML_UTF8_TEXT;

typedef struct _WS_XML_UTF16_TEXT {
  WS_XML_TEXT text;
  BYTE *bytes;
  ULONG byteCount;
} WS_XML_UTF16_TEXT;

typedef struct _WS_XML_BASE64_TEXT {
  WS_XML_TEXT text;
  BYTE *bytes;
  ULONG length;
} WS_XML_BASE64_TEXT;

typedef struct _WS_XML_BOOL_TEXT {
  WS_XML_TEXT text;
  BOOL value;
} WS_XML_BOOL_TEXT;

typedef struct _WS_XML_INT32_TEXT {
  WS_XML_TEXT text;
  INT32 value;
} WS_XML_INT32_TEXT;

typedef struct _WS_XML_INT64_TEXT {
  WS_XML_TEXT text;
  INT64 value;
} WS_XML_INT64_TEXT;

typedef struct _WS_XML_UINT64_TEXT {
  WS_XML_TEXT text;
  UINT64 value;
} WS_XML_UINT64_TEXT;

typedef struct _WS_XML_FLOAT_TEXT {
  WS_XML_TEXT text;
  float value;
} WS_XML_FLOAT_TEXT;

typedef struct _WS_XML_DOUBLE_TEXT {
  WS_XML_TEXT text;
  double value;
} WS_XML_DOUBLE_TEXT;

typedef struct _WS_XML_DECIMAL_TEXT {
  WS_XML_TEXT text;
  WS_DECIMAL_LOCAL value;
} WS_XML_DECIMAL_TEXT;

typedef struct _WS_XML_GUID_TEXT {
  WS_XML_TEXT text;
  GUID value;
} WS_XML_GUID_TEXT;

typedef struct _WS_XML_UNIQUE_ID_TEXT {
  WS_XML_TEXT text;
  GUID value;
} WS_XML_UNIQUE_ID_TEXT;

typedef struct _WS_XML_DATETIME_TEXT {
  WS_XML_TEXT text;
  WS_DATETIME value;
} WS_XML_DATETIME_TEXT;

typedef struct _WS_XML_TIMESPAN_TEXT {
  WS_XML_TEXT text;
  WS_TIMESPAN value;
} WS_XML_TIMESPAN_TEXT;

typedef struct _WS_XML_QNAME_TEXT {
  WS_XML_TEXT text;
  WS_XML_STRING *prefix;
  WS_XML_STRING *localName;
  WS_XML_STRING *ns;
} WS_XML_QNAME_TEXT;

typedef struct _WS_XML_LIST_TEXT {
  WS_XML_TEXT text;
  ULONG itemCount;
  WS_XML_TEXT **items;
} WS_XML_LIST_TEXT;

typedef struct _WS_XML_NODE {
  DWORD nodeType;
} WS_XML_NODE;

typedef struct _WS_XML_ATTRIBUTE {
  BYTE singleQuote;
  BYTE isXmlNs;
  WS_XML_STRING *prefix;
  WS_XML_STRING *localName;
  WS_XML_STRING *ns;
  WS_XML_TEXT *value;
} WS_XML_ATTRIBUTE;

typedef struct _WS_XML_ELEMENT_NODE {
  WS_XML_NODE node;
  WS_XML_STRING *prefix;
  WS_XML_STRING *localName;
  WS_XML_STRING *ns;
  ULONG attributeCount;
  WS_XML_ATTRIBUTE **attributes;
  BOOL isEmpty;
} WS_XML_ELEMENT_NODE;

typedef struct _WS_XML_TEXT_NODE {
  WS_XML_NODE node;
  WS_XML_TEXT *text;
} WS_XML_TEXT_NODE;

typedef struct _WS_XML_COMMENT_NODE {
  WS_XML_NODE node;
  WS_XML_STRING value;
} WS_XML_COMMENT_NODE;

typedef struct _WS_XML_NODE_POSITION {
  void *buffer;
  void *node;
} WS_XML_NODE_POSITION;

typedef struct _WS_ASYNC_CONTEXT {
  void (CALLBACK *callback)(HRESULT, DWORD, void *);
  void *callbackState;
} WS_ASYNC_CONTEXT;

typedef struct _WS_ASYNC_STATE WS_ASYNC_STATE;
typedef struct _WS_ASYNC_OPERATION WS_ASYNC_OPERATION;
typedef HRESULT (CALLBACK *WS_ASYNC_FUNCTION)(
  HRESULT, DWORD, void *, WS_ASYNC_OPERATION *, const WS_ASYNC_CONTEXT *, void *
);

struct _WS_ASYNC_OPERATION {
  WS_ASYNC_FUNCTION function;
};

typedef struct _WS_ASYNC_STATE_INTERNAL {
  void *function;
} WS_ASYNC_STATE_INTERNAL;

struct _WS_ASYNC_STATE {
  void *internal0;
  void *internal1;
  void *internal2;
  void *internal3;
  void *internal4;
};

typedef HRESULT (CALLBACK *WS_READ_CALLBACK)(
  void *, void *, ULONG, ULONG *, const WS_ASYNC_CONTEXT *, void *
);

typedef HRESULT (CALLBACK *WS_WRITE_CALLBACK)(
  void *, const WS_BYTES *, ULONG, const WS_ASYNC_CONTEXT *, void *
);

typedef HRESULT (CALLBACK *WS_PULL_BYTES_CALLBACK)(
  void *, void *, ULONG, ULONG *, const WS_ASYNC_CONTEXT *, void *
);

typedef HRESULT (CALLBACK *WS_PUSH_BYTES_CALLBACK)(
  void *, WS_WRITE_CALLBACK, void *, const WS_ASYNC_CONTEXT *, void *
);

typedef struct _WS_XML_READER_ENCODING {
  DWORD encodingType;
} WS_XML_READER_ENCODING;

typedef struct _WS_XML_READER_TEXT_ENCODING {
  WS_XML_READER_ENCODING encoding;
  DWORD charSet;
} WS_XML_READER_TEXT_ENCODING;

typedef struct _WS_XML_READER_INPUT {
  DWORD inputType;
} WS_XML_READER_INPUT;

typedef struct _WS_XML_READER_BUFFER_INPUT {
  WS_XML_READER_INPUT input;
  void *encodedData;
  ULONG encodedDataSize;
} WS_XML_READER_BUFFER_INPUT;

typedef struct _WS_XML_READER_STREAM_INPUT {
  WS_XML_READER_INPUT input;
  WS_READ_CALLBACK readCallback;
  void *readCallbackState;
} WS_XML_READER_STREAM_INPUT;

typedef struct _WS_XML_WRITER_ENCODING {
  DWORD encodingType;
} WS_XML_WRITER_ENCODING;

typedef struct _WS_XML_WRITER_TEXT_ENCODING {
  WS_XML_WRITER_ENCODING encoding;
  DWORD charSet;
} WS_XML_WRITER_TEXT_ENCODING;

typedef struct _WS_XML_WRITER_OUTPUT {
  DWORD outputType;
} WS_XML_WRITER_OUTPUT;

typedef struct _WS_XML_WRITER_STREAM_OUTPUT {
  WS_XML_WRITER_OUTPUT output;
  WS_WRITE_CALLBACK writeCallback;
  void *writeCallbackState;
} WS_XML_WRITER_STREAM_OUTPUT;

typedef struct _WS_ELEMENT_DESCRIPTION {
  WS_XML_STRING *elementLocalName;
  WS_XML_STRING *elementNs;
  DWORD type;
  void *typeDescription;
} WS_ELEMENT_DESCRIPTION;

typedef struct _WS_ATTRIBUTE_DESCRIPTION {
  WS_XML_STRING *attributeLocalName;
  WS_XML_STRING *attributeNs;
  DWORD type;
  void *typeDescription;
} WS_ATTRIBUTE_DESCRIPTION;

typedef struct _WS_ENUM_VALUE {
  int value;
  WS_XML_STRING *name;
} WS_ENUM_VALUE;

typedef struct _WS_ENUM_DESCRIPTION {
  WS_ENUM_VALUE *values;
  ULONG valueCount;
  ULONG maxByteCount;
  ULONG *nameIndices;
} WS_ENUM_DESCRIPTION;

typedef struct _WS_DEFAULT_VALUE {
  void *value;
  ULONG valueSize;
} WS_DEFAULT_VALUE;

typedef struct _WS_ITEM_RANGE {
  ULONG minItemCount;
  ULONG maxItemCount;
} WS_ITEM_RANGE;

typedef struct _WS_FIELD_DESCRIPTION {
  DWORD mapping;
  WS_XML_STRING *localName;
  WS_XML_STRING *ns;
  DWORD type;
  void *typeDescription;
  ULONG offset;
  ULONG options;
  WS_DEFAULT_VALUE *defaultValue;
  ULONG countOffset;
  WS_XML_STRING *itemLocalName;
  WS_XML_STRING *itemNs;
  WS_ITEM_RANGE *itemRange;
} WS_FIELD_DESCRIPTION;

typedef struct _WS_STRUCT_DESCRIPTION {
  ULONG size;
  ULONG alignment;
  WS_FIELD_DESCRIPTION **fields;
  ULONG fieldCount;
  WS_XML_STRING *typeLocalName;
  WS_XML_STRING *typeNs;
  struct _WS_STRUCT_DESCRIPTION *parentType;
  struct _WS_STRUCT_DESCRIPTION **subTypes;
  ULONG subTypeCount;
  ULONG structOptions;
} WS_STRUCT_DESCRIPTION;

typedef struct _WS_UNION_FIELD_DESCRIPTION {
  int value;
  WS_FIELD_DESCRIPTION field;
} WS_UNION_FIELD_DESCRIPTION;

typedef struct _WS_UNION_DESCRIPTION {
  ULONG size;
  ULONG alignment;
  WS_UNION_FIELD_DESCRIPTION **fields;
  ULONG fieldCount;
  ULONG enumOffset;
  int noneEnumValue;
  ULONG *valueIndices;
} WS_UNION_DESCRIPTION;

typedef struct _WS_ENDPOINT_ADDRESS {
  WS_STRING url;
  void *headers;
  void *extensions;
  void *identity;
} WS_ENDPOINT_ADDRESS;

typedef struct _WS_FAULT_CODE {
  WS_XML_QNAME value;
  struct _WS_FAULT_CODE *subCode;
} WS_FAULT_CODE;

typedef struct _WS_FAULT_REASON {
  WS_STRING text;
  WS_STRING lang;
} WS_FAULT_REASON;

typedef struct _WS_FAULT {
  WS_FAULT_CODE *code;
  WS_FAULT_REASON *reasons;
  ULONG reasonCount;
  WS_STRING actor;
  WS_STRING node;
  void *detail;
} WS_FAULT;

typedef struct _WS_FAULT_DETAIL_DESCRIPTION {
  WS_XML_STRING *action;
  WS_ELEMENT_DESCRIPTION *detailElementDescription;
} WS_FAULT_DETAIL_DESCRIPTION;

typedef struct _WS_URL {
  DWORD scheme;
} WS_URL;

typedef struct _WS_GENERIC_URL {
  WS_URL url;
  WS_STRING host;
  USHORT port;
  WS_STRING portAsString;
  WS_STRING path;
  WS_STRING query;
  WS_STRING fragment;
} WS_GENERIC_URL;

typedef struct _WS_MESSAGE_DESCRIPTION {
  WS_XML_STRING *action;
  WS_ELEMENT_DESCRIPTION *bodyElementDescription;
} WS_MESSAGE_DESCRIPTION;

typedef struct _WS_CUSTOM_CHANNEL_CALLBACKS {
  HRESULT (CALLBACK *createChannelCallback)(
    DWORD, const void *, ULONG, void **, void *
  );
  void (CALLBACK *freeChannelCallback)(void *);
  HRESULT (CALLBACK *resetChannelCallback)(void *, void *);
  HRESULT (CALLBACK *openChannelCallback)(
    void *, const WS_ENDPOINT_ADDRESS *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *closeChannelCallback)(
    void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *abortChannelCallback)(void *, void *);
  HRESULT (CALLBACK *getChannelPropertyCallback)(
    void *, DWORD, void *, ULONG, void *
  );
  HRESULT (CALLBACK *setChannelPropertyCallback)(
    void *, DWORD, const void *, ULONG, void *
  );
  HRESULT (CALLBACK *writeMessageStartCallback)(
    void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *writeMessageEndCallback)(
    void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *readMessageStartCallback)(
    void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *readMessageEndCallback)(
    void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *abandonMessageCallback)(void *, void *, void *);
  HRESULT (CALLBACK *shutdownSessionChannelCallback)(
    void *, const WS_ASYNC_CONTEXT *, void *
  );
} WS_CUSTOM_CHANNEL_CALLBACKS;

typedef struct _WS_CUSTOM_LISTENER_CALLBACKS {
  HRESULT (CALLBACK *createListenerCallback)(
    DWORD, const void *, ULONG, void **, void *
  );
  void (CALLBACK *freeListenerCallback)(void *);
  HRESULT (CALLBACK *resetListenerCallback)(void *, void *);
  HRESULT (CALLBACK *openListenerCallback)(
    void *, const WS_STRING *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *closeListenerCallback)(
    void *, const WS_ASYNC_CONTEXT *, void *
  );
  HRESULT (CALLBACK *abortListenerCallback)(void *, void *);
  HRESULT (CALLBACK *getListenerPropertyCallback)(
    void *, DWORD, void *, ULONG, void *
  );
  HRESULT (CALLBACK *setListenerPropertyCallback)(
    void *, DWORD, const void *, ULONG, void *
  );
  HRESULT (CALLBACK *createChannelForListenerCallback)(
    void *, const void *, ULONG, void **, void *
  );
  HRESULT (CALLBACK *acceptChannelCallback)(
    void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
} WS_CUSTOM_LISTENER_CALLBACKS;

typedef struct _WS_METADATA_ENDPOINT {
  WS_ENDPOINT_ADDRESS endpointAddress;
  void *endpointPolicy;
  WS_XML_STRING *portName;
  WS_XML_STRING *serviceName;
  WS_XML_STRING *serviceNs;
  WS_XML_STRING *bindingName;
  WS_XML_STRING *bindingNs;
  WS_XML_STRING *portTypeName;
  WS_XML_STRING *portTypeNs;
} WS_METADATA_ENDPOINT;

typedef struct _WS_METADATA_ENDPOINTS {
  WS_METADATA_ENDPOINT *endpoints;
  ULONG endpointCount;
} WS_METADATA_ENDPOINTS;

typedef struct _WS_SERVICE_ENDPOINT {
  WS_ENDPOINT_ADDRESS address;
  DWORD channelBinding;
  DWORD channelType;
  const void *securityDescription;
  const void *contract;
  void *authorizationCallback;
  const WS_PROP_ENTRY *properties;
  ULONG propertyCount;
} WS_SERVICE_ENDPOINT;

enum {
  WS_XML_NODE_TYPE_ELEMENT = 1,
  WS_XML_NODE_TYPE_TEXT = 2,
  WS_XML_NODE_TYPE_END_ELEMENT = 3,
  WS_XML_NODE_TYPE_COMMENT = 4,
  WS_XML_NODE_TYPE_CDATA = 6,
  WS_XML_NODE_TYPE_END_CDATA = 7,
  WS_XML_NODE_TYPE_EOF = 8,
  WS_XML_NODE_TYPE_BOF = 9
};

enum {
  WS_MOVE_TO_ROOT_ELEMENT = 0,
  WS_MOVE_TO_NEXT_ELEMENT = 1,
  WS_MOVE_TO_PREVIOUS_ELEMENT = 2,
  WS_MOVE_TO_CHILD_ELEMENT = 3,
  WS_MOVE_TO_END_ELEMENT = 4,
  WS_MOVE_TO_PARENT_ELEMENT = 5,
  WS_MOVE_TO_NEXT_NODE = 6,
  WS_MOVE_TO_PREVIOUS_NODE = 7,
  WS_MOVE_TO_FIRST_NODE = 8,
  WS_MOVE_TO_BOF = 9,
  WS_MOVE_TO_EOF = 10,
  WS_MOVE_TO_CHILD_NODE = 11
};

enum {
  WS_XML_TEXT_TYPE_UTF8 = 1,
  WS_XML_TEXT_TYPE_UTF16 = 2,
  WS_XML_TEXT_TYPE_BASE64 = 3,
  WS_XML_TEXT_TYPE_BOOL = 4,
  WS_XML_TEXT_TYPE_INT32 = 5,
  WS_XML_TEXT_TYPE_INT64 = 6,
  WS_XML_TEXT_TYPE_UINT64 = 7,
  WS_XML_TEXT_TYPE_FLOAT = 8,
  WS_XML_TEXT_TYPE_DOUBLE = 9,
  WS_XML_TEXT_TYPE_DECIMAL = 10,
  WS_XML_TEXT_TYPE_GUID = 11,
  WS_XML_TEXT_TYPE_UNIQUE_ID = 12,
  WS_XML_TEXT_TYPE_DATETIME = 13,
  WS_XML_TEXT_TYPE_TIMESPAN = 14,
  WS_XML_TEXT_TYPE_QNAME = 15,
  WS_XML_TEXT_TYPE_LIST = 16
};

enum {
  WS_CHARSET_AUTO = 0,
  WS_CHARSET_UTF8 = 1,
  WS_CHARSET_UTF16LE = 2,
  WS_CHARSET_UTF16BE = 3
};

enum {
  WS_READ_REQUIRED_VALUE = 1,
  WS_READ_REQUIRED_POINTER = 2,
  WS_READ_OPTIONAL_POINTER = 3,
  WS_READ_NILLABLE_POINTER = 4,
  WS_READ_NILLABLE_VALUE = 5
};

enum {
  WS_WRITE_REQUIRED_VALUE = 1,
  WS_WRITE_REQUIRED_POINTER = 2,
  WS_WRITE_NILLABLE_VALUE = 3,
  WS_WRITE_NILLABLE_POINTER = 4
};

enum {
  WS_URL_FLAGS_ALLOW_HOST_WILDCARDS = 1,
  WS_URL_FLAGS_NO_PATH_COLLAPSE = 2,
  WS_URL_FLAGS_ZERO_TERMINATE = 4
};

enum {
  WS_MUST_UNDERSTAND_HEADER_ATTRIBUTE = 1,
  WS_RELAY_HEADER_ATTRIBUTE = 2
};

enum {
  WS_MESSAGE_STATE_EMPTY = 1,
  WS_MESSAGE_STATE_INITIALIZED = 2,
  WS_MESSAGE_STATE_READING = 3,
  WS_MESSAGE_STATE_WRITING = 4,
  WS_MESSAGE_STATE_DONE = 5
};

enum {
  WS_CHANNEL_STATE_CREATED = 0,
  WS_CHANNEL_STATE_OPENING = 1,
  WS_CHANNEL_STATE_ACCEPTING = 2,
  WS_CHANNEL_STATE_OPEN = 3,
  WS_CHANNEL_STATE_FAULTED = 4,
  WS_CHANNEL_STATE_CLOSING = 5,
  WS_CHANNEL_STATE_CLOSED = 6
};

enum {
  WS_LISTENER_STATE_CREATED = 0,
  WS_LISTENER_STATE_OPENING = 1,
  WS_LISTENER_STATE_OPEN = 2,
  WS_LISTENER_STATE_FAULTED = 3,
  WS_LISTENER_STATE_CLOSING = 4,
  WS_LISTENER_STATE_CLOSED = 5
};

enum {
  WS_SERVICE_PROXY_STATE_CREATED = 0,
  WS_SERVICE_PROXY_STATE_OPENING = 1,
  WS_SERVICE_PROXY_STATE_OPEN = 2,
  WS_SERVICE_PROXY_STATE_CLOSING = 3,
  WS_SERVICE_PROXY_STATE_CLOSED = 4,
  WS_SERVICE_PROXY_STATE_FAULTED = 5
};

enum {
  WS_SERVICE_HOST_STATE_CREATED = 0,
  WS_SERVICE_HOST_STATE_OPENING = 1,
  WS_SERVICE_HOST_STATE_OPEN = 2,
  WS_SERVICE_HOST_STATE_CLOSING = 3,
  WS_SERVICE_HOST_STATE_CLOSED = 4,
  WS_SERVICE_HOST_STATE_FAULTED = 5
};

enum {
  WS_METADATA_STATE_CREATED = 1,
  WS_METADATA_STATE_RESOLVED = 2,
  WS_METADATA_STATE_FAULTED = 3
};

enum {
  WS_POLICY_STATE_CREATED = 1,
  WS_POLICY_STATE_FAULTED = 2
};

typedef struct WS_HEAP_CHUNK {
  struct WS_HEAP_CHUNK *Next;
  SIZE_T Capacity;
  SIZE_T Used;
  BYTE Data[];
} WS_HEAP_CHUNK;

typedef struct WS_HEAP_OBJECT {
  DWORD Magic;
  SIZE_T Maximum;
  SIZE_T Trim;
  SIZE_T Requested;
  SIZE_T Actual;
  WS_HEAP_CHUNK *Chunks;
} WS_HEAP_OBJECT;

typedef struct WS_DYN_BUF {
  BYTE *Data;
  ULONG Len;
  ULONG Cap;
} WS_DYN_BUF;

typedef struct WS_DOM_NODE {
  union {
    WS_XML_NODE Base;
    WS_XML_ELEMENT_NODE Elem;
    WS_XML_TEXT_NODE Text;
    WS_XML_COMMENT_NODE Comment;
  } Pub;
  struct WS_DOM_NODE *Prev;
  struct WS_DOM_NODE *Next;
  struct WS_DOM_NODE *Parent;
  struct WS_DOM_NODE *EndNode;
  ULONG Depth;
  ULONG Row;
  ULONG Col;
} WS_DOM_NODE;

typedef struct WS_XML_BUFFER_OBJECT {
  DWORD Magic;
  WS_HEAP_OBJECT *Heap;
  WS_DOM_NODE *Bof;
  WS_DOM_NODE *Eof;
} WS_XML_BUFFER_OBJECT;

typedef struct WS_ERROR_OBJECT {
  DWORD Magic;
  ULONG StringCount;
  WCHAR *Strings[WS_MAX_ERROR_STRINGS];
  HRESULT OriginalError;
  USHORT LangId;
  WS_HEAP_OBJECT *FaultHeap;
  BOOL HasFault;
  WS_FAULT Fault;
  WS_XML_STRING FaultAction;
  WS_XML_BUFFER_OBJECT *FaultHeader;
  WS_XML_BUFFER_OBJECT *FaultDetail;
} WS_ERROR_OBJECT;

typedef struct WS_NS_ENTRY {
  WS_XML_STRING Prefix;
  WS_XML_STRING Ns;
  ULONG Depth;
} WS_NS_ENTRY;

typedef struct WS_XML_READER_OBJECT {
  DWORD Magic;
  ULONG MaxDepth;
  ULONG MaxAttributes;
  ULONG MaxNamespaces;
  BOOL AllowFragment;
  BOOL ReadDeclaration;
  BOOL AllowInvalidCharRefs;
  DWORD CharSet;
  ULONG Utf8TrimSize;
  ULONG StreamBufSize;
  WS_HEAP_OBJECT *OwnHeap;
  WS_XML_BUFFER_OBJECT *Buf;
  WS_DOM_NODE *Cur;
  BOOL InAttribute;
  ULONG AttrIndex;
  ULONG CharOffset;
  BOOL HasInput;
  BOOL OwnsBuf;
  WS_READ_CALLBACK StreamCb;
  void *StreamState;
  WS_DYN_BUF RawStream;
  BOOL StreamEof;
  BOOL CanonActive;
  WS_WRITE_CALLBACK CanonCb;
  void *CanonState;
  WS_DOM_NODE EmptyBof;
} WS_XML_READER_OBJECT;

typedef struct WS_XML_WRITER_OBJECT {
  DWORD Magic;
  ULONG MaxDepth;
  ULONG MaxAttributes;
  ULONG MaxNamespaces;
  BOOL AllowFragment;
  BOOL WriteDeclaration;
  BOOL Indent;
  BOOL CompressEmpty;
  BOOL EmitUncompressed;
  BOOL AllowInvalidCharRefs;
  DWORD CharSet;
  ULONG TrimSize;
  ULONG MaxBufSize;
  BOOL HasOutput;
  BOOL IsBufferOutput;
  BOOL IsStreamOutput;
  WS_WRITE_CALLBACK StreamCb;
  void *StreamState;
  WS_DYN_BUF OutBuf;
  WS_BYTES OutBytesView;
  WS_XML_BUFFER_OBJECT *DomBuf;
  WS_DOM_NODE *DomCursor;
  WS_DOM_NODE *DomParent;
  BOOL StartTagOpen;
  BOOL InAttribute;
  BOOL InCData;
  BOOL DeclWritten;
  ULONG Depth;
  WS_XML_STRING ElemPrefix[WS_MAX_DEPTH_DEFAULT];
  WS_XML_STRING ElemLocal[WS_MAX_DEPTH_DEFAULT];
  WS_XML_STRING ElemNs[WS_MAX_DEPTH_DEFAULT];
  WS_XML_STRING AttrPrefix;
  WS_XML_STRING AttrLocal;
  WS_XML_STRING AttrNs;
  BOOL AttrSingleQuote;
  WS_DYN_BUF AttrVal;
  WS_NS_ENTRY NsStack[WS_MAX_NS_STACK];
  ULONG NsCount;
  BOOL CanonActive;
  WS_WRITE_CALLBACK CanonCb;
  void *CanonState;
  ULONG BytesWritten;
} WS_XML_WRITER_OBJECT;

typedef struct WS_HEADER_ITEM {
  BOOL Used;
  BOOL IsCustom;
  BOOL IsMapped;
  BOOL MustUnderstand;
  BOOL Understood;
  BOOL Relay;
  DWORD StdType;
  WS_XML_STRING Name;
  WS_XML_STRING Ns;
  WS_XML_BUFFER_OBJECT *XmlBuf;
  WS_DYN_BUF RawValue;
  DWORD ValueType;
} WS_HEADER_ITEM;

typedef struct WS_MESSAGE_OBJECT {
  DWORD Magic;
  DWORD State;
  DWORD EnvelopeVersion;
  DWORD AddressingVersion;
  BOOL IsAddressed;
  BOOL IsFault;
  ULONG MaxProcessedHeaders;
  WS_HEAP_OBJECT *Heap;
  WS_XML_BUFFER_OBJECT *HeaderBuf;
  WS_XML_BUFFER_OBJECT *BodyBuf;
  WS_XML_READER_OBJECT *BodyReader;
  WS_XML_WRITER_OBJECT *BodyWriter;
  WS_XML_READER_OBJECT *ExtReader;
  WS_XML_WRITER_OBJECT *ExtWriter;
  void (CALLBACK *DoneCb)(void *);
  void *DoneState;
  WS_HEADER_ITEM Headers[WS_MAX_HEADERS];
  WS_DYN_BUF WireBuf;
  WCHAR *Username;
  DWORD ProtectionLevel;
  void *SecurityContext;
} WS_MESSAGE_OBJECT;

typedef struct WS_QUEUED_MSG {
  struct WS_QUEUED_MSG *Next;
  BYTE *Data;
  ULONG Len;
} WS_QUEUED_MSG;

typedef struct WS_CHANNEL_OBJECT {
  DWORD Magic;
  DWORD Type;
  DWORD Binding;
  DWORD State;
  DWORD Encoding;
  DWORD EnvelopeVersion;
  DWORD AddressingVersion;
  DWORD TransferMode;
  DWORD IpVersion;
  DWORD ProtectionLevel;
  DWORD CookieMode;
  DWORD ProxySettingMode;
  ULONG MaxBufferedSize;
  ULONG MaxStreamedSize;
  ULONG ConnectTimeout;
  ULONG SendTimeout;
  ULONG ReceiveTimeout;
  ULONG CloseTimeout;
  BOOL EnableTimeouts;
  BOOL FaultsAsErrors;
  BOOL IsSessionShutDown;
  WCHAR *RemoteUrl;
  BOOL HasCustomCbs;
  WS_CUSTOM_CHANNEL_CALLBACKS CustomCbs;
  void *CustomInstance;
  struct WS_CHANNEL_OBJECT *Peer;
  SRWLOCK QueueLock;
  WS_QUEUED_MSG *QueueHead;
  WS_QUEUED_MSG *QueueTail;
} WS_CHANNEL_OBJECT;

typedef struct WS_LISTENER_OBJECT {
  DWORD Magic;
  DWORD Type;
  DWORD Binding;
  DWORD State;
  DWORD IpVersion;
  ULONG ListenBacklog;
  ULONG ConnectTimeout;
  ULONG CloseTimeout;
  WCHAR *Url;
  BOOL HasCustomCbs;
  WS_CUSTOM_LISTENER_CALLBACKS CustomCbs;
  void *CustomInstance;
  SRWLOCK Lock;
  WS_CHANNEL_OBJECT *PendingHead;
  struct WS_LISTENER_OBJECT *GlobalNext;
} WS_LISTENER_OBJECT;

typedef struct WS_PROXY_OBJECT {
  DWORD Magic;
  DWORD Type;
  DWORD Binding;
  DWORD State;
  ULONG CallTimeout;
  ULONG MaxCallPool;
  ULONG MaxPendingCalls;
  ULONG MaxCloseTimeout;
  USHORT FaultLangId;
  WCHAR *Url;
  WS_CHANNEL_OBJECT *Channel;
  ULONG NextCallId;
  BOOL CallAbandoned;
} WS_PROXY_OBJECT;

typedef struct WS_HOST_OBJECT {
  DWORD Magic;
  DWORD State;
  ULONG MaxPendingAccepts;
  ULONG CloseTimeout;
  ULONG EndpointCount;
  WS_LISTENER_OBJECT **Listeners;
  WCHAR **Urls;
} WS_HOST_OBJECT;

typedef struct WS_OPCTX_OBJECT {
  DWORD Magic;
  WS_CHANNEL_OBJECT *Channel;
  WS_MESSAGE_OBJECT *InputMessage;
  WS_HEAP_OBJECT *Heap;
  void (CALLBACK *CancelCb)(DWORD, void *);
  void (CALLBACK *FreeStateCb)(void *);
  void *CancelState;
  BOOL Canceled;
} WS_OPCTX_OBJECT;

typedef struct WS_POLICY_OBJECT {
  DWORD Magic;
  DWORD State;
  ULONG MaxAlternatives;
  ULONG AlternativeCount;
  WS_XML_BUFFER_OBJECT *XmlBuf;
} WS_POLICY_OBJECT;

typedef struct WS_METADATA_OBJECT {
  DWORD Magic;
  DWORD State;
  ULONG MaxDocs;
  WS_HEAP_OBJECT *Heap;
  WS_METADATA_ENDPOINT *Endpoints;
  ULONG EndpointCount;
  ULONG EndpointCap;
  WS_POLICY_OBJECT *Policy;
  WCHAR *MissingUrl;
} WS_METADATA_OBJECT;

typedef struct WS_TOKEN_OBJECT {
  DWORD Magic;
  WS_XML_BUFFER_OBJECT *XmlBuf;
  void *KeyHandle;
  WS_DATETIME ValidFrom;
  WS_DATETIME ValidUntil;
} WS_TOKEN_OBJECT;

typedef struct WS_SECCTX_OBJECT {
  DWORD Magic;
  GUID Id;
  BOOL Revoked;
  WS_DATETIME ValidFrom;
  WS_DATETIME ValidUntil;
} WS_SECCTX_OBJECT;

static SRWLOCK g_listener_lock = SRWLOCK_INIT;
static WS_LISTENER_OBJECT *g_listeners = nullptr;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

static void record_error(void *error_ptr, HRESULT code, PCWSTR message)
{
  WS_ERROR_OBJECT *err = error_ptr;
  if (!err || err->Magic != ERROR_MAGIC) {
    return;
  }

  err->OriginalError = code;
  if (!message || !*message || err->StringCount >= WS_MAX_ERROR_STRINGS) {
    return;
  }

  SIZE_T len = (SIZE_T)lstrlenW(message);
  WCHAR *copy = HeapAlloc(GetProcessHeap(), 0, (len + 1) * sizeof(WCHAR));
  if (!copy) {
    return;
  }

  memcpy(copy, message, (len + 1) * sizeof(WCHAR));
  err->Strings[err->StringCount++] = copy;
}

static HRESULT dyn_reserve(WS_DYN_BUF *b, ULONG add)
{
  if (add > 0x7FFFFFFFu - b->Len) {
    return E_OUTOFMEMORY;
  }

  ULONG need = b->Len + add;
  if (need <= b->Cap) {
    return S_OK;
  }

  ULONG ncap = b->Cap ? b->Cap * 2 : 256;
  while (ncap < need) {
    ncap *= 2;
  }

  BYTE *nb = b->Data
    ? HeapReAlloc(GetProcessHeap(), 0, b->Data, ncap)
    : HeapAlloc(GetProcessHeap(), 0, ncap);
  if (!nb) {
    return E_OUTOFMEMORY;
  }

  b->Data = nb;
  b->Cap = ncap;
  return S_OK;
}

static HRESULT dyn_append(WS_DYN_BUF *b, const void *src, ULONG len)
{
  if (!len) {
    return S_OK;
  }

  HRESULT hr = dyn_reserve(b, len);
  if (FAILED(hr)) {
    return hr;
  }

  memcpy(b->Data + b->Len, src, len);
  b->Len += len;
  return S_OK;
}

static HRESULT dyn_append_byte(WS_DYN_BUF *b, BYTE c)
{
  return dyn_append(b, &c, 1);
}

static HRESULT dyn_append_str(WS_DYN_BUF *b, const char *s)
{
  ULONG len = 0;
  while (s[len]) {
    len++;
  }

  return dyn_append(b, s, len);
}

static void dyn_free(WS_DYN_BUF *b)
{
  if (b->Data) {
    HeapFree(GetProcessHeap(), 0, b->Data);
    b->Data = nullptr;
  }

  b->Len = 0;
  b->Cap = 0;
}

static HRESULT heap_alloc_raw(
  WS_HEAP_OBJECT *hp, SIZE_T size, void **out, void *error
) {
  if (!hp || hp->Magic != HEAP_MAGIC || !out) {
    record_error(error, E_INVALIDARG, L"Invalid heap allocation arguments.");
    return E_INVALIDARG;
  }

  SIZE_T aligned = (size + 7u) & ~(SIZE_T)7u;
  if (aligned == 0) {
    aligned = 8;
  }

  if (hp->Maximum && hp->Requested + size > hp->Maximum) {
    record_error(error, WS_E_QUOTA_EXCEEDED, L"Heap maximum size exceeded.");
    return WS_E_QUOTA_EXCEEDED;
  }

  WS_HEAP_CHUNK *c = hp->Chunks;
  if (!c || c->Capacity - c->Used < aligned) {
    SIZE_T cap = aligned > 4096 ? aligned : 4096;
    c = HeapAlloc(GetProcessHeap(), 0, sizeof(*c) + cap);
    if (!c) {
      return E_OUTOFMEMORY;
    }

    c->Next = hp->Chunks;
    c->Capacity = cap;
    c->Used = 0;
    hp->Chunks = c;
    hp->Actual += cap;
  }

  void *ptr = c->Data + c->Used;
  memset(ptr, 0, aligned);
  c->Used += aligned;
  hp->Requested += size;
  *out = ptr;
  return S_OK;
}

static WS_XML_STRING *heap_dup_xml_str(
  WS_HEAP_OBJECT *hp, const BYTE *bytes, ULONG len
) {
  WS_XML_STRING *s = nullptr;
  if (FAILED(heap_alloc_raw(hp, sizeof(*s), (void **)&s, nullptr))) {
    return nullptr;
  }

  if (len) {
    BYTE *copy = nullptr;
    if (FAILED(heap_alloc_raw(hp, len + 1, (void **)&copy, nullptr))) {
      return nullptr;
    }

    memcpy(copy, bytes, len);
    copy[len] = 0;
    s->bytes = copy;
    s->length = len;
  }

  return s;
}

static WCHAR *heap_dup_wstr(
  WS_HEAP_OBJECT *hp, const WCHAR *src, ULONG len, BOOL zterm
) {
  WCHAR *dst = nullptr;
  SIZE_T alloc_len = (SIZE_T)len + (zterm ? 1u : 0u);
  if (alloc_len == 0) {
    alloc_len = 1;
  }

  if (FAILED(heap_alloc_raw(
    hp, alloc_len * sizeof(WCHAR), (void **)&dst, nullptr
  ))) {
    return nullptr;
  }

  if (len && src) {
    memcpy(dst, src, (SIZE_T)len * sizeof(WCHAR));
  }

  if (zterm) {
    dst[len] = 0;
  }

  return dst;
}

static WCHAR *dup_wstr_proc(const WCHAR *src, ULONG len)
{
  WCHAR *dst = HeapAlloc(
    GetProcessHeap(), 0, ((SIZE_T)len + 1) * sizeof(WCHAR)
  );
  if (!dst) {
    return nullptr;
  }

  if (len && src) {
    memcpy(dst, src, (SIZE_T)len * sizeof(WCHAR));
  }

  dst[len] = 0;
  return dst;
}

static BOOL xml_str_eq_raw(
  const WS_XML_STRING *a, const WS_XML_STRING *b
) {
  if (!a && !b) {
    return TRUE;
  }

  ULONG la = a ? a->length : 0;
  ULONG lb = b ? b->length : 0;
  if (la != lb) {
    return FALSE;
  }

  if (la == 0) {
    return TRUE;
  }

  if (!a->bytes || !b->bytes) {
    return FALSE;
  }

  return memcmp(a->bytes, b->bytes, la) == 0;
}

static BOOL xml_str_eq_lit(const WS_XML_STRING *s, const char *lit)
{
  ULONG len = 0;
  while (lit[len]) {
    len++;
  }

  if (!s || s->length != len) {
    return FALSE;
  }

  if (len == 0) {
    return TRUE;
  }

  return s->bytes && memcmp(s->bytes, lit, len) == 0;
}

static BOOL is_xml_ws_byte(BYTE c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static BOOL is_xml_ws_wchar(WCHAR c)
{
  return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

static ULONG utf16_to_utf8_buf(
  const WCHAR *src, ULONG src_len, BYTE *dst, ULONG dst_cap
) {
  ULONG out = 0;
  for (ULONG i = 0; i < src_len; i++) {
    UINT32 cp = src[i];
    if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < src_len) {
      UINT32 lo = src[i + 1];
      if (lo >= 0xDC00u && lo <= 0xDFFFu) {
        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
        i++;
      }
    }

    if (cp < 0x80u) {
      if (dst && out < dst_cap) {
        dst[out] = (BYTE)cp;
      }

      out += 1;
    }
    else if (cp < 0x800u) {
      if (dst && out + 1 < dst_cap) {
        dst[out] = (BYTE)(0xC0u | (cp >> 6));
        dst[out + 1] = (BYTE)(0x80u | (cp & 0x3Fu));
      }

      out += 2;
    }
    else if (cp < 0x10000u) {
      if (dst && out + 2 < dst_cap) {
        dst[out] = (BYTE)(0xE0u | (cp >> 12));
        dst[out + 1] = (BYTE)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[out + 2] = (BYTE)(0x80u | (cp & 0x3Fu));
      }

      out += 3;
    }
    else {
      if (dst && out + 3 < dst_cap) {
        dst[out] = (BYTE)(0xF0u | (cp >> 18));
        dst[out + 1] = (BYTE)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[out + 2] = (BYTE)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[out + 3] = (BYTE)(0x80u | (cp & 0x3Fu));
      }

      out += 4;
    }
  }

  return out;
}

static ULONG utf8_to_utf16_buf(
  const BYTE *src, ULONG src_len, WCHAR *dst, ULONG dst_cap
) {
  ULONG out = 0;
  ULONG i = 0;
  while (i < src_len) {
    BYTE b0 = src[i++];
    UINT32 cp = b0;
    if ((b0 & 0xE0u) == 0xC0u && i < src_len) {
      cp = ((UINT32)(b0 & 0x1Fu) << 6) | (src[i++] & 0x3Fu);
    }
    else if ((b0 & 0xF0u) == 0xE0u && i + 1 < src_len) {
      cp = ((UINT32)(b0 & 0x0Fu) << 12) |
           ((UINT32)(src[i] & 0x3Fu) << 6) |
           (src[i + 1] & 0x3Fu);
      i += 2;
    }
    else if ((b0 & 0xF8u) == 0xF0u && i + 2 < src_len) {
      cp = ((UINT32)(b0 & 0x07u) << 18) |
           ((UINT32)(src[i] & 0x3Fu) << 12) |
           ((UINT32)(src[i + 1] & 0x3Fu) << 6) |
           (src[i + 2] & 0x3Fu);
      i += 3;
    }

    if (cp < 0x10000u) {
      if (dst && out < dst_cap) {
        dst[out] = (WCHAR)cp;
      }

      out += 1;
    }
    else {
      cp -= 0x10000u;
      if (dst && out + 1 < dst_cap) {
        dst[out] = (WCHAR)(0xD800u + (cp >> 10));
        dst[out + 1] = (WCHAR)(0xDC00u + (cp & 0x3FFu));
      }

      out += 2;
    }
  }

  return out;
}

static const char g_b64[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static HRESULT base64_encode(const BYTE *src, ULONG len, WS_DYN_BUF *out)
{
  ULONG i = 0;
  while (i < len) {
    UINT32 a = src[i++];
    UINT32 b = (i < len) ? src[i++] : 0;
    UINT32 c = (i < len) ? src[i++] : 0;
    ULONG rem = (i > len) ? 0 : 3;
    (void)rem;
    UINT32 v = (a << 16) | (b << 8) | c;
    char quad[4];
    quad[0] = g_b64[(v >> 18) & 63u];
    quad[1] = g_b64[(v >> 12) & 63u];
    quad[2] = g_b64[(v >> 6) & 63u];
    quad[3] = g_b64[v & 63u];
    HRESULT hr = dyn_append(out, quad, 4);
    if (FAILED(hr)) {
      return hr;
    }
  }

  ULONG mod = len % 3;
  if (mod == 1 && out->Len >= 2) {
    out->Data[out->Len - 2] = '=';
    out->Data[out->Len - 1] = '=';
  }
  else if (mod == 2 && out->Len >= 1) {
    out->Data[out->Len - 1] = '=';
  }

  return S_OK;
}

static int b64_val(BYTE c)
{
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }

  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }

  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }

  if (c == '+') {
    return 62;
  }

  if (c == '/') {
    return 63;
  }

  return -1;
}

static HRESULT base64_decode(
  const BYTE *src, ULONG len, BYTE *dst, ULONG dst_cap, ULONG *out_len
) {
  ULONG out = 0;
  int vals[4];
  ULONG vc = 0;
  ULONG pad = 0;

  for (ULONG i = 0; i < len; i++) {
    BYTE c = src[i];
    if (is_xml_ws_byte(c)) {
      continue;
    }

    if (c == '=') {
      vals[vc++] = 0;
      pad++;
    }
    else {
      int v = b64_val(c);
      if (v < 0) {
        return WS_E_INVALID_FORMAT;
      }

      vals[vc++] = v;
    }

    if (vc == 4) {
      UINT32 triple = ((UINT32)vals[0] << 18) | ((UINT32)vals[1] << 12) |
                      ((UINT32)vals[2] << 6) | (UINT32)vals[3];
      ULONG nb = (pad >= 2) ? 1 : ((pad == 1) ? 2 : 3);
      if (nb >= 1) {
        if (dst && out < dst_cap) {
          dst[out] = (BYTE)((triple >> 16) & 0xFFu);
        }

        out++;
      }

      if (nb >= 2) {
        if (dst && out < dst_cap) {
          dst[out] = (BYTE)((triple >> 8) & 0xFFu);
        }

        out++;
      }

      if (nb >= 3) {
        if (dst && out < dst_cap) {
          dst[out] = (BYTE)(triple & 0xFFu);
        }

        out++;
      }

      vc = 0;
      pad = 0;
    }
  }

  if (vc != 0) {
    return WS_E_INVALID_FORMAT;
  }

  if (out_len) {
    *out_len = out;
  }

  return S_OK;
}

static ULONG fmt_u64(UINT64 v, char *buf)
{
  char tmp[32];
  ULONG n = 0;
  if (v == 0) {
    buf[0] = '0';
    buf[1] = 0;
    return 1;
  }

  while (v > 0) {
    tmp[n++] = (char)('0' + (v % 10));
    v /= 10;
  }

  for (ULONG i = 0; i < n; i++) {
    buf[i] = tmp[n - 1 - i];
  }

  buf[n] = 0;
  return n;
}

static ULONG fmt_i64(INT64 v, char *buf)
{
  if (v < 0) {
    buf[0] = '-';
    UINT64 mag = (UINT64)(-(v + 1)) + 1ULL;
    return 1 + fmt_u64(mag, buf + 1);
  }

  return fmt_u64((UINT64)v, buf);
}

static BOOL parse_u64(const BYTE *s, ULONG len, UINT64 *out)
{
  ULONG i = 0;
  while (i < len && is_xml_ws_byte(s[i])) {
    i++;
  }

  while (len > i && is_xml_ws_byte(s[len - 1])) {
    len--;
  }

  if (i >= len) {
    return FALSE;
  }

  if (s[i] == '+') {
    i++;
  }

  if (i >= len) {
    return FALSE;
  }

  UINT64 v = 0;
  for (; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') {
      return FALSE;
    }

    UINT64 d = (UINT64)(s[i] - '0');
    if (v > (0xFFFFFFFFFFFFFFFFULL - d) / 10ULL) {
      return FALSE;
    }

    v = v * 10ULL + d;
  }

  *out = v;
  return TRUE;
}

static BOOL parse_i64(const BYTE *s, ULONG len, INT64 *out)
{
  ULONG i = 0;
  while (i < len && is_xml_ws_byte(s[i])) {
    i++;
  }

  while (len > i && is_xml_ws_byte(s[len - 1])) {
    len--;
  }

  if (i >= len) {
    return FALSE;
  }

  BOOL neg = FALSE;
  if (s[i] == '-') {
    neg = TRUE;
    i++;
  }
  else if (s[i] == '+') {
    i++;
  }

  UINT64 u = 0;
  if (!parse_u64(s + i, len - i, &u)) {
    return FALSE;
  }

  if (neg) {
    if (u > 0x8000000000000000ULL) {
      return FALSE;
    }

    *out = (u == 0x8000000000000000ULL)
      ? (-9223372036854775807LL - 1LL)
      : -(INT64)u;
  }
  else {
    if (u > 0x7FFFFFFFFFFFFFFFULL) {
      return FALSE;
    }

    *out = (INT64)u;
  }

  return TRUE;
}

static ULONG fmt_double(double val, char *buf)
{
  ULONG p = 0;
  if (val != val) {
    memcpy(buf, "NaN", 4);
    return 3;
  }

  if (val < 0.0) {
    buf[p++] = '-';
    val = -val;
  }

  if (val > 1e308) {
    memcpy(buf + p, "INF", 4);
    return p + 3;
  }

  UINT64 ipart = (UINT64)val;
  double fpart = val - (double)ipart;
  p += fmt_u64(ipart, buf + p);
  if (fpart > 1e-12) {
    buf[p++] = '.';
    ULONG frac_start = p;
    for (int d = 0; d < 9; d++) {
      fpart *= 10.0;
      int digit = (int)fpart;
      buf[p++] = (char)('0' + digit);
      fpart -= (double)digit;
    }

    while (p > frac_start && buf[p - 1] == '0') {
      p--;
    }

    if (p == frac_start) {
      p--;
    }
  }

  buf[p] = 0;
  return p;
}

static BOOL parse_double(const BYTE *s, ULONG len, double *out)
{
  ULONG i = 0;
  while (i < len && is_xml_ws_byte(s[i])) {
    i++;
  }

  while (len > i && is_xml_ws_byte(s[len - 1])) {
    len--;
  }

  if (i >= len) {
    return FALSE;
  }

  BOOL neg = FALSE;
  if (s[i] == '-') {
    neg = TRUE;
    i++;
  }
  else if (s[i] == '+') {
    i++;
  }

  double v = 0.0;
  BOOL any = FALSE;
  while (i < len && s[i] >= '0' && s[i] <= '9') {
    v = v * 10.0 + (double)(s[i++] - '0');
    any = TRUE;
  }

  if (i < len && s[i] == '.') {
    i++;
    double scale = 0.1;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
      v += (double)(s[i++] - '0') * scale;
      scale *= 0.1;
      any = TRUE;
    }
  }

  if (!any) {
    return FALSE;
  }

  if (i < len && (s[i] == 'e' || s[i] == 'E')) {
    i++;
    BOOL eneg = FALSE;
    if (i < len && s[i] == '-') {
      eneg = TRUE;
      i++;
    }
    else if (i < len && s[i] == '+') {
      i++;
    }

    int exp = 0;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
      exp = exp * 10 + (int)(s[i++] - '0');
    }

    double p10 = 1.0;
    for (int k = 0; k < exp && k < 308; k++) {
      p10 *= 10.0;
    }

    v = eneg ? (v / p10) : (v * p10);
  }

  *out = neg ? -v : v;
  return TRUE;
}

static int hex_val(BYTE c)
{
  if (c >= '0' && c <= '9') {
    return c - '0';
  }

  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }

  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }

  return -1;
}

static ULONG fmt_guid(const GUID *g, char *buf)
{
  static const char hx[] = "0123456789abcdef";
  BYTE raw[16];
  raw[0] = (BYTE)(g->Data1 >> 24);
  raw[1] = (BYTE)(g->Data1 >> 16);
  raw[2] = (BYTE)(g->Data1 >> 8);
  raw[3] = (BYTE)(g->Data1);
  raw[4] = (BYTE)(g->Data2 >> 8);
  raw[5] = (BYTE)(g->Data2);
  raw[6] = (BYTE)(g->Data3 >> 8);
  raw[7] = (BYTE)(g->Data3);
  memcpy(raw + 8, g->Data4, 8);
  ULONG p = 0;
  for (ULONG i = 0; i < 16; i++) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      buf[p++] = '-';
    }

    buf[p++] = hx[raw[i] >> 4];
    buf[p++] = hx[raw[i] & 0x0Fu];
  }

  buf[p] = 0;
  return p;
}

static BOOL parse_guid(const BYTE *s, ULONG len, GUID *g)
{
  ULONG i = 0;
  while (i < len && is_xml_ws_byte(s[i])) {
    i++;
  }

  while (len > i && is_xml_ws_byte(s[len - 1])) {
    len--;
  }

  if (len - i >= 9 && memcmp(s + i, "urn:uuid:", 9) == 0) {
    i += 9;
  }

  if (len - i >= 2 && s[i] == '{' && s[len - 1] == '}') {
    i++;
    len--;
  }

  BYTE raw[16];
  ULONG bi = 0;
  while (i < len && bi < 16) {
    if (s[i] == '-') {
      i++;
      continue;
    }

    if (i + 1 >= len) {
      return FALSE;
    }

    int hi = hex_val(s[i++]);
    int lo = hex_val(s[i++]);
    if (hi < 0 || lo < 0) {
      return FALSE;
    }

    raw[bi++] = (BYTE)((hi << 4) | lo);
  }

  if (bi != 16 || i != len) {
    return FALSE;
  }

  g->Data1 = ((ULONG)raw[0] << 24) | ((ULONG)raw[1] << 16) |
             ((ULONG)raw[2] << 8) | (ULONG)raw[3];
  g->Data2 = (USHORT)(((USHORT)raw[4] << 8) | raw[5]);
  g->Data3 = (USHORT)(((USHORT)raw[6] << 8) | raw[7]);
  memcpy(g->Data4, raw + 8, 8);
  return TRUE;
}

static ULONG fmt_datetime(const WS_DATETIME *dt, char *buf)
{
  FILETIME ft;
  UINT64 ft_ticks = dt->ticks >= WS_EPOCH_OFFSET_1601
    ? (dt->ticks - WS_EPOCH_OFFSET_1601)
    : 0;
  ft.dwLowDateTime = (DWORD)(ft_ticks & 0xFFFFFFFFULL);
  ft.dwHighDateTime = (DWORD)(ft_ticks >> 32);
  SYSTEMTIME st;
  if (!FileTimeToSystemTime(&ft, &st)) {
    memset(&st, 0, sizeof(st));
    st.wYear = 1970;
    st.wMonth = 1;
    st.wDay = 1;
  }

  int n = _snprintf(
    buf, 64, "%04u-%02u-%02uT%02u:%02u:%02u%s",
    (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
    (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
    dt->format == 0 ? "Z" : ""
  );
  return n > 0 ? (ULONG)n : 0;
}

static BOOL parse_datetime(const BYTE *s, ULONG len, WS_DATETIME *dt)
{
  ULONG i = 0;
  while (i < len && is_xml_ws_byte(s[i])) {
    i++;
  }

  while (len > i && is_xml_ws_byte(s[len - 1])) {
    len--;
  }

  if (len - i < 19) {
    return FALSE;
  }

  UINT64 y = 0, mo = 0, d = 0, h = 0, mi = 0, sc = 0;
  if (!parse_u64(s + i, 4, &y) || s[i + 4] != '-' ||
      !parse_u64(s + i + 5, 2, &mo) || s[i + 7] != '-' ||
      !parse_u64(s + i + 8, 2, &d) || s[i + 10] != 'T' ||
      !parse_u64(s + i + 11, 2, &h) || s[i + 13] != ':' ||
      !parse_u64(s + i + 14, 2, &mi) || s[i + 16] != ':' ||
      !parse_u64(s + i + 17, 2, &sc)) {
    return FALSE;
  }

  SYSTEMTIME st;
  memset(&st, 0, sizeof(st));
  st.wYear = (WORD)y;
  st.wMonth = (WORD)mo;
  st.wDay = (WORD)d;
  st.wHour = (WORD)h;
  st.wMinute = (WORD)mi;
  st.wSecond = (WORD)sc;
  FILETIME ft;
  if (!SystemTimeToFileTime(&st, &ft)) {
    return FALSE;
  }

  UINT64 ticks = ((UINT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  dt->ticks = ticks + WS_EPOCH_OFFSET_1601;
  dt->format = (s[len - 1] == 'Z') ? 0 : 2;
  return TRUE;
}

/* Forward declarations for cross-subsystem helpers */
static HRESULT xmlbuf_create_internal(
  WS_HEAP_OBJECT *hp, WS_XML_BUFFER_OBJECT **out, void *error
);
static HRESULT ws_write_type_internal(
  WS_XML_WRITER_OBJECT *w, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, const void *val, ULONG size, void *error
);
static HRESULT ws_read_type_internal(
  WS_XML_READER_OBJECT *r, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, WS_HEAP_OBJECT *hp, void *val, ULONG size, void *error
);
WS_EXPORT HRESULT WINAPI WsCreateHeap(
  SIZE_T maximum, SIZE_T trim, const void *properties,
  ULONG count, void **heap, void *error
);
WS_EXPORT void WINAPI WsFreeHeap(void *heap);
WS_EXPORT HRESULT WINAPI WsCreateReader(
  const void *properties, ULONG count, void **reader, void *error
);
WS_EXPORT void WINAPI WsFreeReader(void *reader);
WS_EXPORT HRESULT WINAPI WsSetInputToBuffer(
  void *reader, void *xml_buffer, const void *properties,
  ULONG count, void *error
);
WS_EXPORT HRESULT WINAPI WsCreateWriter(
  const void *properties, ULONG count, void **writer, void *error
);
WS_EXPORT void WINAPI WsFreeWriter(void *writer);
WS_EXPORT HRESULT WINAPI WsSetOutputToBuffer(
  void *writer, void *xml_buffer, const void *properties,
  ULONG count, void *error
);
WS_EXPORT HRESULT WINAPI WsCopyNode(
  void *writer, void *reader, void *error
);

/* ===== Error & Fault APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateError(
  const void *properties, ULONG count, void **error
) {
  if (!error || (count && !properties)) {
    return E_INVALIDARG;
  }

  WS_ERROR_OBJECT *obj = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*obj)
  );
  if (!obj) {
    return E_OUTOFMEMORY;
  }

  obj->Magic = ERROR_MAGIC;
  obj->LangId = 0x0409;

  const WS_PROP_ENTRY *props = properties;
  for (ULONG i = 0; i < count; i++) {
    if (props[i].id == 2 && props[i].value &&
        props[i].valueSize == sizeof(USHORT)) {
      obj->LangId = *(const USHORT *)props[i].value;
    }
    else if (props[i].id == 1 && props[i].value &&
             props[i].valueSize == sizeof(HRESULT)) {
      obj->OriginalError = *(const HRESULT *)props[i].value;
    }
  }

  *error = obj;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetError(void *error)
{
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC) {
    return E_INVALIDARG;
  }

  for (ULONG i = 0; i < obj->StringCount; i++) {
    HeapFree(GetProcessHeap(), 0, obj->Strings[i]);
    obj->Strings[i] = nullptr;
  }

  obj->StringCount = 0;
  obj->OriginalError = S_OK;
  obj->HasFault = FALSE;
  memset(&obj->Fault, 0, sizeof(obj->Fault));
  memset(&obj->FaultAction, 0, sizeof(obj->FaultAction));
  obj->FaultHeader = nullptr;
  obj->FaultDetail = nullptr;
  if (obj->FaultHeap) {
    WsFreeHeap(obj->FaultHeap);
    obj->FaultHeap = nullptr;
  }

  return S_OK;
}

WS_EXPORT void WINAPI WsFreeError(void *error)
{
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC) {
    return;
  }

  WsResetError(obj);
  obj->Magic = 0;
  HeapFree(GetProcessHeap(), 0, obj);
}

WS_EXPORT HRESULT WINAPI WsAddErrorString(void *error, const void *text)
{
  WS_ERROR_OBJECT *obj = error;
  const WS_STRING *str = text;
  if (!obj || obj->Magic != ERROR_MAGIC || !str) {
    return E_INVALIDARG;
  }

  if (str->length && !str->chars) {
    return E_INVALIDARG;
  }

  if (obj->StringCount >= WS_MAX_ERROR_STRINGS) {
    return WS_E_QUOTA_EXCEEDED;
  }

  WCHAR *copy = dup_wstr_proc(str->chars, str->length);
  if (!copy) {
    return E_OUTOFMEMORY;
  }

  obj->Strings[obj->StringCount++] = copy;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetErrorString(
  void *error, ULONG index, void *text
) {
  WS_ERROR_OBJECT *obj = error;
  WS_STRING *out = text;
  if (!obj || obj->Magic != ERROR_MAGIC || !out) {
    return E_INVALIDARG;
  }

  if (index >= obj->StringCount || !obj->Strings[index]) {
    return E_INVALIDARG;
  }

  out->chars = obj->Strings[index];
  out->length = (ULONG)lstrlenW(obj->Strings[index]);
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetErrorProperty(
  void *error, DWORD id, void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) {
        return E_INVALIDARG;
      }

      *(ULONG *)value = obj->StringCount;
      return S_OK;

    case 1:
      if (size != sizeof(HRESULT)) {
        return E_INVALIDARG;
      }

      *(HRESULT *)value = obj->OriginalError;
      return S_OK;

    case 2:
      if (size != sizeof(USHORT)) {
        return E_INVALIDARG;
      }

      *(USHORT *)value = obj->LangId;
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetErrorProperty(
  void *error, DWORD id, const void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 1:
      if (size != sizeof(HRESULT)) {
        return E_INVALIDARG;
      }

      obj->OriginalError = *(const HRESULT *)value;
      return S_OK;

    case 2:
      if (size != sizeof(USHORT)) {
        return E_INVALIDARG;
      }

      obj->LangId = *(const USHORT *)value;
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsCopyError(void *source, void *target)
{
  WS_ERROR_OBJECT *src = source;
  WS_ERROR_OBJECT *dst = target;
  if (!src || src->Magic != ERROR_MAGIC ||
      !dst || dst->Magic != ERROR_MAGIC) {
    return E_INVALIDARG;
  }

  dst->OriginalError = src->OriginalError;
  dst->LangId = src->LangId;
  for (ULONG i = 0; i < src->StringCount; i++) {
    if (dst->StringCount >= WS_MAX_ERROR_STRINGS) {
      break;
    }

    WCHAR *copy = dup_wstr_proc(
      src->Strings[i], (ULONG)lstrlenW(src->Strings[i])
    );
    if (!copy) {
      return E_OUTOFMEMORY;
    }

    dst->Strings[dst->StringCount++] = copy;
  }

  return S_OK;
}

static HRESULT ensure_error_fault_heap(WS_ERROR_OBJECT *obj)
{
  if (obj->FaultHeap) {
    return S_OK;
  }

  void *hp = nullptr;
  HRESULT hr = WsCreateHeap(0, 0, nullptr, 0, &hp, nullptr);
  if (FAILED(hr)) {
    return hr;
  }

  obj->FaultHeap = hp;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateFaultFromError(
  void *error, HRESULT fault_code, DWORD disclosure,
  void *heap, void *fault_out
) {
  (void)disclosure;
  WS_ERROR_OBJECT *err = error;
  WS_HEAP_OBJECT *hp = heap;
  WS_FAULT *fault = fault_out;
  if (!hp || hp->Magic != HEAP_MAGIC || !fault) {
    return E_INVALIDARG;
  }

  memset(fault, 0, sizeof(*fault));
  WS_FAULT_CODE *code = nullptr;
  HRESULT hr = heap_alloc_raw(hp, sizeof(*code), (void **)&code, error);
  if (FAILED(hr)) {
    return hr;
  }

  const char *lname = "Receiver";
  const char *ns = "http://www.w3.org/2003/05/soap-envelope";
  WS_XML_STRING *ln = heap_dup_xml_str(hp, (const BYTE *)lname, 8);
  WS_XML_STRING *nss = heap_dup_xml_str(hp, (const BYTE *)ns, 39);
  if (!ln || !nss) {
    return E_OUTOFMEMORY;
  }

  code->value.localName = *ln;
  code->value.ns = *nss;
  fault->code = code;

  WS_FAULT_REASON *reason = nullptr;
  hr = heap_alloc_raw(hp, sizeof(*reason), (void **)&reason, error);
  if (FAILED(hr)) {
    return hr;
  }

  const WCHAR *msg = L"The server was unable to process the request.";
  if (err && err->Magic == ERROR_MAGIC && err->StringCount > 0 &&
      err->Strings[0]) {
    msg = err->Strings[0];
  }

  ULONG mlen = (ULONG)lstrlenW(msg);
  reason->text.chars = heap_dup_wstr(hp, msg, mlen, TRUE);
  reason->text.length = mlen;
  reason->lang.chars = heap_dup_wstr(hp, L"en-US", 5, TRUE);
  reason->lang.length = 5;
  fault->reasons = reason;
  fault->reasonCount = 1;

  if (err && err->Magic == ERROR_MAGIC && err->FaultDetail) {
    fault->detail = err->FaultDetail;
  }

  (void)fault_code;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetFaultErrorProperty(
  void *error, DWORD id, void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(WS_FAULT *)) {
        return E_INVALIDARG;
      }

      *(WS_FAULT **)value = obj->HasFault ? &obj->Fault : nullptr;
      return S_OK;

    case 1:
      if (size != sizeof(WS_XML_STRING *)) {
        return E_INVALIDARG;
      }

      *(WS_XML_STRING **)value = obj->FaultAction.length
        ? &obj->FaultAction
        : nullptr;
      return S_OK;

    case 2:
      if (size != sizeof(void *)) {
        return E_INVALIDARG;
      }

      *(void **)value = obj->FaultHeader;
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetFaultErrorProperty(
  void *error, DWORD id, const void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  if (!obj || obj->Magic != ERROR_MAGIC || !value) {
    return E_INVALIDARG;
  }

  HRESULT hr = ensure_error_fault_heap(obj);
  if (FAILED(hr)) {
    return hr;
  }

  switch (id) {
    case 0:
      if (size != sizeof(WS_FAULT)) {
        return E_INVALIDARG;
      }

      obj->Fault = *(const WS_FAULT *)value;
      obj->HasFault = TRUE;
      return S_OK;

    case 1:
      if (size != sizeof(WS_XML_STRING)) {
        return E_INVALIDARG;
      }
      {
        const WS_XML_STRING *s = value;
        WS_XML_STRING *dup = heap_dup_xml_str(
          obj->FaultHeap, s->bytes, s->length
        );
        if (!dup) {
          return E_OUTOFMEMORY;
        }

        obj->FaultAction = *dup;
      }
      return S_OK;

    case 2:
      if (size != sizeof(void *)) {
        return E_INVALIDARG;
      }

      obj->FaultHeader = *(WS_XML_BUFFER_OBJECT *const *)value;
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetFaultErrorDetail(
  void *error, const void *detail_desc, DWORD write_opt,
  const void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  const WS_FAULT_DETAIL_DESCRIPTION *desc = detail_desc;
  if (!obj || obj->Magic != ERROR_MAGIC || !desc) {
    return E_INVALIDARG;
  }

  HRESULT hr = ensure_error_fault_heap(obj);
  if (FAILED(hr)) {
    return hr;
  }

  if (desc->action && desc->action->length) {
    WS_XML_STRING *act = heap_dup_xml_str(
      obj->FaultHeap, desc->action->bytes, desc->action->length
    );
    if (act) {
      obj->FaultAction = *act;
    }
  }

  WS_XML_BUFFER_OBJECT *buf = nullptr;
  hr = xmlbuf_create_internal(obj->FaultHeap, &buf, error);
  if (FAILED(hr)) {
    return hr;
  }

  if (desc->detailElementDescription && value) {
    void *writer = nullptr;
    hr = WsCreateWriter(nullptr, 0, &writer, error);
    if (SUCCEEDED(hr)) {
      hr = WsSetOutputToBuffer(writer, buf, nullptr, 0, error);
      if (SUCCEEDED(hr)) {
        hr = ws_write_type_internal(
          writer, 1, desc->detailElementDescription->type,
          desc->detailElementDescription->typeDescription,
          write_opt, value, size, error
        );
      }

      WsFreeWriter(writer);
    }
  }

  obj->FaultDetail = buf;
  obj->Fault.detail = buf;
  return hr;
}

WS_EXPORT HRESULT WINAPI WsGetFaultErrorDetail(
  void *error, const void *detail_desc, DWORD read_opt,
  void *heap, void *value, ULONG size
) {
  WS_ERROR_OBJECT *obj = error;
  const WS_FAULT_DETAIL_DESCRIPTION *desc = detail_desc;
  WS_HEAP_OBJECT *hp = heap;
  if (!obj || obj->Magic != ERROR_MAGIC || !desc || !value) {
    return E_INVALIDARG;
  }

  if (!obj->FaultDetail || !desc->detailElementDescription) {
    if (read_opt == WS_READ_OPTIONAL_POINTER ||
        read_opt == WS_READ_NILLABLE_POINTER) {
      if (size >= sizeof(void *)) {
        *(void **)value = nullptr;
      }

      return S_OK;
    }

    return WS_E_INVALID_FORMAT;
  }

  void *reader = nullptr;
  HRESULT hr = WsCreateReader(nullptr, 0, &reader, error);
  if (FAILED(hr)) {
    return hr;
  }

  hr = WsSetInputToBuffer(reader, obj->FaultDetail, nullptr, 0, error);
  if (SUCCEEDED(hr)) {
    hr = ws_read_type_internal(
      reader, 1, desc->detailElementDescription->type,
      desc->detailElementDescription->typeDescription,
      read_opt, hp, value, size, error
    );
  }

  WsFreeReader(reader);
  return hr;
}

/* ===== Heap APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateHeap(
  SIZE_T maximum, SIZE_T trim, const void *properties,
  ULONG count, void **heap, void *error
) {
  if (!heap || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid heap creation arguments.");
    return E_INVALIDARG;
  }

  WS_HEAP_OBJECT *obj = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*obj)
  );
  if (!obj) {
    return E_OUTOFMEMORY;
  }

  obj->Magic = HEAP_MAGIC;
  obj->Maximum = maximum;
  obj->Trim = trim;
  *heap = obj;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetHeap(void *heap, void *error)
{
  WS_HEAP_OBJECT *obj = heap;
  if (!obj || obj->Magic != HEAP_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid heap handle.");
    return E_INVALIDARG;
  }

  WS_HEAP_CHUNK *keep = nullptr;
  SIZE_T kept_bytes = 0;
  WS_HEAP_CHUNK *c = obj->Chunks;
  while (c) {
    WS_HEAP_CHUNK *next = c->Next;
    if (obj->Trim && kept_bytes + c->Capacity <= obj->Trim) {
      c->Used = 0;
      c->Next = keep;
      keep = c;
      kept_bytes += c->Capacity;
    }
    else {
      HeapFree(GetProcessHeap(), 0, c);
    }

    c = next;
  }

  obj->Chunks = keep;
  obj->Requested = 0;
  obj->Actual = kept_bytes;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeHeap(void *heap)
{
  WS_HEAP_OBJECT *obj = heap;
  if (!obj || obj->Magic != HEAP_MAGIC) {
    return;
  }

  obj->Trim = 0;
  WsResetHeap(obj, nullptr);
  obj->Magic = 0;
  HeapFree(GetProcessHeap(), 0, obj);
}

WS_EXPORT HRESULT WINAPI WsAlloc(
  void *heap, SIZE_T size, void **ptr, void *error
) {
  return heap_alloc_raw(heap, size, ptr, error);
}

WS_EXPORT HRESULT WINAPI WsGetHeapProperty(
  void *heap, DWORD id, void *value, ULONG size, void *error
) {
  WS_HEAP_OBJECT *obj = heap;
  if (!obj || obj->Magic != HEAP_MAGIC || !value || size != sizeof(SIZE_T)) {
    record_error(error, E_INVALIDARG, L"Invalid heap property request.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      *(SIZE_T *)value = obj->Maximum;
      return S_OK;

    case 1:
      *(SIZE_T *)value = obj->Trim;
      return S_OK;

    case 2:
      *(SIZE_T *)value = obj->Requested;
      return S_OK;

    case 3:
      *(SIZE_T *)value = obj->Actual;
      return S_OK;

    default:
      record_error(error, E_INVALIDARG, L"Unknown heap property id.");
      return E_INVALIDARG;
  }
}

/* ===== String, Whitespace, NCName, Dictionary, DateTime, URL APIs ===== */

WS_EXPORT HRESULT WINAPI WsXmlStringEquals(
  const void *s1, const void *s2, void *error
) {
  (void)error;
  if (!s1 || !s2) {
    return E_INVALIDARG;
  }

  return xml_str_eq_raw(s1, s2) ? S_OK : S_FALSE;
}

WS_EXPORT HRESULT WINAPI WsTrimXmlWhitespace(
  const WCHAR *chars, ULONG count, const WCHAR **trimmed,
  ULONG *trimmed_count, void *error
) {
  if ((!chars && count) || !trimmed || !trimmed_count) {
    record_error(error, E_INVALIDARG, L"Invalid whitespace trim arguments.");
    return E_INVALIDARG;
  }

  ULONG start = 0;
  ULONG end = count;
  while (start < end && is_xml_ws_wchar(chars[start])) {
    start++;
  }

  while (end > start && is_xml_ws_wchar(chars[end - 1])) {
    end--;
  }

  *trimmed = chars ? (chars + start) : nullptr;
  *trimmed_count = end - start;
  return S_OK;
}

static BOOL is_ncname_start(BYTE c)
{
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         c == '_' || c >= 0x80u;
}

static BOOL is_ncname_char(BYTE c)
{
  return is_ncname_start(c) || (c >= '0' && c <= '9') ||
         c == '-' || c == '.';
}

WS_EXPORT HRESULT WINAPI WsVerifyXmlNCName(const void *ncname, void *error)
{
  const WS_XML_STRING *s = ncname;
  if (!s || !s->bytes || !s->length) {
    record_error(error, WS_E_INVALID_FORMAT, L"Empty XML NCName.");
    return WS_E_INVALID_FORMAT;
  }

  if (!is_ncname_start(s->bytes[0])) {
    record_error(error, WS_E_INVALID_FORMAT, L"Invalid XML NCName start.");
    return WS_E_INVALID_FORMAT;
  }

  for (ULONG i = 1; i < s->length; i++) {
    if (!is_ncname_char(s->bytes[i])) {
      record_error(error, WS_E_INVALID_FORMAT, L"Invalid XML NCName char.");
      return WS_E_INVALID_FORMAT;
    }
  }

  return S_OK;
}

static WS_XML_STRING g_std_dict_strings[] = {
  { 14, (BYTE *)"mustUnderstand", nullptr, 0 },
  { 8,  (BYTE *)"Envelope", nullptr, 1 },
  { 39, (BYTE *)"http://www.w3.org/2003/05/soap-envelope", nullptr, 2 },
  { 44, (BYTE *)"http://www.w3.org/2005/08/addressing", nullptr, 3 },
  { 6,  (BYTE *)"Header", nullptr, 4 },
  { 6,  (BYTE *)"Action", nullptr, 5 },
  { 2,  (BYTE *)"To", nullptr, 6 },
  { 4,  (BYTE *)"Body", nullptr, 7 },
  { 9,  (BYTE *)"MessageID", nullptr, 8 },
  { 9,  (BYTE *)"RelatesTo", nullptr, 9 },
  { 7,  (BYTE *)"ReplyTo", nullptr, 10 },
  { 7,  (BYTE *)"Address", nullptr, 11 },
  { 5,  (BYTE *)"Fault", nullptr, 12 },
  { 4,  (BYTE *)"Code", nullptr, 13 },
  { 6,  (BYTE *)"Reason", nullptr, 14 },
  { 6,  (BYTE *)"Detail", nullptr, 15 }
};

static WS_XML_DICTIONARY g_std_dictionary = {
  {
    0x46D6A570, 0x8B75, 0x4E8E,
    { 0x91, 0x1A, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC }
  },
  g_std_dict_strings,
  (ULONG)(sizeof(g_std_dict_strings) / sizeof(g_std_dict_strings[0])),
  TRUE
};

WS_EXPORT HRESULT WINAPI WsGetDictionary(
  DWORD encoding, void **dictionary, void *error
) {
  if (!dictionary) {
    record_error(error, E_INVALIDARG, L"Null dictionary output.");
    return E_INVALIDARG;
  }

  if (encoding == 0 || encoding == 1) {
    for (ULONG i = 0; i < g_std_dictionary.stringCount; i++) {
      g_std_dict_strings[i].dictionary = &g_std_dictionary;
    }

    *dictionary = &g_std_dictionary;
    return S_OK;
  }

  *dictionary = nullptr;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsDateTimeToFileTime(
  const void *datetime, FILETIME *filetime, void *error
) {
  const WS_DATETIME *dt = datetime;
  if (!dt || !filetime) {
    record_error(error, E_INVALIDARG, L"Invalid datetime conversion args.");
    return E_INVALIDARG;
  }

  if (dt->ticks < WS_EPOCH_OFFSET_1601) {
    record_error(error, E_INVALIDARG, L"DateTime precedes FILETIME epoch.");
    return E_INVALIDARG;
  }

  UINT64 rel = dt->ticks - WS_EPOCH_OFFSET_1601;
  FILETIME ft;
  ft.dwLowDateTime = (DWORD)(rel & 0xFFFFFFFFULL);
  ft.dwHighDateTime = (DWORD)(rel >> 32);
  if (dt->format == 1) {
    LocalFileTimeToFileTime(&ft, filetime);
  }
  else {
    *filetime = ft;
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsFileTimeToDateTime(
  const FILETIME *filetime, void *datetime, void *error
) {
  WS_DATETIME *dt = datetime;
  if (!filetime || !dt) {
    record_error(error, E_INVALIDARG, L"Invalid filetime conversion args.");
    return E_INVALIDARG;
  }

  UINT64 rel = ((UINT64)filetime->dwHighDateTime << 32) |
               filetime->dwLowDateTime;
  dt->ticks = rel + WS_EPOCH_OFFSET_1601;
  dt->format = 0;
  return S_OK;
}

static BOOL wcs_prefix_ci(
  const WCHAR *s, ULONG len, const WCHAR *pfx, ULONG pfx_len
) {
  if (len < pfx_len) {
    return FALSE;
  }

  for (ULONG i = 0; i < pfx_len; i++) {
    WCHAR a = s[i];
    WCHAR b = pfx[i];
    if (a >= L'A' && a <= L'Z') {
      a = (WCHAR)(a + (L'a' - L'A'));
    }

    if (b >= L'A' && b <= L'Z') {
      b = (WCHAR)(b + (L'a' - L'A'));
    }

    if (a != b) {
      return FALSE;
    }
  }

  return TRUE;
}

static USHORT default_port_for_scheme(DWORD scheme)
{
  switch (scheme) {
    case 0: return 80;
    case 1: return 443;
    case 2: return 808;
    default: return 0;
  }
}

static const WCHAR *scheme_name_w(DWORD scheme, ULONG *out_len)
{
  switch (scheme) {
    case 0: *out_len = 4; return L"http";
    case 1: *out_len = 5; return L"https";
    case 2: *out_len = 7; return L"net.tcp";
    case 3: *out_len = 8; return L"soap.udp";
    case 4: *out_len = 8; return L"net.pipe";
    default: *out_len = 0; return nullptr;
  }
}

static ULONG collapse_url_path(const WCHAR *in, ULONG len, WCHAR *out)
{
  ULONG seg_starts[64];
  ULONG seg_lens[64];
  ULONG nseg = 0;
  BOOL leading_slash = (len > 0 && in[0] == L'/');
  BOOL trailing_slash = (len > 0 && in[len - 1] == L'/');
  ULONG i = leading_slash ? 1 : 0;

  while (i < len) {
    ULONG s = i;
    while (i < len && in[i] != L'/') {
      i++;
    }

    ULONG sl = i - s;
    if (i < len && in[i] == L'/') {
      i++;
    }

    if (sl == 0 || (sl == 1 && in[s] == L'.')) {
      continue;
    }

    if (sl == 2 && in[s] == L'.' && in[s + 1] == L'.') {
      if (nseg > 0) {
        nseg--;
      }

      continue;
    }

    if (nseg < 64) {
      seg_starts[nseg] = s;
      seg_lens[nseg] = sl;
      nseg++;
    }
  }

  ULONG p = 0;
  if (leading_slash) {
    out[p++] = L'/';
  }

  for (ULONG k = 0; k < nseg; k++) {
    if (k > 0) {
      out[p++] = L'/';
    }

    memcpy(out + p, in + seg_starts[k], seg_lens[k] * sizeof(WCHAR));
    p += seg_lens[k];
  }

  if (trailing_slash && p > 0 && out[p - 1] != L'/') {
    out[p++] = L'/';
  }

  return p;
}

WS_EXPORT HRESULT WINAPI WsDecodeUrl(
  const void *url_str, ULONG flags, void *heap, void **out_url, void *error
) {
  const WS_STRING *src = url_str;
  WS_HEAP_OBJECT *hp = heap;
  if (!src || !src->chars || !src->length ||
      !hp || hp->Magic != HEAP_MAGIC || !out_url) {
    record_error(error, E_INVALIDARG, L"Invalid WsDecodeUrl arguments.");
    return E_INVALIDARG;
  }

  const WCHAR *s = src->chars;
  ULONG len = src->length;
  DWORD scheme = 0;
  ULONG pos = 0;
  if (wcs_prefix_ci(s, len, L"http://", 7)) {
    scheme = 0;
    pos = 7;
  }
  else if (wcs_prefix_ci(s, len, L"https://", 8)) {
    scheme = 1;
    pos = 8;
  }
  else if (wcs_prefix_ci(s, len, L"net.tcp://", 10)) {
    scheme = 2;
    pos = 10;
  }
  else if (wcs_prefix_ci(s, len, L"soap.udp://", 11)) {
    scheme = 3;
    pos = 11;
  }
  else if (wcs_prefix_ci(s, len, L"net.pipe://", 11)) {
    scheme = 4;
    pos = 11;
  }
  else {
    record_error(error, WS_E_INVALID_ENDPOINT_URL, L"Unsupported URL scheme.");
    return WS_E_INVALID_ENDPOINT_URL;
  }

  WS_GENERIC_URL *u = nullptr;
  HRESULT hr = heap_alloc_raw(hp, sizeof(*u), (void **)&u, error);
  if (FAILED(hr)) {
    return hr;
  }

  BOOL zt = (flags & WS_URL_FLAGS_ZERO_TERMINATE) != 0;
  u->url.scheme = scheme;
  u->port = default_port_for_scheme(scheme);

  ULONG host_start = pos;
  ULONG host_end = pos;
  if (pos < len && s[pos] == L'[') {
    while (pos < len && s[pos] != L']') {
      pos++;
    }

    if (pos >= len) {
      return WS_E_INVALID_ENDPOINT_URL;
    }

    pos++;
    host_end = pos;
  }
  else {
    while (pos < len && s[pos] != L':' && s[pos] != L'/' &&
           s[pos] != L'?' && s[pos] != L'#') {
      pos++;
    }

    host_end = pos;
  }

  if (host_end == host_start) {
    return WS_E_INVALID_ENDPOINT_URL;
  }

  u->host.length = host_end - host_start;
  u->host.chars = heap_dup_wstr(hp, s + host_start, u->host.length, zt);

  if (pos < len && s[pos] == L':') {
    pos++;
    ULONG pstart = pos;
    ULONG port_val = 0;
    while (pos < len && s[pos] >= L'0' && s[pos] <= L'9') {
      port_val = port_val * 10 + (ULONG)(s[pos++] - L'0');
      if (port_val > 65535) {
        return WS_E_INVALID_ENDPOINT_URL;
      }
    }

    if (pos > pstart) {
      u->port = (USHORT)port_val;
      u->portAsString.length = pos - pstart;
      u->portAsString.chars = heap_dup_wstr(
        hp, s + pstart, u->portAsString.length, zt
      );
    }
  }

  ULONG path_start = pos;
  while (pos < len && s[pos] != L'?' && s[pos] != L'#') {
    pos++;
  }

  ULONG path_len = pos - path_start;
  if (path_len > 0) {
    if (flags & WS_URL_FLAGS_NO_PATH_COLLAPSE) {
      u->path.length = path_len;
      u->path.chars = heap_dup_wstr(hp, s + path_start, path_len, zt);
    }
    else {
      WCHAR stack_p[260];
      WCHAR *tmp = path_len < 260
        ? stack_p
        : HeapAlloc(GetProcessHeap(), 0, (path_len + 1) * sizeof(WCHAR));
      if (!tmp) {
        return E_OUTOFMEMORY;
      }

      ULONG clen = collapse_url_path(s + path_start, path_len, tmp);
      u->path.length = clen;
      u->path.chars = heap_dup_wstr(hp, tmp, clen, zt);
      if (tmp != stack_p) {
        HeapFree(GetProcessHeap(), 0, tmp);
      }
    }
  }

  if (pos < len && s[pos] == L'?') {
    pos++;
    ULONG qstart = pos;
    while (pos < len && s[pos] != L'#') {
      pos++;
    }

    u->query.length = pos - qstart;
    u->query.chars = heap_dup_wstr(hp, s + qstart, u->query.length, zt);
  }

  if (pos < len && s[pos] == L'#') {
    pos++;
    u->fragment.length = len - pos;
    u->fragment.chars = heap_dup_wstr(hp, s + pos, u->fragment.length, zt);
  }

  *out_url = u;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsEncodeUrl(
  const void *url_in, ULONG flags, void *heap, void *out_str, void *error
) {
  const WS_GENERIC_URL *u = url_in;
  WS_HEAP_OBJECT *hp = heap;
  WS_STRING *out = out_str;
  if (!u || !hp || hp->Magic != HEAP_MAGIC || !out) {
    record_error(error, E_INVALIDARG, L"Invalid WsEncodeUrl arguments.");
    return E_INVALIDARG;
  }

  ULONG slen = 0;
  const WCHAR *sname = scheme_name_w(u->url.scheme, &slen);
  if (!sname) {
    return WS_E_INVALID_ENDPOINT_URL;
  }

  WCHAR port_buf[16];
  ULONG port_len = 0;
  USHORT def_port = default_port_for_scheme(u->url.scheme);
  if (u->portAsString.length && u->portAsString.chars) {
    port_len = u->portAsString.length;
  }
  else if (u->port && u->port != def_port) {
    char ptmp[16];
    ULONG pn = fmt_u64(u->port, ptmp);
    for (ULONG i = 0; i < pn; i++) {
      port_buf[i] = (WCHAR)ptmp[i];
    }

    port_len = pn;
  }

  ULONG total = slen + 3 + u->host.length +
                (port_len ? (1 + port_len) : 0) +
                u->path.length +
                (u->query.length ? (1 + u->query.length) : 0) +
                (u->fragment.length ? (1 + u->fragment.length) : 0);
  BOOL zt = (flags & WS_URL_FLAGS_ZERO_TERMINATE) != 0;
  WCHAR *buf = heap_dup_wstr(hp, nullptr, total, zt);
  if (!buf) {
    return E_OUTOFMEMORY;
  }

  ULONG p = 0;
  memcpy(buf + p, sname, slen * sizeof(WCHAR));
  p += slen;
  buf[p++] = L':';
  buf[p++] = L'/';
  buf[p++] = L'/';
  if (u->host.length && u->host.chars) {
    memcpy(buf + p, u->host.chars, u->host.length * sizeof(WCHAR));
    p += u->host.length;
  }

  if (port_len) {
    buf[p++] = L':';
    const WCHAR *ps = (u->portAsString.length && u->portAsString.chars)
      ? u->portAsString.chars
      : port_buf;
    memcpy(buf + p, ps, port_len * sizeof(WCHAR));
    p += port_len;
  }

  if (u->path.length && u->path.chars) {
    memcpy(buf + p, u->path.chars, u->path.length * sizeof(WCHAR));
    p += u->path.length;
  }

  if (u->query.length && u->query.chars) {
    buf[p++] = L'?';
    memcpy(buf + p, u->query.chars, u->query.length * sizeof(WCHAR));
    p += u->query.length;
  }

  if (u->fragment.length && u->fragment.chars) {
    buf[p++] = L'#';
    memcpy(buf + p, u->fragment.chars, u->fragment.length * sizeof(WCHAR));
    p += u->fragment.length;
  }

  if (zt) {
    buf[p] = 0;
  }

  out->chars = buf;
  out->length = p;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCombineUrl(
  const void *base_in, const void *rel_in, ULONG flags,
  void *heap, void *out_str, void *error
) {
  const WS_STRING *base = base_in;
  const WS_STRING *rel = rel_in;
  WS_HEAP_OBJECT *hp = heap;
  WS_STRING *out = out_str;
  if (!base || !rel || !hp || hp->Magic != HEAP_MAGIC || !out) {
    record_error(error, E_INVALIDARG, L"Invalid WsCombineUrl arguments.");
    return E_INVALIDARG;
  }

  BOOL zt = (flags & WS_URL_FLAGS_ZERO_TERMINATE) != 0;
  if (rel->length >= 7 &&
      (wcs_prefix_ci(rel->chars, rel->length, L"http://", 7) ||
       wcs_prefix_ci(rel->chars, rel->length, L"https://", 8) ||
       wcs_prefix_ci(rel->chars, rel->length, L"net.tcp://", 10) ||
       wcs_prefix_ci(rel->chars, rel->length, L"soap.udp://", 11) ||
       wcs_prefix_ci(rel->chars, rel->length, L"net.pipe://", 11))) {
    out->length = rel->length;
    out->chars = heap_dup_wstr(hp, rel->chars, rel->length, zt);
    return out->chars ? S_OK : E_OUTOFMEMORY;
  }

  void *decoded_ptr = nullptr;
  HRESULT hr = WsDecodeUrl(base, 0, hp, &decoded_ptr, error);
  if (FAILED(hr)) {
    return hr;
  }

  WS_GENERIC_URL *u = decoded_ptr;
  if (rel->length && rel->chars[0] == L'/') {
    u->path.chars = rel->chars;
    u->path.length = rel->length;
    u->query.chars = nullptr;
    u->query.length = 0;
    u->fragment.chars = nullptr;
    u->fragment.length = 0;
  }
  else if (rel->length) {
    ULONG bplen = u->path.length;
    while (bplen > 0 && u->path.chars[bplen - 1] != L'/') {
      bplen--;
    }

    ULONG nlen = bplen + (bplen == 0 ? 1 : 0) + rel->length;
    WCHAR *comb = heap_dup_wstr(hp, nullptr, nlen, TRUE);
    if (!comb) {
      return E_OUTOFMEMORY;
    }

    ULONG p = 0;
    if (bplen > 0) {
      memcpy(comb, u->path.chars, bplen * sizeof(WCHAR));
      p = bplen;
    }
    else {
      comb[p++] = L'/';
    }

    memcpy(comb + p, rel->chars, rel->length * sizeof(WCHAR));
    p += rel->length;
    if (!(flags & WS_URL_FLAGS_NO_PATH_COLLAPSE)) {
      WCHAR *col = heap_dup_wstr(hp, nullptr, p, TRUE);
      if (col) {
        p = collapse_url_path(comb, p, col);
        comb = col;
      }
    }

    u->path.chars = comb;
    u->path.length = p;
    u->query.chars = nullptr;
    u->query.length = 0;
    u->fragment.chars = nullptr;
    u->fragment.length = 0;
  }

  return WsEncodeUrl(u, flags, hp, out, error);
}

/* ===== XML Buffer, DOM & XML 1.0 Parser ===== */

static WS_DOM_NODE *dom_alloc_node(WS_XML_BUFFER_OBJECT *buf, DWORD node_type)
{
  WS_DOM_NODE *n = nullptr;
  if (FAILED(heap_alloc_raw(buf->Heap, sizeof(*n), (void **)&n, nullptr))) {
    return nullptr;
  }

  n->Pub.Base.nodeType = node_type;
  return n;
}

static void dom_insert_before(WS_DOM_NODE *ref, WS_DOM_NODE *node)
{
  node->Next = ref;
  node->Prev = ref->Prev;
  if (ref->Prev) {
    ref->Prev->Next = node;
  }

  ref->Prev = node;
}

static HRESULT xmlbuf_create_internal(
  WS_HEAP_OBJECT *hp, WS_XML_BUFFER_OBJECT **out, void *error
) {
  if (!hp || hp->Magic != HEAP_MAGIC || !out) {
    record_error(error, E_INVALIDARG, L"Invalid XML buffer creation args.");
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = nullptr;
  HRESULT hr = heap_alloc_raw(hp, sizeof(*buf), (void **)&buf, error);
  if (FAILED(hr)) {
    return hr;
  }

  buf->Magic = XMLBUF_MAGIC;
  buf->Heap = hp;
  buf->Bof = dom_alloc_node(buf, WS_XML_NODE_TYPE_BOF);
  buf->Eof = dom_alloc_node(buf, WS_XML_NODE_TYPE_EOF);
  if (!buf->Bof || !buf->Eof) {
    return E_OUTOFMEMORY;
  }

  buf->Bof->Next = buf->Eof;
  buf->Eof->Prev = buf->Bof;
  *out = buf;
  return S_OK;
}

static HRESULT decode_xml_entities(
  const BYTE *src, ULONG len, WS_DYN_BUF *out
) {
  ULONG i = 0;
  while (i < len) {
    if (src[i] == '&') {
      ULONG semi = i + 1;
      while (semi < len && src[semi] != ';' && semi - i < 16) {
        semi++;
      }

      if (semi < len && src[semi] == ';') {
        ULONG elen = semi - i - 1;
        const BYTE *ent = src + i + 1;
        if (elen == 3 && memcmp(ent, "amp", 3) == 0) {
          dyn_append_byte(out, '&');
        }
        else if (elen == 2 && memcmp(ent, "lt", 2) == 0) {
          dyn_append_byte(out, '<');
        }
        else if (elen == 2 && memcmp(ent, "gt", 2) == 0) {
          dyn_append_byte(out, '>');
        }
        else if (elen == 4 && memcmp(ent, "quot", 4) == 0) {
          dyn_append_byte(out, '"');
        }
        else if (elen == 4 && memcmp(ent, "apos", 4) == 0) {
          dyn_append_byte(out, '\'');
        }
        else if (elen >= 2 && ent[0] == '#') {
          UINT32 cp = 0;
          if (ent[1] == 'x' || ent[1] == 'X') {
            for (ULONG k = 2; k < elen; k++) {
              int hv = hex_val(ent[k]);
              if (hv >= 0) {
                cp = (cp << 4) | (UINT32)hv;
              }
            }
          }
          else {
            for (ULONG k = 1; k < elen; k++) {
              if (ent[k] >= '0' && ent[k] <= '9') {
                cp = cp * 10 + (UINT32)(ent[k] - '0');
              }
            }
          }

          WCHAR wc = (WCHAR)cp;
          BYTE u8[4];
          ULONG u8n = utf16_to_utf8_buf(&wc, 1, u8, 4);
          dyn_append(out, u8, u8n);
        }
        else {
          dyn_append(out, src + i, semi - i + 1);
        }

        i = semi + 1;
        continue;
      }
    }

    HRESULT hr = dyn_append_byte(out, src[i++]);
    if (FAILED(hr)) {
      return hr;
    }
  }

  return S_OK;
}

static const WS_XML_STRING *resolve_ns_stack(
  const WS_NS_ENTRY *stack, ULONG count, const WS_XML_STRING *prefix
) {
  static WS_XML_STRING xml_ns = {
    36, (BYTE *)"http://www.w3.org/XML/1998/namespace", nullptr, 0
  };
  static WS_XML_STRING empty_ns = { 0, (BYTE *)"", nullptr, 0 };

  if (prefix && xml_str_eq_lit(prefix, "xml")) {
    return &xml_ns;
  }

  for (ULONG i = count; i > 0; i--) {
    if (xml_str_eq_raw(&stack[i - 1].Prefix, prefix)) {
      return &stack[i - 1].Ns;
    }
  }

  return &empty_ns;
}

static HRESULT parse_xml_into_buffer(
  const BYTE *raw, ULONG raw_len, DWORD charset,
  ULONG max_depth, ULONG max_attrs,
  WS_XML_BUFFER_OBJECT *buf, void *error
) {
  WS_DYN_BUF u8_conv = { 0 };
  const BYTE *src = raw;
  ULONG len = raw_len;

  if (charset == WS_CHARSET_AUTO) {
    if (len >= 3 && src[0] == 0xEF && src[1] == 0xBB && src[2] == 0xBF) {
      src += 3;
      len -= 3;
      charset = WS_CHARSET_UTF8;
    }
    else if (len >= 2 && src[0] == 0xFF && src[1] == 0xFE) {
      src += 2;
      len -= 2;
      charset = WS_CHARSET_UTF16LE;
    }
    else if (len >= 2 && src[0] == 0xFE && src[1] == 0xFF) {
      src += 2;
      len -= 2;
      charset = WS_CHARSET_UTF16BE;
    }
    else {
      charset = WS_CHARSET_UTF8;
    }
  }

  if (charset == WS_CHARSET_UTF16LE || charset == WS_CHARSET_UTF16BE) {
    ULONG wlen = len / 2;
    WCHAR *wbuf = HeapAlloc(GetProcessHeap(), 0, (wlen + 1) * sizeof(WCHAR));
    if (!wbuf) {
      return E_OUTOFMEMORY;
    }

    for (ULONG i = 0; i < wlen; i++) {
      if (charset == WS_CHARSET_UTF16LE) {
        wbuf[i] = (WCHAR)((USHORT)src[i * 2] | ((USHORT)src[i * 2 + 1] << 8));
      }
      else {
        wbuf[i] = (WCHAR)(((USHORT)src[i * 2] << 8) | (USHORT)src[i * 2 + 1]);
      }
    }

    ULONG u8len = utf16_to_utf8_buf(wbuf, wlen, nullptr, 0);
    HRESULT hr = dyn_reserve(&u8_conv, u8len + 1);
    if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, wbuf);
      return hr;
    }

    u8_conv.Len = utf16_to_utf8_buf(wbuf, wlen, u8_conv.Data, u8len);
    HeapFree(GetProcessHeap(), 0, wbuf);
    src = u8_conv.Data;
    len = u8_conv.Len;
  }

  WS_DOM_NODE *elem_stack[WS_MAX_DEPTH_DEFAULT];
  WS_NS_ENTRY ns_stack[WS_MAX_NS_STACK];
  ULONG depth = 0;
  ULONG ns_count = 0;
  ULONG pos = 0;
  ULONG row = 1;
  ULONG col = 1;
  HRESULT hr = S_OK;

  while (pos < len) {
    if (src[pos] == '<') {
      if (pos + 4 <= len && memcmp(src + pos, "<!--", 4) == 0) {
        pos += 4;
        ULONG cstart = pos;
        while (pos + 3 <= len && memcmp(src + pos, "-->", 3) != 0) {
          if (src[pos] == '\n') {
            row++;
            col = 1;
          }
          else {
            col++;
          }

          pos++;
        }

        if (pos + 3 > len) {
          hr = WS_E_INVALID_FORMAT;
          break;
        }

        WS_DOM_NODE *cn = dom_alloc_node(buf, WS_XML_NODE_TYPE_COMMENT);
        if (!cn) {
          hr = E_OUTOFMEMORY;
          break;
        }

        WS_XML_STRING *cs = heap_dup_xml_str(
          buf->Heap, src + cstart, pos - cstart
        );
        if (!cs) {
          hr = E_OUTOFMEMORY;
          break;
        }

        cn->Pub.Comment.value = *cs;
        cn->Parent = depth ? elem_stack[depth - 1] : nullptr;
        cn->Depth = depth;
        cn->Row = row;
        cn->Col = col;
        dom_insert_before(buf->Eof, cn);
        pos += 3;
      }
      else if (pos + 9 <= len && memcmp(src + pos, "<![CDATA[", 9) == 0) {
        pos += 9;
        ULONG cstart = pos;
        while (pos + 3 <= len && memcmp(src + pos, "]]>", 3) != 0) {
          pos++;
        }

        if (pos + 3 > len) {
          hr = WS_E_INVALID_FORMAT;
          break;
        }

        WS_DOM_NODE *cd = dom_alloc_node(buf, WS_XML_NODE_TYPE_CDATA);
        WS_DOM_NODE *tn = dom_alloc_node(buf, WS_XML_NODE_TYPE_TEXT);
        WS_DOM_NODE *ec = dom_alloc_node(buf, WS_XML_NODE_TYPE_END_CDATA);
        WS_XML_UTF8_TEXT *ut = nullptr;
        if (!cd || !tn || !ec ||
            FAILED(heap_alloc_raw(
              buf->Heap, sizeof(*ut), (void **)&ut, error
            ))) {
          hr = E_OUTOFMEMORY;
          break;
        }

        ut->text.textType = WS_XML_TEXT_TYPE_UTF8;
        WS_XML_STRING *cs = heap_dup_xml_str(
          buf->Heap, src + cstart, pos - cstart
        );
        if (!cs) {
          hr = E_OUTOFMEMORY;
          break;
        }

        ut->value = *cs;
        tn->Pub.Text.text = &ut->text;
        WS_DOM_NODE *par = depth ? elem_stack[depth - 1] : nullptr;
        cd->Parent = par;
        tn->Parent = par;
        ec->Parent = par;
        cd->Depth = depth;
        tn->Depth = depth;
        ec->Depth = depth;
        dom_insert_before(buf->Eof, cd);
        dom_insert_before(buf->Eof, tn);
        dom_insert_before(buf->Eof, ec);
        pos += 3;
      }
      else if (pos + 2 <= len && src[pos + 1] == '?') {
        pos += 2;
        while (pos + 2 <= len && !(src[pos] == '?' && src[pos + 1] == '>')) {
          pos++;
        }

        if (pos + 2 > len) {
          hr = WS_E_INVALID_FORMAT;
          break;
        }

        pos += 2;
      }
      else if (pos + 2 <= len && src[pos + 1] == '/') {
        pos += 2;
        while (pos < len && src[pos] != '>') {
          pos++;
        }

        if (pos >= len || depth == 0) {
          hr = WS_E_INVALID_FORMAT;
          break;
        }

        pos++;
        depth--;
        WS_DOM_NODE *open_el = elem_stack[depth];
        WS_DOM_NODE *en = dom_alloc_node(buf, WS_XML_NODE_TYPE_END_ELEMENT);
        if (!en) {
          hr = E_OUTOFMEMORY;
          break;
        }

        en->Parent = open_el->Parent;
        en->Depth = depth;
        en->Row = row;
        en->Col = col;
        open_el->EndNode = en;
        dom_insert_before(buf->Eof, en);
        while (ns_count > 0 && ns_stack[ns_count - 1].Depth > depth) {
          ns_count--;
        }
      }
      else {
        pos++;
        if (depth >= max_depth || depth >= WS_MAX_DEPTH_DEFAULT) {
          hr = WS_E_QUOTA_EXCEEDED;
          break;
        }

        ULONG nstart = pos;
        ULONG colon = 0xFFFFFFFFu;
        while (pos < len && !is_xml_ws_byte(src[pos]) &&
               src[pos] != '>' && src[pos] != '/') {
          if (src[pos] == ':' && colon == 0xFFFFFFFFu) {
            colon = pos;
          }

          pos++;
        }

        if (pos == nstart) {
          hr = WS_E_INVALID_FORMAT;
          break;
        }

        WS_XML_STRING *epfx = nullptr;
        WS_XML_STRING *eloc = nullptr;
        if (colon != 0xFFFFFFFFu) {
          epfx = heap_dup_xml_str(buf->Heap, src + nstart, colon - nstart);
          eloc = heap_dup_xml_str(buf->Heap, src + colon + 1, pos - colon - 1);
        }
        else {
          epfx = heap_dup_xml_str(buf->Heap, (const BYTE *)"", 0);
          eloc = heap_dup_xml_str(buf->Heap, src + nstart, pos - nstart);
        }

        WS_XML_ATTRIBUTE *tmp_attrs[WS_MAX_ATTRS_DEFAULT];
        ULONG nattrs = 0;
        BOOL self_close = FALSE;

        while (pos < len) {
          while (pos < len && is_xml_ws_byte(src[pos])) {
            if (src[pos] == '\n') {
              row++;
              col = 1;
            }
            else {
              col++;
            }

            pos++;
          }

          if (pos >= len) {
            hr = WS_E_INVALID_FORMAT;
            break;
          }

          if (src[pos] == '>') {
            pos++;
            break;
          }

          if (src[pos] == '/' && pos + 1 < len && src[pos + 1] == '>') {
            self_close = TRUE;
            pos += 2;
            break;
          }

          ULONG astart = pos;
          ULONG acolon = 0xFFFFFFFFu;
          while (pos < len && !is_xml_ws_byte(src[pos]) &&
                 src[pos] != '=' && src[pos] != '>' && src[pos] != '/') {
            if (src[pos] == ':' && acolon == 0xFFFFFFFFu) {
              acolon = pos;
            }

            pos++;
          }

          ULONG aend = pos;
          while (pos < len && is_xml_ws_byte(src[pos])) {
            pos++;
          }

          if (pos >= len || src[pos] != '=') {
            hr = WS_E_INVALID_FORMAT;
            break;
          }

          pos++;
          while (pos < len && is_xml_ws_byte(src[pos])) {
            pos++;
          }

          if (pos >= len || (src[pos] != '"' && src[pos] != '\'')) {
            hr = WS_E_INVALID_FORMAT;
            break;
          }

          BYTE q = src[pos++];
          ULONG vstart = pos;
          while (pos < len && src[pos] != q) {
            pos++;
          }

          if (pos >= len) {
            hr = WS_E_INVALID_FORMAT;
            break;
          }

          ULONG vend = pos++;
          WS_DYN_BUF aval = { 0 };
          decode_xml_entities(src + vstart, vend - vstart, &aval);

          WS_XML_ATTRIBUTE *at = nullptr;
          WS_XML_UTF8_TEXT *avt = nullptr;
          if (FAILED(heap_alloc_raw(
                buf->Heap, sizeof(*at), (void **)&at, error
              )) ||
              FAILED(heap_alloc_raw(
                buf->Heap, sizeof(*avt), (void **)&avt, error
              ))) {
            dyn_free(&aval);
            hr = E_OUTOFMEMORY;
            break;
          }

          at->singleQuote = (q == '\'') ? 1 : 0;
          WS_XML_STRING *avs = heap_dup_xml_str(buf->Heap, aval.Data, aval.Len);
          dyn_free(&aval);
          avt->text.textType = WS_XML_TEXT_TYPE_UTF8;
          if (avs) {
            avt->value = *avs;
          }

          at->value = &avt->text;
          if (acolon != 0xFFFFFFFFu) {
            at->prefix = heap_dup_xml_str(
              buf->Heap, src + astart, acolon - astart
            );
            at->localName = heap_dup_xml_str(
              buf->Heap, src + acolon + 1, aend - acolon - 1
            );
            if (xml_str_eq_lit(at->prefix, "xmlns")) {
              at->isXmlNs = 1;
              if (ns_count < WS_MAX_NS_STACK && avs) {
                ns_stack[ns_count].Prefix = *at->localName;
                ns_stack[ns_count].Ns = *avs;
                ns_stack[ns_count].Depth = depth + 1;
                ns_count++;
              }
            }
          }
          else {
            at->prefix = heap_dup_xml_str(buf->Heap, (const BYTE *)"", 0);
            at->localName = heap_dup_xml_str(
              buf->Heap, src + astart, aend - astart
            );
            if (xml_str_eq_lit(at->localName, "xmlns")) {
              at->isXmlNs = 1;
              if (ns_count < WS_MAX_NS_STACK && avs) {
                ns_stack[ns_count].Prefix.bytes = (BYTE *)"";
                ns_stack[ns_count].Prefix.length = 0;
                ns_stack[ns_count].Ns = *avs;
                ns_stack[ns_count].Depth = depth + 1;
                ns_count++;
              }
            }
          }

          if (nattrs < max_attrs && nattrs < WS_MAX_ATTRS_DEFAULT) {
            tmp_attrs[nattrs++] = at;
          }
        }

        if (FAILED(hr)) {
          break;
        }

        for (ULONG k = 0; k < nattrs; k++) {
          if (tmp_attrs[k]->isXmlNs) {
            tmp_attrs[k]->ns = heap_dup_xml_str(buf->Heap, (const BYTE *)"", 0);
          }
          else if (tmp_attrs[k]->prefix && tmp_attrs[k]->prefix->length) {
            const WS_XML_STRING *rns = resolve_ns_stack(
              ns_stack, ns_count, tmp_attrs[k]->prefix
            );
            tmp_attrs[k]->ns = heap_dup_xml_str(
              buf->Heap, rns->bytes, rns->length
            );
          }
          else {
            tmp_attrs[k]->ns = heap_dup_xml_str(buf->Heap, (const BYTE *)"", 0);
          }
        }

        const WS_XML_STRING *ens = resolve_ns_stack(ns_stack, ns_count, epfx);
        WS_DOM_NODE *el = dom_alloc_node(buf, WS_XML_NODE_TYPE_ELEMENT);
        if (!el) {
          hr = E_OUTOFMEMORY;
          break;
        }

        el->Pub.Elem.prefix = epfx;
        el->Pub.Elem.localName = eloc;
        el->Pub.Elem.ns = heap_dup_xml_str(buf->Heap, ens->bytes, ens->length);
        el->Pub.Elem.attributeCount = nattrs;
        el->Pub.Elem.isEmpty = self_close;
        if (nattrs) {
          WS_XML_ATTRIBUTE **arr = nullptr;
          if (FAILED(heap_alloc_raw(
            buf->Heap, nattrs * sizeof(void *), (void **)&arr, error
          ))) {
            hr = E_OUTOFMEMORY;
            break;
          }

          memcpy(arr, tmp_attrs, nattrs * sizeof(void *));
          el->Pub.Elem.attributes = arr;
        }

        el->Parent = depth ? elem_stack[depth - 1] : nullptr;
        el->Depth = depth;
        el->Row = row;
        el->Col = col;
        dom_insert_before(buf->Eof, el);

        if (self_close) {
          WS_DOM_NODE *en = dom_alloc_node(buf, WS_XML_NODE_TYPE_END_ELEMENT);
          if (!en) {
            hr = E_OUTOFMEMORY;
            break;
          }

          en->Parent = el->Parent;
          en->Depth = depth;
          el->EndNode = en;
          dom_insert_before(buf->Eof, en);
          while (ns_count > 0 && ns_stack[ns_count - 1].Depth > depth) {
            ns_count--;
          }
        }
        else {
          elem_stack[depth++] = el;
        }
      }
    }
    else {
      ULONG tstart = pos;
      while (pos < len && src[pos] != '<') {
        if (src[pos] == '\n') {
          row++;
          col = 1;
        }
        else {
          col++;
        }

        pos++;
      }

      WS_DYN_BUF tdec = { 0 };
      decode_xml_entities(src + tstart, pos - tstart, &tdec);
      BOOL all_ws = TRUE;
      for (ULONG k = 0; k < tdec.Len; k++) {
        if (!is_xml_ws_byte(tdec.Data[k])) {
          all_ws = FALSE;
          break;
        }
      }

      if (tdec.Len > 0 && (depth > 0 || !all_ws)) {
        WS_DOM_NODE *tn = dom_alloc_node(buf, WS_XML_NODE_TYPE_TEXT);
        WS_XML_UTF8_TEXT *ut = nullptr;
        if (tn &&
            SUCCEEDED(heap_alloc_raw(
              buf->Heap, sizeof(*ut), (void **)&ut, error
            ))) {
          ut->text.textType = WS_XML_TEXT_TYPE_UTF8;
          WS_XML_STRING *ts = heap_dup_xml_str(buf->Heap, tdec.Data, tdec.Len);
          if (ts) {
            ut->value = *ts;
          }

          tn->Pub.Text.text = &ut->text;
          tn->Parent = depth ? elem_stack[depth - 1] : nullptr;
          tn->Depth = depth;
          tn->Row = row;
          tn->Col = col;
          dom_insert_before(buf->Eof, tn);
        }
      }

      dyn_free(&tdec);
    }
  }

  dyn_free(&u8_conv);
  if (FAILED(hr)) {
    record_error(error, hr, L"Failed to parse XML input.");
  }

  return hr;
}

static HRESULT xml_text_to_utf8(const WS_XML_TEXT *text, WS_DYN_BUF *out)
{
  if (!text) {
    return S_OK;
  }

  char num[128];
  ULONG n = 0;
  switch (text->textType) {
    case WS_XML_TEXT_TYPE_UTF8:
      {
        const WS_XML_UTF8_TEXT *t = (const WS_XML_UTF8_TEXT *)text;
        return dyn_append(out, t->value.bytes, t->value.length);
      }

    case WS_XML_TEXT_TYPE_UTF16:
      {
        const WS_XML_UTF16_TEXT *t = (const WS_XML_UTF16_TEXT *)text;
        ULONG wlen = t->byteCount / 2;
        ULONG need = utf16_to_utf8_buf(
          (const WCHAR *)t->bytes, wlen, nullptr, 0
        );
        HRESULT hr = dyn_reserve(out, need);
        if (FAILED(hr)) {
          return hr;
        }

        out->Len += utf16_to_utf8_buf(
          (const WCHAR *)t->bytes, wlen, out->Data + out->Len, need
        );
        return S_OK;
      }

    case WS_XML_TEXT_TYPE_BASE64:
      {
        const WS_XML_BASE64_TEXT *t = (const WS_XML_BASE64_TEXT *)text;
        return base64_encode(t->bytes, t->length, out);
      }

    case WS_XML_TEXT_TYPE_BOOL:
      {
        const WS_XML_BOOL_TEXT *t = (const WS_XML_BOOL_TEXT *)text;
        return dyn_append_str(out, t->value ? "true" : "false");
      }

    case WS_XML_TEXT_TYPE_INT32:
      n = fmt_i64(((const WS_XML_INT32_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_INT64:
      n = fmt_i64(((const WS_XML_INT64_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_UINT64:
      n = fmt_u64(((const WS_XML_UINT64_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_FLOAT:
      n = fmt_double(((const WS_XML_FLOAT_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_DOUBLE:
      n = fmt_double(((const WS_XML_DOUBLE_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_GUID:
    case WS_XML_TEXT_TYPE_UNIQUE_ID:
      if (text->textType == WS_XML_TEXT_TYPE_UNIQUE_ID) {
        dyn_append_str(out, "urn:uuid:");
      }

      n = fmt_guid(&((const WS_XML_GUID_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_DATETIME:
      n = fmt_datetime(&((const WS_XML_DATETIME_TEXT *)text)->value, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_TIMESPAN:
      n = fmt_i64(((const WS_XML_TIMESPAN_TEXT *)text)->value.ticks, num);
      return dyn_append(out, num, n);

    case WS_XML_TEXT_TYPE_DECIMAL:
      {
        const WS_XML_DECIMAL_TEXT *d = (const WS_XML_DECIMAL_TEXT *)text;
        if (d->value.sign & 0x80u) {
          dyn_append_byte(out, '-');
        }

        n = fmt_u64(d->value.Lo64, num);
        if (d->value.scale && d->value.scale < n) {
          dyn_append(out, num, n - d->value.scale);
          dyn_append_byte(out, '.');
          return dyn_append(out, num + n - d->value.scale, d->value.scale);
        }

        return dyn_append(out, num, n);
      }

    case WS_XML_TEXT_TYPE_QNAME:
      {
        const WS_XML_QNAME_TEXT *q = (const WS_XML_QNAME_TEXT *)text;
        if (q->prefix && q->prefix->length) {
          dyn_append(out, q->prefix->bytes, q->prefix->length);
          dyn_append_byte(out, ':');
        }

        if (q->localName && q->localName->length) {
          return dyn_append(out, q->localName->bytes, q->localName->length);
        }

        return S_OK;
      }

    case WS_XML_TEXT_TYPE_LIST:
      {
        const WS_XML_LIST_TEXT *lt = (const WS_XML_LIST_TEXT *)text;
        for (ULONG i = 0; i < lt->itemCount; i++) {
          if (i > 0) {
            dyn_append_byte(out, ' ');
          }

          xml_text_to_utf8(lt->items[i], out);
        }

        return S_OK;
      }

    default:
      return WS_E_INVALID_FORMAT;
  }
}

/* ===== XML Buffer APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateXmlBuffer(
  void *heap, const void *properties, ULONG count,
  void **buffer, void *error
) {
  if (count && !properties) {
    record_error(error, E_INVALIDARG, L"Invalid XML buffer properties.");
    return E_INVALIDARG;
  }

  return xmlbuf_create_internal(heap, (WS_XML_BUFFER_OBJECT **)buffer, error);
}

WS_EXPORT HRESULT WINAPI WsRemoveNode(
  const void *node_pos, void *error
) {
  const WS_XML_NODE_POSITION *pos = node_pos;
  if (!pos || !pos->buffer || !pos->node) {
    record_error(error, E_INVALIDARG, L"Invalid node position.");
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = pos->buffer;
  WS_DOM_NODE *n = pos->node;
  if (buf->Magic != XMLBUF_MAGIC ||
      n->Pub.Base.nodeType == WS_XML_NODE_TYPE_BOF ||
      n->Pub.Base.nodeType == WS_XML_NODE_TYPE_EOF) {
    record_error(error, E_INVALIDARG, L"Cannot remove BOF/EOF node.");
    return E_INVALIDARG;
  }

  WS_DOM_NODE *end = (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
                      n->EndNode)
    ? n->EndNode
    : n;
  WS_DOM_NODE *before = n->Prev;
  WS_DOM_NODE *after = end->Next;
  if (before) {
    before->Next = after;
  }

  if (after) {
    after->Prev = before;
  }

  return S_OK;
}

/* ===== XML Reader APIs ===== */

static void apply_reader_props(
  WS_XML_READER_OBJECT *r, const WS_PROP_ENTRY *props, ULONG count
) {
  for (ULONG i = 0; i < count; i++) {
    if (!props[i].value) {
      continue;
    }

    switch (props[i].id) {
      case 0:
        if (props[i].valueSize == sizeof(ULONG)) {
          r->MaxDepth = *(const ULONG *)props[i].value;
        }
        break;

      case 1:
        if (props[i].valueSize == sizeof(BOOL)) {
          r->AllowFragment = *(const BOOL *)props[i].value;
        }
        break;

      case 2:
        if (props[i].valueSize == sizeof(ULONG)) {
          r->MaxAttributes = *(const ULONG *)props[i].value;
        }
        break;

      case 3:
        if (props[i].valueSize == sizeof(BOOL)) {
          r->ReadDeclaration = *(const BOOL *)props[i].value;
        }
        break;

      case 7:
        if (props[i].valueSize == sizeof(ULONG)) {
          r->Utf8TrimSize = *(const ULONG *)props[i].value;
        }
        break;

      case 8:
        if (props[i].valueSize == sizeof(ULONG)) {
          r->StreamBufSize = *(const ULONG *)props[i].value;
        }
        break;

      case 13:
        if (props[i].valueSize == sizeof(BOOL)) {
          r->AllowInvalidCharRefs = *(const BOOL *)props[i].value;
        }
        break;

      case 14:
        if (props[i].valueSize == sizeof(ULONG)) {
          r->MaxNamespaces = *(const ULONG *)props[i].value;
        }
        break;

      default:
        break;
    }
  }
}

WS_EXPORT HRESULT WINAPI WsCreateReader(
  const void *properties, ULONG count, void **reader, void *error
) {
  if (!reader || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateReader args.");
    return E_INVALIDARG;
  }

  WS_XML_READER_OBJECT *r = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*r)
  );
  if (!r) {
    return E_OUTOFMEMORY;
  }

  r->Magic = READER_MAGIC;
  r->MaxDepth = WS_MAX_DEPTH_DEFAULT;
  r->MaxAttributes = WS_MAX_ATTRS_DEFAULT;
  r->MaxNamespaces = WS_MAX_NS_STACK;
  r->Utf8TrimSize = 4096;
  r->StreamBufSize = 4096;
  r->CharSet = WS_CHARSET_UTF8;
  r->EmptyBof.Pub.Base.nodeType = WS_XML_NODE_TYPE_BOF;
  r->Cur = &r->EmptyBof;
  apply_reader_props(r, properties, count);
  *reader = r;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeReader(void *reader)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC) {
    return;
  }

  if (r->OwnHeap) {
    WsFreeHeap(r->OwnHeap);
  }

  dyn_free(&r->RawStream);
  r->Magic = 0;
  HeapFree(GetProcessHeap(), 0, r);
}

WS_EXPORT HRESULT WINAPI WsGetReaderProperty(
  void *reader, DWORD id, void *value, ULONG size, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !value) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetReaderProperty args.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->MaxDepth;
      return S_OK;

    case 1:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = r->AllowFragment;
      return S_OK;

    case 2:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->MaxAttributes;
      return S_OK;

    case 3:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = r->ReadDeclaration;
      return S_OK;

    case 4:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = r->CharSet;
      return S_OK;

    case 5:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->Cur ? r->Cur->Row : 1;
      return S_OK;

    case 6:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->Cur ? r->Cur->Col : 1;
      return S_OK;

    case 7:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->Utf8TrimSize;
      return S_OK;

    case 8:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->StreamBufSize;
      return S_OK;

    case 9:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = r->InAttribute;
      return S_OK;

    case 13:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = r->AllowInvalidCharRefs;
      return S_OK;

    case 14:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = r->MaxNamespaces;
      return S_OK;

    default:
      record_error(error, E_INVALIDARG, L"Unknown reader property id.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetInput(
  void *reader, const void *encoding, const void *input,
  const void *properties, ULONG count, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  const WS_XML_READER_ENCODING *enc = encoding;
  const WS_XML_READER_INPUT *inp = input;
  if (!r || r->Magic != READER_MAGIC || !enc || !inp ||
      (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetInput args.");
    return E_INVALIDARG;
  }

  apply_reader_props(r, properties, count);
  r->CharSet = WS_CHARSET_AUTO;
  if (enc->encodingType == 1) {
    r->CharSet = ((const WS_XML_READER_TEXT_ENCODING *)enc)->charSet;
  }

  if (!r->OwnHeap) {
    void *hp = nullptr;
    HRESULT hr = WsCreateHeap(0, 0, nullptr, 0, &hp, error);
    if (FAILED(hr)) {
      return hr;
    }

    r->OwnHeap = hp;
  }
  else {
    WsResetHeap(r->OwnHeap, nullptr);
  }

  dyn_free(&r->RawStream);
  r->StreamCb = nullptr;
  r->StreamState = nullptr;
  r->StreamEof = FALSE;
  r->InAttribute = FALSE;
  r->CharOffset = 0;

  WS_XML_BUFFER_OBJECT *buf = nullptr;
  HRESULT hr = xmlbuf_create_internal(r->OwnHeap, &buf, error);
  if (FAILED(hr)) {
    return hr;
  }

  if (inp->inputType == 1) {
    const WS_XML_READER_BUFFER_INPUT *bi =
      (const WS_XML_READER_BUFFER_INPUT *)inp;
    if (bi->encodedDataSize && !bi->encodedData) {
      return E_INVALIDARG;
    }

    if (bi->encodedDataSize) {
      hr = parse_xml_into_buffer(
        bi->encodedData, bi->encodedDataSize, r->CharSet,
        r->MaxDepth, r->MaxAttributes, buf, error
      );
      if (FAILED(hr)) {
        return hr;
      }
    }
  }
  else if (inp->inputType == 2) {
    const WS_XML_READER_STREAM_INPUT *si =
      (const WS_XML_READER_STREAM_INPUT *)inp;
    if (!si->readCallback) {
      return E_INVALIDARG;
    }

    r->StreamCb = si->readCallback;
    r->StreamState = si->readCallbackState;
    BYTE tmp[4096];
    for (;;) {
      ULONG got = 0;
      hr = r->StreamCb(
        r->StreamState, tmp, sizeof(tmp), &got, nullptr, error
      );
      if (FAILED(hr)) {
        return hr;
      }

      if (got == 0) {
        r->StreamEof = TRUE;
        break;
      }

      hr = dyn_append(&r->RawStream, tmp, got);
      if (FAILED(hr)) {
        return hr;
      }
    }

    if (r->RawStream.Len) {
      hr = parse_xml_into_buffer(
        r->RawStream.Data, r->RawStream.Len, r->CharSet,
        r->MaxDepth, r->MaxAttributes, buf, error
      );
      if (FAILED(hr)) {
        return hr;
      }
    }
  }
  else {
    return E_INVALIDARG;
  }

  r->Buf = buf;
  r->Cur = buf->Bof;
  r->HasInput = TRUE;
  r->OwnsBuf = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSetInputToBuffer(
  void *reader, void *xml_buffer, const void *properties,
  ULONG count, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  WS_XML_BUFFER_OBJECT *buf = xml_buffer;
  if (!r || r->Magic != READER_MAGIC || !buf || buf->Magic != XMLBUF_MAGIC ||
      (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetInputToBuffer args.");
    return E_INVALIDARG;
  }

  apply_reader_props(r, properties, count);
  r->Buf = buf;
  r->Cur = buf->Bof;
  r->InAttribute = FALSE;
  r->CharOffset = 0;
  r->HasInput = TRUE;
  r->OwnsBuf = FALSE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsFillReader(
  void *reader, ULONG min_size, const void *async_ctx, void *error
) {
  (void)min_size;
  (void)async_ctx;
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid reader handle.");
    return E_INVALIDARG;
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetReaderNode(
  void *reader, const void **node, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !node) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetReaderNode args.");
    return E_INVALIDARG;
  }

  *node = r->Cur ? (const void *)&r->Cur->Pub.Base : nullptr;
  return S_OK;
}

static void reader_canon_node(WS_XML_READER_OBJECT *r, WS_DOM_NODE *n)
{
  if (!r->CanonActive || !r->CanonCb || !n) {
    return;
  }

  WS_DYN_BUF out = { 0 };
  if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
    dyn_append_byte(&out, '<');
    if (n->Pub.Elem.prefix && n->Pub.Elem.prefix->length) {
      dyn_append(&out, n->Pub.Elem.prefix->bytes, n->Pub.Elem.prefix->length);
      dyn_append_byte(&out, ':');
    }

    if (n->Pub.Elem.localName) {
      dyn_append(
        &out, n->Pub.Elem.localName->bytes, n->Pub.Elem.localName->length
      );
    }

    for (ULONG i = 0; i < n->Pub.Elem.attributeCount; i++) {
      WS_XML_ATTRIBUTE *a = n->Pub.Elem.attributes[i];
      dyn_append_byte(&out, ' ');
      if (a->prefix && a->prefix->length) {
        dyn_append(&out, a->prefix->bytes, a->prefix->length);
        dyn_append_byte(&out, ':');
      }

      if (a->localName) {
        dyn_append(&out, a->localName->bytes, a->localName->length);
      }

      dyn_append_str(&out, "=\"");
      xml_text_to_utf8(a->value, &out);
      dyn_append_byte(&out, '"');
    }

    dyn_append_byte(&out, '>');
  }
  else if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_END_ELEMENT) {
    dyn_append_str(&out, "</>");
  }
  else if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT) {
    xml_text_to_utf8(n->Pub.Text.text, &out);
  }

  if (out.Len) {
    WS_BYTES b = { out.Len, out.Data };
    r->CanonCb(r->CanonState, &b, 1, nullptr, nullptr);
  }

  dyn_free(&out);
}

WS_EXPORT HRESULT WINAPI WsReadNode(void *reader, void *error)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Cur) {
    record_error(error, WS_E_INVALID_OPERATION, L"Reader has no input.");
    return WS_E_INVALID_OPERATION;
  }

  if (r->InAttribute) {
    r->InAttribute = FALSE;
  }

  if (r->Cur->Next) {
    r->Cur = r->Cur->Next;
    r->CharOffset = 0;
    reader_canon_node(r, r->Cur);
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSkipNode(void *reader, void *error)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Cur) {
    record_error(error, WS_E_INVALID_OPERATION, L"Reader has no input.");
    return WS_E_INVALID_OPERATION;
  }

  if (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
      r->Cur->EndNode) {
    r->Cur = r->Cur->EndNode->Next ? r->Cur->EndNode->Next : r->Cur->EndNode;
  }
  else if (r->Cur->Next) {
    r->Cur = r->Cur->Next;
  }

  r->InAttribute = FALSE;
  r->CharOffset = 0;
  return S_OK;
}

static WS_DOM_NODE *dom_move_node(
  WS_XML_BUFFER_OBJECT *buf, WS_DOM_NODE *cur, DWORD move_to
) {
  if (!buf || !cur) {
    return nullptr;
  }

  switch (move_to) {
    case WS_MOVE_TO_BOF:
      return buf->Bof;

    case WS_MOVE_TO_EOF:
      return buf->Eof;

    case WS_MOVE_TO_ROOT_ELEMENT:
      for (WS_DOM_NODE *n = buf->Bof->Next; n && n != buf->Eof; n = n->Next) {
        if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
          return n;
        }
      }
      return nullptr;

    case WS_MOVE_TO_FIRST_NODE:
      return (buf->Bof->Next && buf->Bof->Next != buf->Eof)
        ? buf->Bof->Next
        : nullptr;

    case WS_MOVE_TO_NEXT_NODE:
      return cur->Next;

    case WS_MOVE_TO_PREVIOUS_NODE:
      return cur->Prev;

    case WS_MOVE_TO_END_ELEMENT:
      if (cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
        return cur->EndNode;
      }

      if (cur->Parent) {
        return cur->Parent->EndNode;
      }
      return nullptr;

    case WS_MOVE_TO_PARENT_ELEMENT:
      return cur->Parent;

    case WS_MOVE_TO_CHILD_NODE:
      if (cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
          cur->Next && cur->Next != cur->EndNode) {
        return cur->Next;
      }
      return nullptr;

    case WS_MOVE_TO_CHILD_ELEMENT:
      if (cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
        for (WS_DOM_NODE *n = cur->Next; n && n != cur->EndNode; n = n->Next) {
          if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
              n->Parent == cur) {
            return n;
          }
        }
      }
      return nullptr;

    case WS_MOVE_TO_NEXT_ELEMENT:
      {
        WS_DOM_NODE *start =
          (cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT && cur->EndNode)
            ? cur->EndNode->Next
            : cur->Next;
        WS_DOM_NODE *par = cur->Parent;
        for (WS_DOM_NODE *n = start; n && n != buf->Eof; n = n->Next) {
          if (par && n == par->EndNode) {
            break;
          }

          if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
              n->Parent == par) {
            return n;
          }
        }
      }
      return nullptr;

    case WS_MOVE_TO_PREVIOUS_ELEMENT:
      {
        WS_DOM_NODE *par = cur->Parent;
        for (WS_DOM_NODE *n = cur->Prev; n && n != buf->Bof; n = n->Prev) {
          if (n == par) {
            break;
          }

          if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
              n->Parent == par) {
            return n;
          }
        }
      }
      return nullptr;

    default:
      return nullptr;
  }
}

WS_EXPORT HRESULT WINAPI WsMoveReader(
  void *reader, DWORD move_to, BOOL *found, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Buf) {
    record_error(error, WS_E_INVALID_OPERATION, L"Reader has no input.");
    return WS_E_INVALID_OPERATION;
  }

  WS_DOM_NODE *target = dom_move_node(r->Buf, r->Cur, move_to);
  if (target) {
    r->Cur = target;
    r->InAttribute = FALSE;
    r->CharOffset = 0;
    if (found) {
      *found = TRUE;
    }

    return S_OK;
  }

  if (found) {
    *found = FALSE;
    return S_OK;
  }

  record_error(error, WS_E_INVALID_FORMAT, L"Target XML node not found.");
  return WS_E_INVALID_FORMAT;
}

WS_EXPORT HRESULT WINAPI WsGetReaderPosition(
  void *reader, void *position, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  WS_XML_NODE_POSITION *pos = position;
  if (!r || r->Magic != READER_MAGIC || !pos || !r->Buf) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetReaderPosition args.");
    return E_INVALIDARG;
  }

  pos->buffer = r->Buf;
  pos->node = r->Cur;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSetReaderPosition(
  void *reader, const void *position, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  const WS_XML_NODE_POSITION *pos = position;
  if (!r || r->Magic != READER_MAGIC || !pos || !pos->buffer || !pos->node) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetReaderPosition args.");
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = pos->buffer;
  if (buf->Magic != XMLBUF_MAGIC) {
    return E_INVALIDARG;
  }

  r->Buf = buf;
  r->Cur = pos->node;
  r->HasInput = TRUE;
  r->InAttribute = FALSE;
  r->CharOffset = 0;
  return S_OK;
}

static BOOL is_ws_only_text_node(WS_DOM_NODE *n)
{
  if (!n || n->Pub.Base.nodeType != WS_XML_NODE_TYPE_TEXT) {
    return FALSE;
  }

  WS_DYN_BUF tmp = { 0 };
  xml_text_to_utf8(n->Pub.Text.text, &tmp);
  BOOL ws = TRUE;
  for (ULONG i = 0; i < tmp.Len; i++) {
    if (!is_xml_ws_byte(tmp.Data[i])) {
      ws = FALSE;
      break;
    }
  }

  dyn_free(&tmp);
  return ws;
}

WS_EXPORT HRESULT WINAPI WsReadToStartElement(
  void *reader, const void *local_name, const void *ns,
  BOOL *found, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Cur) {
    record_error(error, WS_E_INVALID_OPERATION, L"Reader has no input.");
    return WS_E_INVALID_OPERATION;
  }

  if (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_BOF) {
    WsReadNode(r, error);
  }

  while (r->Cur &&
         (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_COMMENT ||
          is_ws_only_text_node(r->Cur))) {
    WsReadNode(r, error);
  }

  BOOL match = FALSE;
  if (r->Cur && r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
    match = TRUE;
    if (local_name && !xml_str_eq_raw(r->Cur->Pub.Elem.localName, local_name)) {
      match = FALSE;
    }

    if (match && ns && !xml_str_eq_raw(r->Cur->Pub.Elem.ns, ns)) {
      match = FALSE;
    }
  }

  if (found) {
    *found = match;
    return S_OK;
  }

  if (!match) {
    record_error(error, WS_E_INVALID_FORMAT, L"Expected start element.");
    return WS_E_INVALID_FORMAT;
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadStartElement(void *reader, void *error)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Cur) {
    return WS_E_INVALID_OPERATION;
  }

  BOOL found = FALSE;
  HRESULT hr = WsReadToStartElement(r, nullptr, nullptr, &found, error);
  if (FAILED(hr) || !found) {
    record_error(error, WS_E_INVALID_FORMAT, L"Not at start element.");
    return WS_E_INVALID_FORMAT;
  }

  return WsReadNode(r, error);
}

WS_EXPORT HRESULT WINAPI WsReadEndElement(void *reader, void *error)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->HasInput || !r->Cur) {
    return WS_E_INVALID_OPERATION;
  }

  while (r->Cur &&
         (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_COMMENT ||
          is_ws_only_text_node(r->Cur))) {
    WsReadNode(r, error);
  }

  if (!r->Cur || r->Cur->Pub.Base.nodeType != WS_XML_NODE_TYPE_END_ELEMENT) {
    record_error(error, WS_E_INVALID_FORMAT, L"Expected end element.");
    return WS_E_INVALID_FORMAT;
  }

  return WsReadNode(r, error);
}

WS_EXPORT HRESULT WINAPI WsFindAttribute(
  void *reader, const void *local_name, const void *ns,
  BOOL required, ULONG *index, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->Cur || !index) {
    return E_INVALIDARG;
  }

  if (r->Cur->Pub.Base.nodeType != WS_XML_NODE_TYPE_ELEMENT) {
    if (required) {
      record_error(error, WS_E_INVALID_FORMAT, L"Not on element node.");
      return WS_E_INVALID_FORMAT;
    }

    return S_FALSE;
  }

  for (ULONG i = 0; i < r->Cur->Pub.Elem.attributeCount; i++) {
    WS_XML_ATTRIBUTE *a = r->Cur->Pub.Elem.attributes[i];
    if (a->isXmlNs) {
      continue;
    }

    if (local_name && !xml_str_eq_raw(a->localName, local_name)) {
      continue;
    }

    if (ns && !xml_str_eq_raw(a->ns, ns)) {
      continue;
    }

    *index = i;
    return S_OK;
  }

  if (required) {
    record_error(error, WS_E_INVALID_FORMAT, L"Required attribute missing.");
    return WS_E_INVALID_FORMAT;
  }

  return S_FALSE;
}

WS_EXPORT HRESULT WINAPI WsReadStartAttribute(
  void *reader, ULONG index, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->Cur) {
    return E_INVALIDARG;
  }

  if (r->Cur->Pub.Base.nodeType != WS_XML_NODE_TYPE_ELEMENT ||
      index >= r->Cur->Pub.Elem.attributeCount) {
    record_error(error, E_INVALIDARG, L"Invalid attribute index.");
    return E_INVALIDARG;
  }

  r->InAttribute = TRUE;
  r->AttrIndex = index;
  r->CharOffset = 0;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadEndAttribute(void *reader, void *error)
{
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->InAttribute) {
    record_error(error, WS_E_INVALID_OPERATION, L"Not inside attribute.");
    return WS_E_INVALID_OPERATION;
  }

  r->InAttribute = FALSE;
  r->CharOffset = 0;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetXmlAttribute(
  void *reader, const void *local_name, void *heap,
  WCHAR **value_chars, ULONG *value_count, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  WS_HEAP_OBJECT *hp = heap;
  if (!r || r->Magic != READER_MAGIC || !local_name ||
      !hp || hp->Magic != HEAP_MAGIC || !value_chars || !value_count) {
    return E_INVALIDARG;
  }

  static WS_XML_STRING xml_ns = {
    36, (BYTE *)"http://www.w3.org/XML/1998/namespace", nullptr, 0
  };
  for (WS_DOM_NODE *el = r->Cur; el; el = el->Parent) {
    if (el->Pub.Base.nodeType != WS_XML_NODE_TYPE_ELEMENT) {
      continue;
    }

    for (ULONG i = 0; i < el->Pub.Elem.attributeCount; i++) {
      WS_XML_ATTRIBUTE *a = el->Pub.Elem.attributes[i];
      if (xml_str_eq_raw(a->localName, local_name) &&
          xml_str_eq_raw(a->ns, &xml_ns)) {
        WS_DYN_BUF u8 = { 0 };
        xml_text_to_utf8(a->value, &u8);
        ULONG wlen = utf8_to_utf16_buf(u8.Data, u8.Len, nullptr, 0);
        WCHAR *w = heap_dup_wstr(hp, nullptr, wlen, TRUE);
        if (!w) {
          dyn_free(&u8);
          return E_OUTOFMEMORY;
        }

        utf8_to_utf16_buf(u8.Data, u8.Len, w, wlen);
        dyn_free(&u8);
        *value_chars = w;
        *value_count = wlen;
        return S_OK;
      }
    }
  }

  *value_chars = nullptr;
  *value_count = 0;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetNamespaceFromPrefix(
  void *reader, const void *prefix, BOOL required,
  const void **ns_out, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  const WS_XML_STRING *pfx = prefix;
  if (!r || r->Magic != READER_MAGIC || !ns_out) {
    return E_INVALIDARG;
  }

  static WS_XML_STRING xml_ns = {
    36, (BYTE *)"http://www.w3.org/XML/1998/namespace", nullptr, 0
  };
  if (pfx && xml_str_eq_lit(pfx, "xml")) {
    *ns_out = &xml_ns;
    return S_OK;
  }

  for (WS_DOM_NODE *el = r->Cur; el; el = el->Parent) {
    if (el->Pub.Base.nodeType != WS_XML_NODE_TYPE_ELEMENT) {
      continue;
    }

    for (ULONG i = 0; i < el->Pub.Elem.attributeCount; i++) {
      WS_XML_ATTRIBUTE *a = el->Pub.Elem.attributes[i];
      if (!a->isXmlNs) {
        continue;
      }

      BOOL is_default = xml_str_eq_lit(a->localName, "xmlns") &&
                        (!a->prefix || a->prefix->length == 0);
      if ((!pfx || pfx->length == 0) && is_default) {
        if (a->value && a->value->textType == WS_XML_TEXT_TYPE_UTF8) {
          *ns_out = &((WS_XML_UTF8_TEXT *)a->value)->value;
          return S_OK;
        }
      }
      else if (pfx && pfx->length && !is_default &&
               xml_str_eq_raw(a->localName, pfx)) {
        if (a->value && a->value->textType == WS_XML_TEXT_TYPE_UTF8) {
          *ns_out = &((WS_XML_UTF8_TEXT *)a->value)->value;
          return S_OK;
        }
      }
    }
  }

  *ns_out = nullptr;
  if (required) {
    record_error(error, WS_E_INVALID_FORMAT, L"Namespace prefix not found.");
    return WS_E_INVALID_FORMAT;
  }

  return S_FALSE;
}

static HRESULT reader_collect_text(WS_XML_READER_OBJECT *r, WS_DYN_BUF *out)
{
  if (r->InAttribute) {
    WS_XML_ATTRIBUTE *a = r->Cur->Pub.Elem.attributes[r->AttrIndex];
    return xml_text_to_utf8(a->value, out);
  }

  while (r->Cur &&
         (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT ||
          r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_CDATA ||
          r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_END_CDATA)) {
    if (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT) {
      HRESULT hr = xml_text_to_utf8(r->Cur->Pub.Text.text, out);
      if (FAILED(hr)) {
        return hr;
      }
    }

    if (!r->Cur->Next) {
      break;
    }

    r->Cur = r->Cur->Next;
  }

  r->CharOffset = 0;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadCharsUtf8(
  void *reader, BYTE *chars, ULONG max_bytes,
  ULONG *actual_bytes, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !actual_bytes ||
      (max_bytes && !chars)) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF txt = { 0 };
  if (r->InAttribute) {
    WS_XML_ATTRIBUTE *a = r->Cur->Pub.Elem.attributes[r->AttrIndex];
    xml_text_to_utf8(a->value, &txt);
  }
  else if (r->Cur && r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT) {
    xml_text_to_utf8(r->Cur->Pub.Text.text, &txt);
  }

  if (r->CharOffset >= txt.Len) {
    dyn_free(&txt);
    if (!r->InAttribute && r->Cur &&
        r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT && r->Cur->Next) {
      r->Cur = r->Cur->Next;
      r->CharOffset = 0;
    }

    *actual_bytes = 0;
    return S_OK;
  }

  ULONG rem = txt.Len - r->CharOffset;
  ULONG take = rem < max_bytes ? rem : max_bytes;
  if (take) {
    memcpy(chars, txt.Data + r->CharOffset, take);
    r->CharOffset += take;
  }

  if (r->CharOffset >= txt.Len && !r->InAttribute && r->Cur &&
      r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT && r->Cur->Next) {
    r->Cur = r->Cur->Next;
    r->CharOffset = 0;
  }

  dyn_free(&txt);
  *actual_bytes = take;
  (void)error;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadChars(
  void *reader, WCHAR *chars, ULONG max_chars,
  ULONG *actual_chars, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !actual_chars ||
      (max_chars && !chars)) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF txt = { 0 };
  if (r->InAttribute) {
    WS_XML_ATTRIBUTE *a = r->Cur->Pub.Elem.attributes[r->AttrIndex];
    xml_text_to_utf8(a->value, &txt);
  }
  else if (r->Cur && r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT) {
    xml_text_to_utf8(r->Cur->Pub.Text.text, &txt);
  }

  ULONG wlen = utf8_to_utf16_buf(txt.Data, txt.Len, nullptr, 0);
  if (r->CharOffset >= wlen) {
    dyn_free(&txt);
    if (!r->InAttribute && r->Cur &&
        r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT && r->Cur->Next) {
      r->Cur = r->Cur->Next;
      r->CharOffset = 0;
    }

    *actual_chars = 0;
    return S_OK;
  }

  WCHAR stack_w[260];
  WCHAR *wbuf = wlen < 260
    ? stack_w
    : HeapAlloc(GetProcessHeap(), 0, (wlen + 1) * sizeof(WCHAR));
  if (!wbuf) {
    dyn_free(&txt);
    return E_OUTOFMEMORY;
  }

  utf8_to_utf16_buf(txt.Data, txt.Len, wbuf, wlen);
  ULONG rem = wlen - r->CharOffset;
  ULONG take = rem < max_chars ? rem : max_chars;
  if (take) {
    memcpy(chars, wbuf + r->CharOffset, take * sizeof(WCHAR));
    r->CharOffset += take;
  }

  if (r->CharOffset >= wlen && !r->InAttribute && r->Cur &&
      r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT && r->Cur->Next) {
    r->Cur = r->Cur->Next;
    r->CharOffset = 0;
  }

  if (wbuf != stack_w) {
    HeapFree(GetProcessHeap(), 0, wbuf);
  }

  dyn_free(&txt);
  *actual_chars = take;
  (void)error;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadBytes(
  void *reader, void *bytes, ULONG max_bytes,
  ULONG *actual_bytes, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !actual_bytes ||
      (max_bytes && !bytes)) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF txt = { 0 };
  if (r->InAttribute) {
    WS_XML_ATTRIBUTE *a = r->Cur->Pub.Elem.attributes[r->AttrIndex];
    xml_text_to_utf8(a->value, &txt);
  }
  else if (r->Cur && r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT) {
    xml_text_to_utf8(r->Cur->Pub.Text.text, &txt);
  }

  ULONG dlen = 0;
  HRESULT hr = base64_decode(txt.Data, txt.Len, nullptr, 0, &dlen);
  if (FAILED(hr)) {
    dyn_free(&txt);
    record_error(error, hr, L"Invalid Base64 content.");
    return hr;
  }

  if (r->CharOffset >= dlen) {
    dyn_free(&txt);
    *actual_bytes = 0;
    return S_OK;
  }

  BYTE stack_b[260];
  BYTE *dbuf = dlen <= sizeof(stack_b)
    ? stack_b
    : HeapAlloc(GetProcessHeap(), 0, dlen);
  if (!dbuf) {
    dyn_free(&txt);
    return E_OUTOFMEMORY;
  }

  base64_decode(txt.Data, txt.Len, dbuf, dlen, &dlen);
  ULONG rem = dlen - r->CharOffset;
  ULONG take = rem < max_bytes ? rem : max_bytes;
  if (take) {
    memcpy(bytes, dbuf + r->CharOffset, take);
    r->CharOffset += take;
  }

  if (r->CharOffset >= dlen && !r->InAttribute && r->Cur &&
      r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_TEXT && r->Cur->Next) {
    r->Cur = r->Cur->Next;
    r->CharOffset = 0;
  }

  if (dbuf != stack_b) {
    HeapFree(GetProcessHeap(), 0, dbuf);
  }

  dyn_free(&txt);
  *actual_bytes = take;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsPullBytes(
  void *reader, WS_PULL_BYTES_CALLBACK callback, void *state,
  const void *async_ctx, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !callback) {
    return E_INVALIDARG;
  }

  BYTE buf[4096];
  for (;;) {
    ULONG got = 0;
    HRESULT hr = WsReadBytes(r, buf, sizeof(buf), &got, error);
    if (FAILED(hr)) {
      return hr;
    }

    if (got == 0) {
      break;
    }

    ULONG consumed = 0;
    hr = callback(state, buf, got, &consumed, async_ctx, error);
    if (FAILED(hr)) {
      return hr;
    }
  }

  return S_OK;
}

static HRESULT parse_value_from_utf8(
  const BYTE *s, ULONG len, DWORD value_type, void *value, ULONG size
) {
  switch (value_type) {
    case 0: /* BOOL */
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      while (len && is_xml_ws_byte(*s)) { s++; len--; }
      while (len && is_xml_ws_byte(s[len - 1])) { len--; }
      if ((len == 4 && memcmp(s, "true", 4) == 0) ||
          (len == 1 && s[0] == '1')) {
        *(BOOL *)value = TRUE;
        return S_OK;
      }

      if ((len == 5 && memcmp(s, "false", 5) == 0) ||
          (len == 1 && s[0] == '0')) {
        *(BOOL *)value = FALSE;
        return S_OK;
      }

      return WS_E_INVALID_FORMAT;

    case 1: /* INT8 */
      {
        INT64 v = 0;
        if (size != 1 || !parse_i64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v < -128 || v > 127) return WS_E_NUMERIC_OVERFLOW;
        *(signed char *)value = (signed char)v;
        return S_OK;
      }

    case 2: /* INT16 */
      {
        INT64 v = 0;
        if (size != 2 || !parse_i64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v < -32768 || v > 32767) return WS_E_NUMERIC_OVERFLOW;
        *(short *)value = (short)v;
        return S_OK;
      }

    case 3: /* INT32 */
      {
        INT64 v = 0;
        if (size != 4 || !parse_i64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v < -2147483648LL || v > 2147483647LL) return WS_E_NUMERIC_OVERFLOW;
        *(INT32 *)value = (INT32)v;
        return S_OK;
      }

    case 4: /* INT64 */
      if (size != 8 || !parse_i64(s, len, (INT64 *)value)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 5: /* UINT8 */
      {
        UINT64 v = 0;
        if (size != 1 || !parse_u64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v > 255) return WS_E_NUMERIC_OVERFLOW;
        *(BYTE *)value = (BYTE)v;
        return S_OK;
      }

    case 6: /* UINT16 */
      {
        UINT64 v = 0;
        if (size != 2 || !parse_u64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v > 65535) return WS_E_NUMERIC_OVERFLOW;
        *(USHORT *)value = (USHORT)v;
        return S_OK;
      }

    case 7: /* UINT32 */
      {
        UINT64 v = 0;
        if (size != 4 || !parse_u64(s, len, &v)) return WS_E_INVALID_FORMAT;
        if (v > 0xFFFFFFFFULL) return WS_E_NUMERIC_OVERFLOW;
        *(ULONG *)value = (ULONG)v;
        return S_OK;
      }

    case 8: /* UINT64 */
      if (size != 8 || !parse_u64(s, len, (UINT64 *)value)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 9: /* FLOAT */
      {
        double d = 0.0;
        if (size != 4 || !parse_double(s, len, &d)) return WS_E_INVALID_FORMAT;
        *(float *)value = (float)d;
        return S_OK;
      }

    case 10: /* DOUBLE */
      if (size != 8 || !parse_double(s, len, (double *)value)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 11: /* DECIMAL */
      {
        if (size != sizeof(WS_DECIMAL_LOCAL)) return E_INVALIDARG;
        WS_DECIMAL_LOCAL *dec = value;
        memset(dec, 0, sizeof(*dec));
        ULONG i = 0;
        while (i < len && is_xml_ws_byte(s[i])) i++;
        while (len > i && is_xml_ws_byte(s[len - 1])) len--;
        if (i < len && s[i] == '-') {
          dec->sign = 0x80;
          i++;
        }

        UINT64 acc = 0;
        BYTE sc = 0;
        BOOL dot = FALSE;
        for (; i < len; i++) {
          if (s[i] == '.' && !dot) {
            dot = TRUE;
          }
          else if (s[i] >= '0' && s[i] <= '9') {
            acc = acc * 10 + (UINT64)(s[i] - '0');
            if (dot) sc++;
          }
          else {
            return WS_E_INVALID_FORMAT;
          }
        }

        dec->scale = sc;
        dec->Lo64 = acc;
        return S_OK;
      }

    case 12: /* DATETIME */
      if (size != sizeof(WS_DATETIME) ||
          !parse_datetime(s, len, (WS_DATETIME *)value)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 13: /* TIMESPAN */
      if (size != sizeof(WS_TIMESPAN) ||
          !parse_i64(s, len, &((WS_TIMESPAN *)value)->ticks)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 14: /* GUID */
      if (size != sizeof(GUID) || !parse_guid(s, len, (GUID *)value)) {
        return WS_E_INVALID_FORMAT;
      }
      return S_OK;

    case 15: /* DURATION */
      if (size != sizeof(WS_DURATION)) return E_INVALIDARG;
      memset(value, 0, sizeof(WS_DURATION));
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

static ULONG value_type_size(DWORD vt)
{
  switch (vt) {
    case 0: return sizeof(BOOL);
    case 1: case 5: return 1;
    case 2: case 6: return 2;
    case 3: case 7: case 9: return 4;
    case 4: case 8: case 10: case 13: return 8;
    case 11: return sizeof(WS_DECIMAL_LOCAL);
    case 12: return sizeof(WS_DATETIME);
    case 14: return sizeof(GUID);
    case 15: return sizeof(WS_DURATION);
    default: return 0;
  }
}

WS_EXPORT HRESULT WINAPI WsReadValue(
  void *reader, DWORD value_type, void *value, ULONG size, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !value) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF txt = { 0 };
  HRESULT hr = reader_collect_text(r, &txt);
  if (SUCCEEDED(hr)) {
    hr = parse_value_from_utf8(txt.Data, txt.Len, value_type, value, size);
  }

  dyn_free(&txt);
  if (FAILED(hr)) {
    record_error(error, hr, L"Failed to parse XML value.");
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsReadArray(
  void *reader, const void *local_name, const void *ns,
  DWORD value_type, void *array, ULONG array_size,
  ULONG item_offset, ULONG item_count, ULONG *actual_count, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  ULONG esz = value_type_size(value_type);
  if (!r || r->Magic != READER_MAGIC || !array || !actual_count || !esz) {
    return E_INVALIDARG;
  }

  if ((UINT64)(item_offset + item_count) * esz > array_size) {
    return E_INVALIDARG;
  }

  ULONG read_n = 0;
  BYTE *dst = (BYTE *)array + item_offset * esz;
  while (read_n < item_count) {
    BOOL found = FALSE;
    HRESULT hr = WsReadToStartElement(r, local_name, ns, &found, error);
    if (FAILED(hr) || !found) {
      break;
    }

    hr = WsReadStartElement(r, error);
    if (FAILED(hr)) {
      return hr;
    }

    hr = WsReadValue(r, value_type, dst + read_n * esz, esz, error);
    if (FAILED(hr)) {
      return hr;
    }

    hr = WsReadEndElement(r, error);
    if (FAILED(hr)) {
      return hr;
    }

    read_n++;
  }

  *actual_count = read_n;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadQualifiedName(
  void *reader, void *heap, void *prefix_out,
  void *local_out, void *ns_out, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  WS_HEAP_OBJECT *hp = heap;
  WS_XML_STRING *po = prefix_out;
  WS_XML_STRING *lo = local_out;
  WS_XML_STRING *no = ns_out;
  if (!r || r->Magic != READER_MAGIC || !hp || hp->Magic != HEAP_MAGIC ||
      !lo || !no) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF txt = { 0 };
  HRESULT hr = reader_collect_text(r, &txt);
  if (FAILED(hr)) {
    dyn_free(&txt);
    return hr;
  }

  ULONG colon = 0xFFFFFFFFu;
  for (ULONG i = 0; i < txt.Len; i++) {
    if (txt.Data[i] == ':') {
      colon = i;
      break;
    }
  }

  WS_XML_STRING pfx = { 0 };
  WS_XML_STRING loc = { 0 };
  if (colon != 0xFFFFFFFFu) {
    WS_XML_STRING *ps = heap_dup_xml_str(hp, txt.Data, colon);
    WS_XML_STRING *ls = heap_dup_xml_str(
      hp, txt.Data + colon + 1, txt.Len - colon - 1
    );
    if (ps) pfx = *ps;
    if (ls) loc = *ls;
  }
  else {
    WS_XML_STRING *ls = heap_dup_xml_str(hp, txt.Data, txt.Len);
    if (ls) loc = *ls;
  }

  dyn_free(&txt);
  const void *resolved = nullptr;
  WsGetNamespaceFromPrefix(r, &pfx, FALSE, &resolved, error);
  if (po) {
    *po = pfx;
  }

  *lo = loc;
  if (resolved) {
    const WS_XML_STRING *rns = resolved;
    WS_XML_STRING *nsd = heap_dup_xml_str(hp, rns->bytes, rns->length);
    if (nsd) {
      *no = *nsd;
    }
  }
  else {
    memset(no, 0, sizeof(*no));
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsStartReaderCanonicalization(
  void *reader, WS_WRITE_CALLBACK write_cb, void *state,
  const void *properties, ULONG count, void *error
) {
  (void)properties;
  (void)count;
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !write_cb) {
    record_error(error, E_INVALIDARG, L"Invalid canonicalization args.");
    return E_INVALIDARG;
  }

  r->CanonActive = TRUE;
  r->CanonCb = write_cb;
  r->CanonState = state;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsEndReaderCanonicalization(
  void *reader, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  if (!r || r->Magic != READER_MAGIC || !r->CanonActive) {
    record_error(error, WS_E_INVALID_OPERATION, L"Canonicalization inactive.");
    return WS_E_INVALID_OPERATION;
  }

  r->CanonActive = FALSE;
  r->CanonCb = nullptr;
  r->CanonState = nullptr;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadXmlBuffer(
  void *reader, void *heap, void **xml_buffer, void *error
) {
  WS_XML_READER_OBJECT *r = reader;
  WS_HEAP_OBJECT *hp = heap;
  if (!r || r->Magic != READER_MAGIC || !hp || hp->Magic != HEAP_MAGIC ||
      !xml_buffer) {
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = nullptr;
  HRESULT hr = xmlbuf_create_internal(hp, &buf, error);
  if (FAILED(hr)) {
    return hr;
  }

  void *w = nullptr;
  hr = WsCreateWriter(nullptr, 0, &w, error);
  if (FAILED(hr)) {
    return hr;
  }

  hr = WsSetOutputToBuffer(w, buf, nullptr, 0, error);
  if (SUCCEEDED(hr)) {
    if (r->Cur && r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_BOF) {
      WsReadNode(r, error);
    }

    hr = WsCopyNode(w, r, error);
  }

  WsFreeWriter(w);
  if (SUCCEEDED(hr)) {
    *xml_buffer = buf;
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsReadXmlBufferFromBytes(
  void *reader, const void *encoding, const void *properties,
  ULONG count, const void *bytes, ULONG byte_count,
  void *heap, void **xml_buffer, void *error
) {
  WS_HEAP_OBJECT *hp = heap;
  if (!hp || hp->Magic != HEAP_MAGIC || !xml_buffer ||
      (byte_count && !bytes)) {
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = nullptr;
  HRESULT hr = xmlbuf_create_internal(hp, &buf, error);
  if (FAILED(hr)) {
    return hr;
  }

  DWORD charset = WS_CHARSET_AUTO;
  if (encoding &&
      ((const WS_XML_READER_ENCODING *)encoding)->encodingType == 1) {
    charset = ((const WS_XML_READER_TEXT_ENCODING *)encoding)->charSet;
  }

  (void)reader;
  (void)properties;
  (void)count;
  if (byte_count) {
    hr = parse_xml_into_buffer(
      bytes, byte_count, charset, WS_MAX_DEPTH_DEFAULT,
      WS_MAX_ATTRS_DEFAULT, buf, error
    );
    if (FAILED(hr)) {
      return hr;
    }
  }

  *xml_buffer = buf;
  return S_OK;
}

/* ===== XML Writer APIs ===== */

static void apply_writer_props(
  WS_XML_WRITER_OBJECT *w, const WS_PROP_ENTRY *props, ULONG count
) {
  for (ULONG i = 0; i < count; i++) {
    if (!props[i].value) {
      continue;
    }

    switch (props[i].id) {
      case 0:
        if (props[i].valueSize == sizeof(ULONG)) {
          w->MaxDepth = *(const ULONG *)props[i].value;
        }
        break;

      case 1:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->AllowFragment = *(const BOOL *)props[i].value;
        }
        break;

      case 2:
        if (props[i].valueSize == sizeof(ULONG)) {
          w->MaxAttributes = *(const ULONG *)props[i].value;
        }
        break;

      case 3:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->WriteDeclaration = *(const BOOL *)props[i].value;
        }
        break;

      case 4:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->Indent = *(const BOOL *)props[i].value;
        }
        break;

      case 5:
        if (props[i].valueSize == sizeof(ULONG)) {
          w->TrimSize = *(const ULONG *)props[i].value;
        }
        break;

      case 8:
        if (props[i].valueSize == sizeof(ULONG)) {
          w->MaxBufSize = *(const ULONG *)props[i].value;
        }
        break;

      case 13:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->AllowInvalidCharRefs = *(const BOOL *)props[i].value;
        }
        break;

      case 14:
        if (props[i].valueSize == sizeof(ULONG)) {
          w->MaxNamespaces = *(const ULONG *)props[i].value;
        }
        break;

      case 17:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->CompressEmpty = *(const BOOL *)props[i].value;
        }
        break;

      case 18:
        if (props[i].valueSize == sizeof(BOOL)) {
          w->EmitUncompressed = *(const BOOL *)props[i].value;
        }
        break;

      default:
        break;
    }
  }
}

static HRESULT writer_emit_raw(
  WS_XML_WRITER_OBJECT *w, const BYTE *data, ULONG len
) {
  if (!len) {
    return S_OK;
  }

  if (w->CanonActive && w->CanonCb) {
    WS_BYTES cb = { len, (BYTE *)data };
    w->CanonCb(w->CanonState, &cb, 1, nullptr, nullptr);
  }

  w->BytesWritten += len;
  return dyn_append(&w->OutBuf, data, len);
}

static HRESULT writer_emit_str(WS_XML_WRITER_OBJECT *w, const char *s)
{
  ULONG n = 0;
  while (s[n]) {
    n++;
  }

  return writer_emit_raw(w, (const BYTE *)s, n);
}

static HRESULT writer_emit_escaped(
  WS_XML_WRITER_OBJECT *w, const BYTE *data, ULONG len, BOOL in_attr
) {
  for (ULONG i = 0; i < len; i++) {
    BYTE c = data[i];
    if (c == '&') {
      writer_emit_str(w, "&amp;");
    }
    else if (c == '<') {
      writer_emit_str(w, "&lt;");
    }
    else if (c == '>') {
      writer_emit_str(w, "&gt;");
    }
    else if (in_attr && c == '"') {
      writer_emit_str(w, "&quot;");
    }
    else if (in_attr && c == '\'') {
      writer_emit_str(w, "&apos;");
    }
    else {
      writer_emit_raw(w, &c, 1);
    }
  }

  return S_OK;
}

static HRESULT writer_close_start_tag(WS_XML_WRITER_OBJECT *w)
{
  if (!w->StartTagOpen) {
    return S_OK;
  }

  w->StartTagOpen = FALSE;
  if (!w->DomBuf) {
    return writer_emit_str(w, ">");
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateWriter(
  const void *properties, ULONG count, void **writer, void *error
) {
  if (!writer || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateWriter args.");
    return E_INVALIDARG;
  }

  WS_XML_WRITER_OBJECT *w = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*w)
  );
  if (!w) {
    return E_OUTOFMEMORY;
  }

  w->Magic = WRITER_MAGIC;
  w->MaxDepth = WS_MAX_DEPTH_DEFAULT;
  w->MaxAttributes = WS_MAX_ATTRS_DEFAULT;
  w->MaxNamespaces = WS_MAX_NS_STACK;
  w->CharSet = WS_CHARSET_UTF8;
  apply_writer_props(w, properties, count);
  *writer = w;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeWriter(void *writer)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC) {
    return;
  }

  dyn_free(&w->OutBuf);
  dyn_free(&w->AttrVal);
  w->Magic = 0;
  HeapFree(GetProcessHeap(), 0, w);
}

WS_EXPORT HRESULT WINAPI WsGetWriterProperty(
  void *writer, DWORD id, void *value, ULONG size, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !value) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetWriterProperty args.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->MaxDepth;
      return S_OK;

    case 1:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->AllowFragment;
      return S_OK;

    case 2:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->MaxAttributes;
      return S_OK;

    case 3:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->WriteDeclaration;
      return S_OK;

    case 4:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->Indent;
      return S_OK;

    case 5:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->TrimSize;
      return S_OK;

    case 6:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = w->CharSet;
      return S_OK;

    case 7:
      if (size != sizeof(WS_BUFFERS)) return E_INVALIDARG;
      w->OutBytesView.bytes = w->OutBuf.Data;
      w->OutBytesView.length = w->OutBuf.Len;
      ((WS_BUFFERS *)value)->bufferCount = w->OutBuf.Len ? 1 : 0;
      ((WS_BUFFERS *)value)->buffers = w->OutBuf.Len
        ? &w->OutBytesView
        : nullptr;
      return S_OK;

    case 8:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->MaxBufSize;
      return S_OK;

    case 9:
      if (size != sizeof(WS_BYTES)) return E_INVALIDARG;
      ((WS_BYTES *)value)->bytes = w->OutBuf.Data;
      ((WS_BYTES *)value)->length = w->OutBuf.Len;
      return S_OK;

    case 10:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->InAttribute;
      return S_OK;

    case 14:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->MaxNamespaces;
      return S_OK;

    case 15:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->BytesWritten;
      return S_OK;

    case 16:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = w->Depth * 8;
      return S_OK;

    case 17:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->CompressEmpty;
      return S_OK;

    case 18:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = w->EmitUncompressed;
      return S_OK;

    default:
      record_error(error, E_INVALIDARG, L"Unknown writer property id.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetOutput(
  void *writer, const void *encoding, const void *output,
  const void *properties, ULONG count, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_WRITER_ENCODING *enc = encoding;
  const WS_XML_WRITER_OUTPUT *out = output;
  if (!w || w->Magic != WRITER_MAGIC || !enc || !out ||
      (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetOutput args.");
    return E_INVALIDARG;
  }

  apply_writer_props(w, properties, count);
  w->CharSet = WS_CHARSET_UTF8;
  if (enc->encodingType == 1) {
    w->CharSet = ((const WS_XML_WRITER_TEXT_ENCODING *)enc)->charSet;
  }

  w->OutBuf.Len = 0;
  w->AttrVal.Len = 0;
  w->DomBuf = nullptr;
  w->DomCursor = nullptr;
  w->DomParent = nullptr;
  w->StartTagOpen = FALSE;
  w->InAttribute = FALSE;
  w->InCData = FALSE;
  w->DeclWritten = FALSE;
  w->Depth = 0;
  w->NsCount = 0;
  w->BytesWritten = 0;

  if (out->outputType == 1) {
    w->IsBufferOutput = TRUE;
    w->IsStreamOutput = FALSE;
    w->StreamCb = nullptr;
    w->StreamState = nullptr;
  }
  else if (out->outputType == 2) {
    const WS_XML_WRITER_STREAM_OUTPUT *so =
      (const WS_XML_WRITER_STREAM_OUTPUT *)out;
    if (!so->writeCallback) {
      return E_INVALIDARG;
    }

    w->IsBufferOutput = FALSE;
    w->IsStreamOutput = TRUE;
    w->StreamCb = so->writeCallback;
    w->StreamState = so->writeCallbackState;
  }
  else {
    return E_INVALIDARG;
  }

  w->HasOutput = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSetOutputToBuffer(
  void *writer, void *xml_buffer, const void *properties,
  ULONG count, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  WS_XML_BUFFER_OBJECT *buf = xml_buffer;
  if (!w || w->Magic != WRITER_MAGIC || !buf || buf->Magic != XMLBUF_MAGIC ||
      (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetOutputToBuffer args.");
    return E_INVALIDARG;
  }

  apply_writer_props(w, properties, count);
  w->DomBuf = buf;
  w->DomCursor = buf->Eof;
  w->DomParent = nullptr;
  w->IsBufferOutput = FALSE;
  w->IsStreamOutput = FALSE;
  w->StartTagOpen = FALSE;
  w->InAttribute = FALSE;
  w->InCData = FALSE;
  w->Depth = 0;
  w->NsCount = 0;
  w->HasOutput = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsFlushWriter(
  void *writer, ULONG min_size, const void *async_ctx, void *error
) {
  (void)min_size;
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC) {
    return E_INVALIDARG;
  }

  if (w->IsStreamOutput && w->StreamCb && w->OutBuf.Len) {
    WS_BYTES b = { w->OutBuf.Len, w->OutBuf.Data };
    HRESULT hr = w->StreamCb(w->StreamState, &b, 1, async_ctx, error);
    if (FAILED(hr)) {
      return hr;
    }

    w->OutBuf.Len = 0;
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetWriterPosition(
  void *writer, void *position, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  WS_XML_NODE_POSITION *pos = position;
  if (!w || w->Magic != WRITER_MAGIC || !pos || !w->DomBuf) {
    record_error(error, WS_E_INVALID_OPERATION, L"Writer not bound to buffer.");
    return WS_E_INVALID_OPERATION;
  }

  pos->buffer = w->DomBuf;
  pos->node = w->DomCursor;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSetWriterPosition(
  void *writer, const void *position, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_NODE_POSITION *pos = position;
  if (!w || w->Magic != WRITER_MAGIC || !pos || !pos->buffer || !pos->node) {
    record_error(error, E_INVALIDARG, L"Invalid WsSetWriterPosition args.");
    return E_INVALIDARG;
  }

  WS_XML_BUFFER_OBJECT *buf = pos->buffer;
  if (buf->Magic != XMLBUF_MAGIC) {
    return E_INVALIDARG;
  }

  w->DomBuf = buf;
  w->DomCursor = pos->node;
  w->DomParent = w->DomCursor->Parent;
  w->HasOutput = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsMoveWriter(
  void *writer, DWORD move_to, BOOL *found, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->DomBuf) {
    record_error(error, WS_E_INVALID_OPERATION, L"Writer not bound to buffer.");
    return WS_E_INVALID_OPERATION;
  }

  WS_DOM_NODE *target = dom_move_node(w->DomBuf, w->DomCursor, move_to);
  if (target) {
    w->DomCursor = target;
    w->DomParent = target->Parent;
    if (found) {
      *found = TRUE;
    }

    return S_OK;
  }

  if (found) {
    *found = FALSE;
    return S_OK;
  }

  return WS_E_INVALID_FORMAT;
}

WS_EXPORT HRESULT WINAPI WsGetPrefixFromNamespace(
  void *writer, const void *ns_in, BOOL required,
  const void **prefix_out, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_STRING *ns = ns_in;
  if (!w || w->Magic != WRITER_MAGIC || !ns || !prefix_out) {
    return E_INVALIDARG;
  }

  for (ULONG i = w->NsCount; i > 0; i--) {
    if (xml_str_eq_raw(&w->NsStack[i - 1].Ns, ns)) {
      *prefix_out = &w->NsStack[i - 1].Prefix;
      return S_OK;
    }
  }

  *prefix_out = nullptr;
  if (required) {
    record_error(error, WS_E_INVALID_FORMAT, L"Namespace not bound.");
    return WS_E_INVALID_FORMAT;
  }

  return S_FALSE;
}

WS_EXPORT HRESULT WINAPI WsWriteStartElement(
  void *writer, const void *prefix_in, const void *local_in,
  const void *ns_in, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_STRING *pfx = prefix_in;
  const WS_XML_STRING *loc = local_in;
  const WS_XML_STRING *ns = ns_in;
  if (!w || w->Magic != WRITER_MAGIC || !w->HasOutput || !loc || !loc->length) {
    record_error(error, E_INVALIDARG, L"Invalid WsWriteStartElement args.");
    return E_INVALIDARG;
  }

  if (w->Depth >= w->MaxDepth || w->Depth >= WS_MAX_DEPTH_DEFAULT) {
    record_error(error, WS_E_QUOTA_EXCEEDED, L"XML writer max depth reached.");
    return WS_E_QUOTA_EXCEEDED;
  }

  writer_close_start_tag(w);

  if (w->DomBuf) {
    WS_DOM_NODE *el = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_ELEMENT);
    if (!el) {
      return E_OUTOFMEMORY;
    }

    el->Pub.Elem.prefix = heap_dup_xml_str(
      w->DomBuf->Heap, pfx ? pfx->bytes : (const BYTE *)"",
      pfx ? pfx->length : 0
    );
    el->Pub.Elem.localName = heap_dup_xml_str(
      w->DomBuf->Heap, loc->bytes, loc->length
    );
    el->Pub.Elem.ns = heap_dup_xml_str(
      w->DomBuf->Heap, ns ? ns->bytes : (const BYTE *)"",
      ns ? ns->length : 0
    );
    el->Parent = w->DomParent;
    el->Depth = w->Depth;
    dom_insert_before(w->DomCursor, el);
    w->DomParent = el;
    w->StartTagOpen = TRUE;
    w->Depth++;
    return S_OK;
  }

  if (w->WriteDeclaration && !w->DeclWritten) {
    writer_emit_str(w, "<?xml version=\"1.0\" encoding=\"utf-8\"?>");
    w->DeclWritten = TRUE;
  }

  writer_emit_str(w, "<");
  if (pfx && pfx->length) {
    writer_emit_raw(w, pfx->bytes, pfx->length);
    writer_emit_str(w, ":");
  }

  writer_emit_raw(w, loc->bytes, loc->length);
  w->ElemPrefix[w->Depth] = pfx ? *pfx : (WS_XML_STRING){ 0 };
  w->ElemLocal[w->Depth] = *loc;
  w->ElemNs[w->Depth] = ns ? *ns : (WS_XML_STRING){ 0 };

  if (ns && ns->length) {
    const void *existing = nullptr;
    if (WsGetPrefixFromNamespace(w, ns, FALSE, &existing, nullptr) != S_OK) {
      if (pfx && pfx->length) {
        writer_emit_str(w, " xmlns:");
        writer_emit_raw(w, pfx->bytes, pfx->length);
        writer_emit_str(w, "=\"");
        writer_emit_escaped(w, ns->bytes, ns->length, TRUE);
        writer_emit_str(w, "\"");
      }
      else {
        writer_emit_str(w, " xmlns=\"");
        writer_emit_escaped(w, ns->bytes, ns->length, TRUE);
        writer_emit_str(w, "\"");
      }

      if (w->NsCount < WS_MAX_NS_STACK) {
        w->NsStack[w->NsCount].Prefix = pfx ? *pfx : (WS_XML_STRING){ 0 };
        w->NsStack[w->NsCount].Ns = *ns;
        w->NsStack[w->NsCount].Depth = w->Depth + 1;
        w->NsCount++;
      }
    }
  }

  w->StartTagOpen = TRUE;
  w->Depth++;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteEndStartElement(void *writer, void *error)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->HasOutput) {
    record_error(error, E_INVALIDARG, L"Invalid writer handle.");
    return E_INVALIDARG;
  }

  return writer_close_start_tag(w);
}

WS_EXPORT HRESULT WINAPI WsWriteEndElement(void *writer, void *error)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->HasOutput || w->Depth == 0) {
    record_error(error, WS_E_INVALID_OPERATION, L"No open element to close.");
    return WS_E_INVALID_OPERATION;
  }

  w->Depth--;
  while (w->NsCount > 0 && w->NsStack[w->NsCount - 1].Depth > w->Depth) {
    w->NsCount--;
  }

  if (w->DomBuf) {
    w->StartTagOpen = FALSE;
    WS_DOM_NODE *en = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_END_ELEMENT);
    if (!en) {
      return E_OUTOFMEMORY;
    }

    WS_DOM_NODE *open_el = w->DomParent;
    en->Parent = open_el ? open_el->Parent : nullptr;
    en->Depth = w->Depth;
    if (open_el) {
      open_el->EndNode = en;
    }

    dom_insert_before(w->DomCursor, en);
    w->DomParent = en->Parent;
    return S_OK;
  }

  if (w->StartTagOpen && w->CompressEmpty && !w->EmitUncompressed) {
    w->StartTagOpen = FALSE;
    return writer_emit_str(w, "/>");
  }

  writer_close_start_tag(w);
  writer_emit_str(w, "</");
  if (w->ElemPrefix[w->Depth].length) {
    writer_emit_raw(
      w, w->ElemPrefix[w->Depth].bytes, w->ElemPrefix[w->Depth].length
    );
    writer_emit_str(w, ":");
  }

  writer_emit_raw(
    w, w->ElemLocal[w->Depth].bytes, w->ElemLocal[w->Depth].length
  );
  return writer_emit_str(w, ">");
}

static HRESULT dom_attach_attr(
  WS_XML_WRITER_OBJECT *w, WS_XML_ATTRIBUTE *attr
) {
  WS_DOM_NODE *el = w->DomParent;
  if (!el || el->Pub.Base.nodeType != WS_XML_NODE_TYPE_ELEMENT) {
    return WS_E_INVALID_OPERATION;
  }

  ULONG n = el->Pub.Elem.attributeCount;
  WS_XML_ATTRIBUTE **arr = nullptr;
  HRESULT hr = heap_alloc_raw(
    w->DomBuf->Heap, (n + 1) * sizeof(void *), (void **)&arr, nullptr
  );
  if (FAILED(hr)) {
    return hr;
  }

  if (n && el->Pub.Elem.attributes) {
    memcpy(arr, el->Pub.Elem.attributes, n * sizeof(void *));
  }

  arr[n] = attr;
  el->Pub.Elem.attributes = arr;
  el->Pub.Elem.attributeCount = n + 1;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteStartAttribute(
  void *writer, const void *prefix_in, const void *local_in,
  const void *ns_in, BOOL single_quote, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_STRING *pfx = prefix_in;
  const WS_XML_STRING *loc = local_in;
  const WS_XML_STRING *ns = ns_in;
  if (!w || w->Magic != WRITER_MAGIC || !w->StartTagOpen || !loc) {
    record_error(error, WS_E_INVALID_OPERATION, L"Not in start element.");
    return WS_E_INVALID_OPERATION;
  }

  w->InAttribute = TRUE;
  w->AttrSingleQuote = single_quote;
  w->AttrPrefix = pfx ? *pfx : (WS_XML_STRING){ 0 };
  w->AttrLocal = *loc;
  w->AttrNs = ns ? *ns : (WS_XML_STRING){ 0 };
  w->AttrVal.Len = 0;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteEndAttribute(void *writer, void *error)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->InAttribute) {
    record_error(error, WS_E_INVALID_OPERATION, L"Not writing attribute.");
    return WS_E_INVALID_OPERATION;
  }

  w->InAttribute = FALSE;
  if (w->DomBuf) {
    WS_XML_ATTRIBUTE *at = nullptr;
    WS_XML_UTF8_TEXT *vt = nullptr;
    if (FAILED(heap_alloc_raw(
          w->DomBuf->Heap, sizeof(*at), (void **)&at, error
        )) ||
        FAILED(heap_alloc_raw(
          w->DomBuf->Heap, sizeof(*vt), (void **)&vt, error
        ))) {
      return E_OUTOFMEMORY;
    }

    at->singleQuote = w->AttrSingleQuote ? 1 : 0;
    at->prefix = heap_dup_xml_str(
      w->DomBuf->Heap, w->AttrPrefix.bytes, w->AttrPrefix.length
    );
    at->localName = heap_dup_xml_str(
      w->DomBuf->Heap, w->AttrLocal.bytes, w->AttrLocal.length
    );
    at->ns = heap_dup_xml_str(
      w->DomBuf->Heap, w->AttrNs.bytes, w->AttrNs.length
    );
    WS_XML_STRING *vs = heap_dup_xml_str(
      w->DomBuf->Heap, w->AttrVal.Data, w->AttrVal.Len
    );
    vt->text.textType = WS_XML_TEXT_TYPE_UTF8;
    if (vs) {
      vt->value = *vs;
    }

    at->value = &vt->text;
    return dom_attach_attr(w, at);
  }

  const char *q = w->AttrSingleQuote ? "'" : "\"";
  writer_emit_str(w, " ");
  if (w->AttrPrefix.length) {
    writer_emit_raw(w, w->AttrPrefix.bytes, w->AttrPrefix.length);
    writer_emit_str(w, ":");
  }

  writer_emit_raw(w, w->AttrLocal.bytes, w->AttrLocal.length);
  writer_emit_str(w, "=");
  writer_emit_str(w, q);
  writer_emit_escaped(w, w->AttrVal.Data, w->AttrVal.Len, TRUE);
  return writer_emit_str(w, q);
}

WS_EXPORT HRESULT WINAPI WsWriteXmlnsAttribute(
  void *writer, const void *prefix_in, const void *ns_in,
  BOOL single_quote, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_STRING *pfx = prefix_in;
  const WS_XML_STRING *ns = ns_in;
  if (!w || w->Magic != WRITER_MAGIC || !w->StartTagOpen || !ns) {
    record_error(error, WS_E_INVALID_OPERATION, L"Not in start element.");
    return WS_E_INVALID_OPERATION;
  }

  if (w->NsCount < WS_MAX_NS_STACK) {
    w->NsStack[w->NsCount].Prefix = pfx ? *pfx : (WS_XML_STRING){ 0 };
    w->NsStack[w->NsCount].Ns = *ns;
    w->NsStack[w->NsCount].Depth = w->Depth;
    w->NsCount++;
  }

  if (w->DomBuf) {
    WS_XML_ATTRIBUTE *at = nullptr;
    WS_XML_UTF8_TEXT *vt = nullptr;
    if (FAILED(heap_alloc_raw(
          w->DomBuf->Heap, sizeof(*at), (void **)&at, error
        )) ||
        FAILED(heap_alloc_raw(
          w->DomBuf->Heap, sizeof(*vt), (void **)&vt, error
        ))) {
      return E_OUTOFMEMORY;
    }

    at->singleQuote = single_quote ? 1 : 0;
    at->isXmlNs = 1;
    if (pfx && pfx->length) {
      at->prefix = heap_dup_xml_str(w->DomBuf->Heap, (const BYTE *)"xmlns", 5);
      at->localName = heap_dup_xml_str(
        w->DomBuf->Heap, pfx->bytes, pfx->length
      );
    }
    else {
      at->prefix = heap_dup_xml_str(w->DomBuf->Heap, (const BYTE *)"", 0);
      at->localName = heap_dup_xml_str(
        w->DomBuf->Heap, (const BYTE *)"xmlns", 5
      );
    }

    at->ns = heap_dup_xml_str(w->DomBuf->Heap, (const BYTE *)"", 0);
    WS_XML_STRING *vs = heap_dup_xml_str(
      w->DomBuf->Heap, ns->bytes, ns->length
    );
    vt->text.textType = WS_XML_TEXT_TYPE_UTF8;
    if (vs) {
      vt->value = *vs;
    }

    at->value = &vt->text;
    return dom_attach_attr(w, at);
  }

  const char *q = single_quote ? "'" : "\"";
  if (pfx && pfx->length) {
    writer_emit_str(w, " xmlns:");
    writer_emit_raw(w, pfx->bytes, pfx->length);
  }
  else {
    writer_emit_str(w, " xmlns");
  }

  writer_emit_str(w, "=");
  writer_emit_str(w, q);
  writer_emit_escaped(w, ns->bytes, ns->length, TRUE);
  return writer_emit_str(w, q);
}

WS_EXPORT HRESULT WINAPI WsWriteStartCData(void *writer, void *error)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->HasOutput) {
    return E_INVALIDARG;
  }

  writer_close_start_tag(w);
  w->InCData = TRUE;
  if (w->DomBuf) {
    WS_DOM_NODE *n = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_CDATA);
    if (!n) return E_OUTOFMEMORY;
    n->Parent = w->DomParent;
    n->Depth = w->Depth;
    dom_insert_before(w->DomCursor, n);
    return S_OK;
  }

  return writer_emit_str(w, "<![CDATA[");
}

WS_EXPORT HRESULT WINAPI WsWriteEndCData(void *writer, void *error)
{
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->InCData) {
    record_error(error, WS_E_INVALID_OPERATION, L"Not inside CDATA.");
    return WS_E_INVALID_OPERATION;
  }

  w->InCData = FALSE;
  if (w->DomBuf) {
    WS_DOM_NODE *n = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_END_CDATA);
    if (!n) return E_OUTOFMEMORY;
    n->Parent = w->DomParent;
    n->Depth = w->Depth;
    dom_insert_before(w->DomCursor, n);
    return S_OK;
  }

  return writer_emit_str(w, "]]>");
}

WS_EXPORT HRESULT WINAPI WsWriteCharsUtf8(
  void *writer, const BYTE *bytes, ULONG count, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || (count && !bytes)) {
    return E_INVALIDARG;
  }

  if (w->InAttribute) {
    return dyn_append(&w->AttrVal, bytes, count);
  }

  writer_close_start_tag(w);
  if (w->DomBuf) {
    WS_DOM_NODE *tn = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_TEXT);
    WS_XML_UTF8_TEXT *ut = nullptr;
    if (!tn ||
        FAILED(heap_alloc_raw(
          w->DomBuf->Heap, sizeof(*ut), (void **)&ut, error
        ))) {
      return E_OUTOFMEMORY;
    }

    ut->text.textType = WS_XML_TEXT_TYPE_UTF8;
    WS_XML_STRING *s = heap_dup_xml_str(w->DomBuf->Heap, bytes, count);
    if (s) {
      ut->value = *s;
    }

    tn->Pub.Text.text = &ut->text;
    tn->Parent = w->DomParent;
    tn->Depth = w->Depth;
    dom_insert_before(w->DomCursor, tn);
    return S_OK;
  }

  if (w->InCData) {
    return writer_emit_raw(w, bytes, count);
  }

  return writer_emit_escaped(w, bytes, count, FALSE);
}

WS_EXPORT HRESULT WINAPI WsWriteChars(
  void *writer, const WCHAR *chars, ULONG count, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || (count && !chars)) {
    return E_INVALIDARG;
  }

  if (!count) {
    return S_OK;
  }

  BYTE stack_b[512];
  ULONG need = utf16_to_utf8_buf(chars, count, nullptr, 0);
  BYTE *buf = need <= sizeof(stack_b)
    ? stack_b
    : HeapAlloc(GetProcessHeap(), 0, need);
  if (!buf) {
    return E_OUTOFMEMORY;
  }

  utf16_to_utf8_buf(chars, count, buf, need);
  HRESULT hr = WsWriteCharsUtf8(w, buf, need, error);
  if (buf != stack_b) {
    HeapFree(GetProcessHeap(), 0, buf);
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsWriteBytes(
  void *writer, const void *bytes, ULONG count, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || (count && !bytes)) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF b64 = { 0 };
  HRESULT hr = base64_encode(bytes, count, &b64);
  if (SUCCEEDED(hr) && b64.Len) {
    hr = WsWriteCharsUtf8(w, b64.Data, b64.Len, error);
  }

  dyn_free(&b64);
  return hr;
}

static HRESULT CALLBACK push_bytes_write_cb(
  void *state, const WS_BYTES *bufs, ULONG count,
  const WS_ASYNC_CONTEXT *async_ctx, void *error
) {
  (void)async_ctx;
  for (ULONG i = 0; i < count; i++) {
    HRESULT hr = WsWriteBytes(state, bufs[i].bytes, bufs[i].length, error);
    if (FAILED(hr)) {
      return hr;
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsPushBytes(
  void *writer, WS_PUSH_BYTES_CALLBACK callback, void *state,
  const void *async_ctx, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !callback) {
    return E_INVALIDARG;
  }

  return callback(state, push_bytes_write_cb, w, async_ctx, error);
}

WS_EXPORT HRESULT WINAPI WsWriteText(
  void *writer, const void *text, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !text) {
    return E_INVALIDARG;
  }

  WS_DYN_BUF u8 = { 0 };
  HRESULT hr = xml_text_to_utf8(text, &u8);
  if (SUCCEEDED(hr) && u8.Len) {
    hr = WsWriteCharsUtf8(w, u8.Data, u8.Len, error);
  }

  dyn_free(&u8);
  return hr;
}

WS_EXPORT HRESULT WINAPI WsWriteValue(
  void *writer, DWORD value_type, const void *value, ULONG size, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !value) {
    return E_INVALIDARG;
  }

  char buf[128];
  ULONG n = 0;
  switch (value_type) {
    case 0:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      return WsWriteCharsUtf8(
        w, (const BYTE *)(*(const BOOL *)value ? "true" : "false"),
        *(const BOOL *)value ? 4 : 5, error
      );

    case 1:
      if (size != 1) return E_INVALIDARG;
      n = fmt_i64(*(const signed char *)value, buf);
      break;

    case 2:
      if (size != 2) return E_INVALIDARG;
      n = fmt_i64(*(const short *)value, buf);
      break;

    case 3:
      if (size != 4) return E_INVALIDARG;
      n = fmt_i64(*(const INT32 *)value, buf);
      break;

    case 4:
      if (size != 8) return E_INVALIDARG;
      n = fmt_i64(*(const INT64 *)value, buf);
      break;

    case 5:
      if (size != 1) return E_INVALIDARG;
      n = fmt_u64(*(const BYTE *)value, buf);
      break;

    case 6:
      if (size != 2) return E_INVALIDARG;
      n = fmt_u64(*(const USHORT *)value, buf);
      break;

    case 7:
      if (size != 4) return E_INVALIDARG;
      n = fmt_u64(*(const ULONG *)value, buf);
      break;

    case 8:
      if (size != 8) return E_INVALIDARG;
      n = fmt_u64(*(const UINT64 *)value, buf);
      break;

    case 9:
      if (size != 4) return E_INVALIDARG;
      n = fmt_double(*(const float *)value, buf);
      break;

    case 10:
      if (size != 8) return E_INVALIDARG;
      n = fmt_double(*(const double *)value, buf);
      break;

    case 11:
      if (size != sizeof(WS_DECIMAL_LOCAL)) return E_INVALIDARG;
      {
        WS_XML_DECIMAL_TEXT dt;
        dt.text.textType = WS_XML_TEXT_TYPE_DECIMAL;
        dt.value = *(const WS_DECIMAL_LOCAL *)value;
        return WsWriteText(w, &dt, error);
      }

    case 12:
      if (size != sizeof(WS_DATETIME)) return E_INVALIDARG;
      n = fmt_datetime(value, buf);
      break;

    case 13:
      if (size != sizeof(WS_TIMESPAN)) return E_INVALIDARG;
      n = fmt_i64(((const WS_TIMESPAN *)value)->ticks, buf);
      break;

    case 14:
      if (size != sizeof(GUID)) return E_INVALIDARG;
      n = fmt_guid(value, buf);
      break;

    case 15:
      if (size != sizeof(WS_DURATION)) return E_INVALIDARG;
      memcpy(buf, "PT0S", 5);
      n = 4;
      break;

    default:
      return E_INVALIDARG;
  }

  return WsWriteCharsUtf8(w, (const BYTE *)buf, n, error);
}

WS_EXPORT HRESULT WINAPI WsWriteArray(
  void *writer, const void *local_name, const void *ns,
  DWORD value_type, const void *array, ULONG array_size,
  ULONG item_offset, ULONG item_count, void *error
) {
  ULONG esz = value_type_size(value_type);
  if (!writer || !local_name || !array || !esz) {
    return E_INVALIDARG;
  }

  if ((UINT64)(item_offset + item_count) * esz > array_size) {
    return E_INVALIDARG;
  }

  const BYTE *src = (const BYTE *)array + item_offset * esz;
  for (ULONG i = 0; i < item_count; i++) {
    HRESULT hr = WsWriteStartElement(writer, nullptr, local_name, ns, error);
    if (FAILED(hr)) return hr;
    hr = WsWriteValue(writer, value_type, src + i * esz, esz, error);
    if (FAILED(hr)) return hr;
    hr = WsWriteEndElement(writer, error);
    if (FAILED(hr)) return hr;
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteQualifiedName(
  void *writer, const void *prefix_in, const void *local_in,
  const void *ns_in, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_STRING *pfx = prefix_in;
  const WS_XML_STRING *loc = local_in;
  const WS_XML_STRING *ns = ns_in;
  if (!w || w->Magic != WRITER_MAGIC || !loc) {
    return E_INVALIDARG;
  }

  if ((!pfx || !pfx->length) && ns && ns->length) {
    const void *found = nullptr;
    if (WsGetPrefixFromNamespace(w, ns, FALSE, &found, nullptr) == S_OK &&
        found) {
      pfx = found;
    }
  }

  if (pfx && pfx->length) {
    HRESULT hr = WsWriteCharsUtf8(w, pfx->bytes, pfx->length, error);
    if (FAILED(hr)) return hr;
    hr = WsWriteCharsUtf8(w, (const BYTE *)":", 1, error);
    if (FAILED(hr)) return hr;
  }

  return WsWriteCharsUtf8(w, loc->bytes, loc->length, error);
}

WS_EXPORT HRESULT WINAPI WsWriteNode(
  void *writer, const void *node_in, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  const WS_XML_NODE *node = node_in;
  if (!w || w->Magic != WRITER_MAGIC || !node) {
    return E_INVALIDARG;
  }

  switch (node->nodeType) {
    case WS_XML_NODE_TYPE_ELEMENT:
      {
        const WS_XML_ELEMENT_NODE *el = (const WS_XML_ELEMENT_NODE *)node;
        HRESULT hr = WsWriteStartElement(
          w, el->prefix, el->localName, el->ns, error
        );
        if (FAILED(hr)) return hr;
        for (ULONG i = 0; i < el->attributeCount; i++) {
          WS_XML_ATTRIBUTE *a = el->attributes[i];
          if (a->isXmlNs) {
            WS_DYN_BUF nv = { 0 };
            xml_text_to_utf8(a->value, &nv);
            WS_XML_STRING nss = { nv.Len, nv.Data, nullptr, 0 };
            const WS_XML_STRING *ap =
              (a->prefix && a->prefix->length) ? a->localName : nullptr;
            hr = WsWriteXmlnsAttribute(w, ap, &nss, a->singleQuote != 0, error);
            dyn_free(&nv);
          }
          else {
            hr = WsWriteStartAttribute(
              w, a->prefix, a->localName, a->ns, a->singleQuote != 0, error
            );
            if (SUCCEEDED(hr) && a->value) {
              hr = WsWriteText(w, a->value, error);
            }

            if (SUCCEEDED(hr)) {
              hr = WsWriteEndAttribute(w, error);
            }
          }

          if (FAILED(hr)) return hr;
        }

        return S_OK;
      }

    case WS_XML_NODE_TYPE_END_ELEMENT:
      return WsWriteEndElement(w, error);

    case WS_XML_NODE_TYPE_TEXT:
      return WsWriteText(w, ((const WS_XML_TEXT_NODE *)node)->text, error);

    case WS_XML_NODE_TYPE_CDATA:
      return WsWriteStartCData(w, error);

    case WS_XML_NODE_TYPE_END_CDATA:
      return WsWriteEndCData(w, error);

    case WS_XML_NODE_TYPE_COMMENT:
      {
        const WS_XML_COMMENT_NODE *cn = (const WS_XML_COMMENT_NODE *)node;
        writer_close_start_tag(w);
        if (w->DomBuf) {
          WS_DOM_NODE *dn = dom_alloc_node(w->DomBuf, WS_XML_NODE_TYPE_COMMENT);
          if (!dn) return E_OUTOFMEMORY;
          WS_XML_STRING *cs = heap_dup_xml_str(
            w->DomBuf->Heap, cn->value.bytes, cn->value.length
          );
          if (cs) dn->Pub.Comment.value = *cs;
          dn->Parent = w->DomParent;
          dn->Depth = w->Depth;
          dom_insert_before(w->DomCursor, dn);
          return S_OK;
        }

        writer_emit_str(w, "<!--");
        writer_emit_raw(w, cn->value.bytes, cn->value.length);
        return writer_emit_str(w, "-->");
      }

    case WS_XML_NODE_TYPE_BOF:
    case WS_XML_NODE_TYPE_EOF:
      return S_OK;

    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsCopyNode(
  void *writer, void *reader, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  WS_XML_READER_OBJECT *r = reader;
  if (!w || w->Magic != WRITER_MAGIC || !r || r->Magic != READER_MAGIC) {
    return E_INVALIDARG;
  }

  if (!r->Cur) {
    return S_OK;
  }

  if (r->Cur->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
    ULONG depth = 0;
    do {
      DWORD nt = r->Cur->Pub.Base.nodeType;
      HRESULT hr = WsWriteNode(w, &r->Cur->Pub.Base, error);
      if (FAILED(hr)) return hr;
      if (nt == WS_XML_NODE_TYPE_ELEMENT) {
        depth++;
      }
      else if (nt == WS_XML_NODE_TYPE_END_ELEMENT) {
        depth--;
      }

      if (!r->Cur->Next) break;
      r->Cur = r->Cur->Next;
    } while (depth > 0 && r->Cur->Pub.Base.nodeType != WS_XML_NODE_TYPE_EOF);
    return S_OK;
  }

  HRESULT hr = WsWriteNode(w, &r->Cur->Pub.Base, error);
  if (SUCCEEDED(hr) && r->Cur->Next) {
    r->Cur = r->Cur->Next;
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsWriteXmlBuffer(
  void *writer, void *xml_buffer, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  WS_XML_BUFFER_OBJECT *buf = xml_buffer;
  if (!w || w->Magic != WRITER_MAGIC || !buf || buf->Magic != XMLBUF_MAGIC) {
    return E_INVALIDARG;
  }

  for (WS_DOM_NODE *n = buf->Bof->Next; n && n != buf->Eof; n = n->Next) {
    HRESULT hr = WsWriteNode(w, &n->Pub.Base, error);
    if (FAILED(hr)) {
      return hr;
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteXmlBufferToBytes(
  void *writer, void *xml_buffer, const void *encoding,
  const void *properties, ULONG count, void *heap,
  void **bytes_out, ULONG *byte_count_out, void *error
) {
  WS_XML_BUFFER_OBJECT *buf = xml_buffer;
  WS_HEAP_OBJECT *hp = heap;
  if (!buf || buf->Magic != XMLBUF_MAGIC || !hp || hp->Magic != HEAP_MAGIC ||
      !bytes_out || !byte_count_out) {
    return E_INVALIDARG;
  }

  void *w = writer;
  BOOL created = FALSE;
  HRESULT hr = S_OK;
  if (!w) {
    hr = WsCreateWriter(properties, count, &w, error);
    if (FAILED(hr)) return hr;
    created = TRUE;
  }

  WS_XML_WRITER_TEXT_ENCODING def_enc = { { 1 }, WS_CHARSET_UTF8 };
  WS_XML_WRITER_OUTPUT buf_out = { 1 };
  hr = WsSetOutput(
    w, encoding ? encoding : &def_enc, &buf_out, properties, count, error
  );
  if (SUCCEEDED(hr)) {
    hr = WsWriteXmlBuffer(w, buf, error);
  }

  if (SUCCEEDED(hr)) {
    WS_BYTES b = { 0 };
    hr = WsGetWriterProperty(w, 9, &b, sizeof(b), error);
    if (SUCCEEDED(hr)) {
      void *dst = nullptr;
      hr = heap_alloc_raw(hp, b.length ? b.length : 1, &dst, error);
      if (SUCCEEDED(hr)) {
        if (b.length && b.bytes) {
          memcpy(dst, b.bytes, b.length);
        }

        *bytes_out = dst;
        *byte_count_out = b.length;
      }
    }
  }

  if (created) {
    WsFreeWriter(w);
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsStartWriterCanonicalization(
  void *writer, WS_WRITE_CALLBACK write_cb, void *state,
  const void *properties, ULONG count, void *error
) {
  (void)properties;
  (void)count;
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !write_cb) {
    return E_INVALIDARG;
  }

  w->CanonActive = TRUE;
  w->CanonCb = write_cb;
  w->CanonState = state;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsEndWriterCanonicalization(
  void *writer, void *error
) {
  WS_XML_WRITER_OBJECT *w = writer;
  if (!w || w->Magic != WRITER_MAGIC || !w->CanonActive) {
    record_error(error, WS_E_INVALID_OPERATION, L"Canonicalization inactive.");
    return WS_E_INVALID_OPERATION;
  }

  w->CanonActive = FALSE;
  w->CanonCb = nullptr;
  w->CanonState = nullptr;
  return S_OK;
}

/* ===== Typed Serialization APIs ===== */

static HRESULT ws_write_type_internal(
  WS_XML_WRITER_OBJECT *w, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, const void *val, ULONG size, void *error
) {
  (void)mapping;
  if (!w || w->Magic != WRITER_MAGIC) {
    return E_INVALIDARG;
  }

  if (opt == WS_WRITE_REQUIRED_POINTER || opt == WS_WRITE_NILLABLE_POINTER) {
    if (!val || size < sizeof(void *)) {
      return E_INVALIDARG;
    }

    val = *(const void *const *)val;
    if (!val) {
      return (opt == WS_WRITE_NILLABLE_POINTER) ? S_OK : E_INVALIDARG;
    }
  }
  else if (!val && type != 30) {
    return (opt == WS_WRITE_NILLABLE_VALUE) ? S_OK : E_INVALIDARG;
  }

  if (type <= 14) {
    ULONG vsz = value_type_size(type);
    return WsWriteValue(w, type, val, vsz, error);
  }

  switch (type) {
    case 15: /* UNIQUE_ID */
      {
        const WS_UNIQUE_ID *uid = val;
        if (uid->uri.length && uid->uri.chars) {
          return WsWriteChars(w, uid->uri.chars, uid->uri.length, error);
        }

        WS_XML_UNIQUE_ID_TEXT ut;
        ut.text.textType = WS_XML_TEXT_TYPE_UNIQUE_ID;
        ut.value = uid->guid;
        return WsWriteText(w, &ut, error);
      }

    case 16: /* STRING */
      {
        const WS_STRING *s = val;
        return WsWriteChars(w, s->chars, s->length, error);
      }

    case 17: /* WSZ */
      {
        const WCHAR *wsz = *(const WCHAR *const *)val;
        return wsz ? WsWriteChars(w, wsz, (ULONG)lstrlenW(wsz), error) : S_OK;
      }

    case 18: /* BYTES */
      {
        const WS_BYTES *b = val;
        return WsWriteBytes(w, b->bytes, b->length, error);
      }

    case 19: /* XML_STRING */
      {
        const WS_XML_STRING *s = val;
        return WsWriteCharsUtf8(w, s->bytes, s->length, error);
      }

    case 20: /* XML_QNAME */
      {
        const WS_XML_QNAME *q = val;
        return WsWriteQualifiedName(w, nullptr, &q->localName, &q->ns, error);
      }

    case 21: /* XML_BUFFER */
      {
        void *buf = *(void *const *)val;
        return buf ? WsWriteXmlBuffer(w, buf, error) : S_OK;
      }

    case 26: /* STRUCT */
      {
        const WS_STRUCT_DESCRIPTION *sd = desc;
        if (!sd) return E_INVALIDARG;
        const BYTE *base = val;
        for (ULONG i = 0; i < sd->fieldCount; i++) {
          const WS_FIELD_DESCRIPTION *fd = sd->fields[i];
          if (!fd) continue;
          const void *fval = base + fd->offset;
          if (fd->mapping == 1 && fd->localName) {
            HRESULT hr = WsWriteStartAttribute(
              w, nullptr, fd->localName, fd->ns, FALSE, error
            );
            if (FAILED(hr)) return hr;
            hr = ws_write_type_internal(
              w, 2, fd->type, fd->typeDescription,
              (fd->options & 1) ? WS_WRITE_NILLABLE_POINTER
                                : WS_WRITE_REQUIRED_VALUE,
              fval, 8, error
            );
            if (FAILED(hr)) return hr;
            hr = WsWriteEndAttribute(w, error);
            if (FAILED(hr)) return hr;
          }
          else if (fd->mapping == 2 && fd->localName) {
            HRESULT hr = WsWriteStartElement(
              w, nullptr, fd->localName, fd->ns, error
            );
            if (FAILED(hr)) return hr;
            hr = ws_write_type_internal(
              w, 3, fd->type, fd->typeDescription,
              (fd->options & 1) ? WS_WRITE_NILLABLE_POINTER
                                : WS_WRITE_REQUIRED_VALUE,
              fval, 8, error
            );
            if (FAILED(hr)) return hr;
            hr = WsWriteEndElement(w, error);
            if (FAILED(hr)) return hr;
          }
          else if (fd->mapping == 4) {
            HRESULT hr = ws_write_type_internal(
              w, 3, fd->type, fd->typeDescription,
              (fd->options & 1) ? WS_WRITE_NILLABLE_POINTER
                                : WS_WRITE_REQUIRED_VALUE,
              fval, 8, error
            );
            if (FAILED(hr)) return hr;
          }
        }

        return S_OK;
      }

    case 28: /* ENDPOINT_ADDRESS */
      {
        const WS_ENDPOINT_ADDRESS *ea = val;
        WS_XML_STRING addr_el = { 7, (BYTE *)"Address", nullptr, 0 };
        WS_XML_STRING wsa_ns = {
          36, (BYTE *)"http://www.w3.org/2005/08/addressing", nullptr, 0
        };
        HRESULT hr = WsWriteStartElement(w, nullptr, &addr_el, &wsa_ns, error);
        if (FAILED(hr)) return hr;
        hr = WsWriteChars(w, ea->url.chars, ea->url.length, error);
        if (FAILED(hr)) return hr;
        return WsWriteEndElement(w, error);
      }

    case 30: /* VOID */
      return S_OK;

    case 31: /* ENUM */
      {
        const WS_ENUM_DESCRIPTION *ed = desc;
        int ev = *(const int *)val;
        if (ed) {
          for (ULONG i = 0; i < ed->valueCount; i++) {
            if (ed->values[i].value == ev && ed->values[i].name) {
              return WsWriteCharsUtf8(
                w, ed->values[i].name->bytes, ed->values[i].name->length, error
              );
            }
          }
        }

        return WsWriteValue(w, 3, &ev, sizeof(ev), error);
      }

    case 32: /* DURATION */
      return WsWriteValue(w, 15, val, sizeof(WS_DURATION), error);

    default:
      return S_OK;
  }
}

static HRESULT ws_read_type_internal(
  WS_XML_READER_OBJECT *r, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, WS_HEAP_OBJECT *hp, void *val, ULONG size, void *error
) {
  (void)mapping;
  if (!r || r->Magic != READER_MAGIC || (!val && type != 30)) {
    return E_INVALIDARG;
  }

  void *target = val;
  if (opt == WS_READ_REQUIRED_POINTER || opt == WS_READ_OPTIONAL_POINTER ||
      opt == WS_READ_NILLABLE_POINTER) {
    if (!hp || hp->Magic != HEAP_MAGIC || size < sizeof(void *)) {
      return E_INVALIDARG;
    }

    ULONG alloc_sz = value_type_size(type);
    if (!alloc_sz) {
      alloc_sz = (type == 26 && desc)
        ? ((const WS_STRUCT_DESCRIPTION *)desc)->size
        : 64;
    }

    void *p = nullptr;
    HRESULT hr = heap_alloc_raw(hp, alloc_sz, &p, error);
    if (FAILED(hr)) return hr;
    *(void **)val = p;
    target = p;
    size = alloc_sz;
  }

  if (type <= 14) {
    ULONG vsz = value_type_size(type);
    return WsReadValue(r, type, target, vsz, error);
  }

  switch (type) {
    case 15: /* UNIQUE_ID */
      {
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        WS_UNIQUE_ID *uid = target;
        memset(uid, 0, sizeof(*uid));
        parse_guid(txt.Data, txt.Len, &uid->guid);
        if (hp && hp->Magic == HEAP_MAGIC) {
          ULONG wl = utf8_to_utf16_buf(txt.Data, txt.Len, nullptr, 0);
          uid->uri.chars = heap_dup_wstr(hp, nullptr, wl, TRUE);
          if (uid->uri.chars) {
            utf8_to_utf16_buf(txt.Data, txt.Len, uid->uri.chars, wl);
            uid->uri.length = wl;
          }
        }

        dyn_free(&txt);
        return S_OK;
      }

    case 16: /* STRING */
      {
        if (!hp || hp->Magic != HEAP_MAGIC) return E_INVALIDARG;
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        ULONG wl = utf8_to_utf16_buf(txt.Data, txt.Len, nullptr, 0);
        WS_STRING *out = target;
        out->chars = heap_dup_wstr(hp, nullptr, wl, TRUE);
        if (out->chars) {
          utf8_to_utf16_buf(txt.Data, txt.Len, out->chars, wl);
          out->length = wl;
        }

        dyn_free(&txt);
        return out->chars ? S_OK : E_OUTOFMEMORY;
      }

    case 17: /* WSZ */
      {
        if (!hp || hp->Magic != HEAP_MAGIC) return E_INVALIDARG;
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        ULONG wl = utf8_to_utf16_buf(txt.Data, txt.Len, nullptr, 0);
        WCHAR *wsz = heap_dup_wstr(hp, nullptr, wl, TRUE);
        if (wsz) {
          utf8_to_utf16_buf(txt.Data, txt.Len, wsz, wl);
        }

        dyn_free(&txt);
        *(WCHAR **)target = wsz;
        return wsz ? S_OK : E_OUTOFMEMORY;
      }

    case 18: /* BYTES */
      {
        if (!hp || hp->Magic != HEAP_MAGIC) return E_INVALIDARG;
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        ULONG dlen = 0;
        hr = base64_decode(txt.Data, txt.Len, nullptr, 0, &dlen);
        if (SUCCEEDED(hr)) {
          WS_BYTES *out = target;
          out->length = dlen;
          out->bytes = nullptr;
          if (dlen) {
            hr = heap_alloc_raw(hp, dlen, (void **)&out->bytes, error);
            if (SUCCEEDED(hr)) {
              base64_decode(txt.Data, txt.Len, out->bytes, dlen, &dlen);
            }
          }
        }

        dyn_free(&txt);
        return hr;
      }

    case 19: /* XML_STRING */
      {
        if (!hp || hp->Magic != HEAP_MAGIC) return E_INVALIDARG;
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        WS_XML_STRING *dup = heap_dup_xml_str(hp, txt.Data, txt.Len);
        dyn_free(&txt);
        if (!dup) return E_OUTOFMEMORY;
        *(WS_XML_STRING *)target = *dup;
        return S_OK;
      }

    case 20: /* XML_QNAME */
      {
        WS_XML_QNAME *q = target;
        return WsReadQualifiedName(
          r, hp, nullptr, &q->localName, &q->ns, error
        );
      }

    case 21: /* XML_BUFFER */
      return WsReadXmlBuffer(r, hp, (void **)target, error);

    case 26: /* STRUCT */
      {
        const WS_STRUCT_DESCRIPTION *sd = desc;
        if (!sd) return E_INVALIDARG;
        BYTE *base = target;
        memset(base, 0, sd->size);
        for (ULONG i = 0; i < sd->fieldCount; i++) {
          const WS_FIELD_DESCRIPTION *fd = sd->fields[i];
          if (!fd) continue;
          if (fd->mapping == 2 && fd->localName) {
            BOOL found = FALSE;
            WsReadToStartElement(r, fd->localName, fd->ns, &found, error);
            if (found) {
              WsReadStartElement(r, error);
              ws_read_type_internal(
                r, 3, fd->type, fd->typeDescription,
                (fd->options & 1) ? WS_READ_NILLABLE_POINTER
                                  : WS_READ_REQUIRED_VALUE,
                hp, base + fd->offset, 8, error
              );
              WsReadEndElement(r, error);
            }
          }
        }

        return S_OK;
      }

    case 28: /* ENDPOINT_ADDRESS */
      {
        WS_ENDPOINT_ADDRESS *ea = target;
        memset(ea, 0, sizeof(*ea));
        BOOL found = FALSE;
        WS_XML_STRING addr_el = { 7, (BYTE *)"Address", nullptr, 0 };
        WsReadToStartElement(r, &addr_el, nullptr, &found, error);
        if (found) {
          WsReadStartElement(r, error);
          ws_read_type_internal(
            r, 3, 16, nullptr, WS_READ_REQUIRED_VALUE,
            hp, &ea->url, sizeof(ea->url), error
          );
          WsReadEndElement(r, error);
        }

        return S_OK;
      }

    case 30: /* VOID */
      return S_OK;

    case 31: /* ENUM */
      {
        const WS_ENUM_DESCRIPTION *ed = desc;
        WS_DYN_BUF txt = { 0 };
        HRESULT hr = reader_collect_text(r, &txt);
        if (FAILED(hr)) { dyn_free(&txt); return hr; }
        WS_XML_STRING s = { txt.Len, txt.Data, nullptr, 0 };
        if (ed) {
          for (ULONG i = 0; i < ed->valueCount; i++) {
            if (xml_str_eq_raw(ed->values[i].name, &s)) {
              *(int *)target = ed->values[i].value;
              dyn_free(&txt);
              return S_OK;
            }
          }
        }

        INT64 v = 0;
        BOOL ok = parse_i64(txt.Data, txt.Len, &v);
        dyn_free(&txt);
        if (!ok) return WS_E_INVALID_FORMAT;
        *(int *)target = (int)v;
        return S_OK;
      }

    case 32: /* DURATION */
      memset(target, 0, sizeof(WS_DURATION));
      return S_OK;

    default:
      return S_OK;
  }
}

WS_EXPORT HRESULT WINAPI WsWriteType(
  void *writer, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, const void *value, ULONG size, void *error
) {
  return ws_write_type_internal(
    writer, mapping, type, desc, opt, value, size, error
  );
}

WS_EXPORT HRESULT WINAPI WsReadType(
  void *reader, DWORD mapping, DWORD type, const void *desc,
  DWORD opt, void *heap, void *value, ULONG size, void *error
) {
  return ws_read_type_internal(
    reader, mapping, type, desc, opt, heap, value, size, error
  );
}

WS_EXPORT HRESULT WINAPI WsWriteElement(
  void *writer, const void *elem_desc, DWORD opt,
  const void *value, ULONG size, void *error
) {
  const WS_ELEMENT_DESCRIPTION *ed = elem_desc;
  if (!writer || !ed) {
    return E_INVALIDARG;
  }

  if (ed->elementLocalName) {
    HRESULT hr = WsWriteStartElement(
      writer, nullptr, ed->elementLocalName, ed->elementNs, error
    );
    if (FAILED(hr)) return hr;
  }

  HRESULT hr = ws_write_type_internal(
    writer, 3, ed->type, ed->typeDescription, opt, value, size, error
  );
  if (SUCCEEDED(hr) && ed->elementLocalName) {
    hr = WsWriteEndElement(writer, error);
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsReadElement(
  void *reader, const void *elem_desc, DWORD opt,
  void *heap, void *value, ULONG size, void *error
) {
  const WS_ELEMENT_DESCRIPTION *ed = elem_desc;
  if (!reader || !ed) {
    return E_INVALIDARG;
  }

  if (ed->elementLocalName) {
    BOOL found = FALSE;
    HRESULT hr = WsReadToStartElement(
      reader, ed->elementLocalName, ed->elementNs, &found, error
    );
    if (FAILED(hr)) return hr;
    if (!found) {
      if (opt == WS_READ_OPTIONAL_POINTER || opt == WS_READ_NILLABLE_POINTER) {
        if (value && size >= sizeof(void *)) {
          *(void **)value = nullptr;
        }

        return S_OK;
      }

      return WS_E_INVALID_FORMAT;
    }

    hr = WsReadStartElement(reader, error);
    if (FAILED(hr)) return hr;
  }

  HRESULT hr = ws_read_type_internal(
    reader, 3, ed->type, ed->typeDescription, opt, heap, value, size, error
  );
  if (SUCCEEDED(hr) && ed->elementLocalName) {
    hr = WsReadEndElement(reader, error);
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsWriteAttribute(
  void *writer, const void *attr_desc, DWORD opt,
  const void *value, ULONG size, void *error
) {
  const WS_ATTRIBUTE_DESCRIPTION *ad = attr_desc;
  if (!writer || !ad || !ad->attributeLocalName) {
    return E_INVALIDARG;
  }

  HRESULT hr = WsWriteStartAttribute(
    writer, nullptr, ad->attributeLocalName, ad->attributeNs, FALSE, error
  );
  if (FAILED(hr)) return hr;
  hr = ws_write_type_internal(
    writer, 2, ad->type, ad->typeDescription, opt, value, size, error
  );
  if (SUCCEEDED(hr)) {
    hr = WsWriteEndAttribute(writer, error);
  }

  return hr;
}

WS_EXPORT HRESULT WINAPI WsReadAttribute(
  void *reader, const void *attr_desc, DWORD opt,
  void *heap, void *value, ULONG size, void *error
) {
  const WS_ATTRIBUTE_DESCRIPTION *ad = attr_desc;
  if (!reader || !ad || !ad->attributeLocalName) {
    return E_INVALIDARG;
  }

  ULONG idx = 0;
  BOOL req = (opt == WS_READ_REQUIRED_VALUE || opt == WS_READ_REQUIRED_POINTER);
  HRESULT hr = WsFindAttribute(
    reader, ad->attributeLocalName, ad->attributeNs, req, &idx, error
  );
  if (FAILED(hr)) return hr;
  if (hr == S_FALSE) {
    if (value && size >= sizeof(void *)) {
      *(void **)value = nullptr;
    }

    return S_OK;
  }

  hr = WsReadStartAttribute(reader, idx, error);
  if (FAILED(hr)) return hr;
  hr = ws_read_type_internal(
    reader, 2, ad->type, ad->typeDescription, opt, heap, value, size, error
  );
  WsReadEndAttribute(reader, nullptr);
  return hr;
}

/* ===== Message APIs ===== */

static void message_clear_headers(WS_MESSAGE_OBJECT *m)
{
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    dyn_free(&m->Headers[i].RawValue);
    memset(&m->Headers[i], 0, sizeof(m->Headers[i]));
  }
}

static HRESULT message_init_buffers(WS_MESSAGE_OBJECT *m, void *error)
{
  if (!m->Heap) {
    void *hp = nullptr;
    HRESULT hr = WsCreateHeap(0, 0, nullptr, 0, &hp, error);
    if (FAILED(hr)) return hr;
    m->Heap = hp;
  }
  else {
    WsResetHeap(m->Heap, nullptr);
  }

  HRESULT hr = xmlbuf_create_internal(m->Heap, &m->HeaderBuf, error);
  if (FAILED(hr)) return hr;
  hr = xmlbuf_create_internal(m->Heap, &m->BodyBuf, error);
  if (FAILED(hr)) return hr;

  if (!m->BodyReader) {
    void *r = nullptr;
    hr = WsCreateReader(nullptr, 0, &r, error);
    if (FAILED(hr)) return hr;
    m->BodyReader = r;
  }

  if (!m->BodyWriter) {
    void *w = nullptr;
    hr = WsCreateWriter(nullptr, 0, &w, error);
    if (FAILED(hr)) return hr;
    m->BodyWriter = w;
  }

  WsSetInputToBuffer(m->BodyReader, m->BodyBuf, nullptr, 0, nullptr);
  WsSetOutputToBuffer(m->BodyWriter, m->BodyBuf, nullptr, 0, nullptr);
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateMessage(
  DWORD env_ver, DWORD addr_ver, const void *properties,
  ULONG count, void **message, void *error
) {
  if (!message || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateMessage args.");
    return E_INVALIDARG;
  }

  WS_MESSAGE_OBJECT *m = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m)
  );
  if (!m) {
    return E_OUTOFMEMORY;
  }

  m->Magic = MSG_MAGIC;
  m->State = WS_MESSAGE_STATE_EMPTY;
  m->EnvelopeVersion = env_ver ? env_ver : 2;
  m->AddressingVersion = addr_ver ? addr_ver : 2;
  m->MaxProcessedHeaders = WS_MAX_HEADERS;
  m->ProtectionLevel = 1;

  HRESULT hr = message_init_buffers(m, error);
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, m);
    return hr;
  }

  const WS_PROP_ENTRY *props = properties;
  for (ULONG i = 0; i < count; i++) {
    if (props[i].id == 13 && props[i].value &&
        props[i].valueSize == sizeof(ULONG)) {
      m->MaxProcessedHeaders = *(const ULONG *)props[i].value;
    }
  }

  *message = m;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateMessageForChannel(
  void *channel, const void *properties, ULONG count,
  void **message, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid channel handle.");
    return E_INVALIDARG;
  }

  return WsCreateMessage(
    ch->EnvelopeVersion, ch->AddressingVersion, properties, count,
    message, error
  );
}

WS_EXPORT HRESULT WINAPI WsResetMessage(void *message, void *error)
{
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid message handle.");
    return E_INVALIDARG;
  }

  message_clear_headers(m);
  dyn_free(&m->WireBuf);
  if (m->Username) {
    HeapFree(GetProcessHeap(), 0, m->Username);
    m->Username = nullptr;
  }

  m->State = WS_MESSAGE_STATE_EMPTY;
  m->IsAddressed = FALSE;
  m->IsFault = FALSE;
  m->ExtReader = nullptr;
  m->ExtWriter = nullptr;
  m->DoneCb = nullptr;
  m->DoneState = nullptr;
  return message_init_buffers(m, error);
}

WS_EXPORT void WINAPI WsFreeMessage(void *message)
{
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    return;
  }

  message_clear_headers(m);
  dyn_free(&m->WireBuf);
  if (m->Username) {
    HeapFree(GetProcessHeap(), 0, m->Username);
  }

  if (m->BodyReader) {
    WsFreeReader(m->BodyReader);
  }

  if (m->BodyWriter) {
    WsFreeWriter(m->BodyWriter);
  }

  if (m->Heap) {
    WsFreeHeap(m->Heap);
  }

  m->Magic = 0;
  HeapFree(GetProcessHeap(), 0, m);
}

WS_EXPORT HRESULT WINAPI WsInitializeMessage(
  void *message, DWORD init, void *source_message, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid message handle.");
    return E_INVALIDARG;
  }

  if (m->State != WS_MESSAGE_STATE_EMPTY) {
    record_error(error, WS_E_INVALID_OPERATION, L"Message not empty.");
    return WS_E_INVALID_OPERATION;
  }

  m->State = WS_MESSAGE_STATE_INITIALIZED;
  if (init == 4) {
    m->IsFault = TRUE;
  }

  WS_MESSAGE_OBJECT *src = source_message;
  if (src && src->Magic == MSG_MAGIC && (init == 1 || init == 3 || init == 4)) {
    for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
      if (!src->Headers[i].Used) continue;
      if (init == 1 ||
          (src->Headers[i].StdType == 3 && (init == 3 || init == 4))) {
        m->Headers[i] = src->Headers[i];
        m->Headers[i].RawValue.Data = nullptr;
        m->Headers[i].RawValue.Len = 0;
        m->Headers[i].RawValue.Cap = 0;
        if (src->Headers[i].RawValue.Len) {
          dyn_append(
            &m->Headers[i].RawValue, src->Headers[i].RawValue.Data,
            src->Headers[i].RawValue.Len
          );
        }

        if (init != 1 && src->Headers[i].StdType == 3) {
          m->Headers[i].StdType = 4; /* MessageID -> RelatesTo */
        }
      }
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetMessageProperty(
  void *message, DWORD id, void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = m->State;
      return S_OK;

    case 1:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->Heap;
      return S_OK;

    case 2:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = m->EnvelopeVersion;
      return S_OK;

    case 3:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = m->AddressingVersion;
      return S_OK;

    case 4:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->HeaderBuf;
      return S_OK;

    case 6:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->ExtReader ? m->ExtReader : m->BodyReader;
      return S_OK;

    case 7:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->ExtWriter ? m->ExtWriter : m->BodyWriter;
      return S_OK;

    case 8:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = m->IsAddressed;
      return S_OK;

    case 12:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = m->IsFault;
      return S_OK;

    case 13:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = m->MaxProcessedHeaders;
      return S_OK;

    case 20:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->SecurityContext;
      return S_OK;

    case 21:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = m->ProtectionLevel;
      return S_OK;

    default:
      record_error(error, E_INVALIDARG, L"Unknown message property id.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetMessageProperty(
  void *message, DWORD id, const void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 12:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      m->IsFault = *(const BOOL *)value;
      return S_OK;

    case 13:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      m->MaxProcessedHeaders = *(const ULONG *)value;
      return S_OK;

    case 21:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      m->ProtectionLevel = *(const DWORD *)value;
      return S_OK;

    default:
      record_error(error, E_INVALIDARG, L"Cannot set message property.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetHeader(
  void *message, DWORD header_type, DWORD value_type, DWORD write_opt,
  const void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !value) {
    return E_INVALIDARG;
  }

  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && !m->Headers[i].IsCustom &&
        !m->Headers[i].IsMapped && m->Headers[i].StdType == header_type) {
      slot = &m->Headers[i];
      break;
    }

    if (!m->Headers[i].Used && !slot) {
      slot = &m->Headers[i];
    }
  }

  if (!slot) {
    return WS_E_QUOTA_EXCEEDED;
  }

  WS_XML_BUFFER_OBJECT *hb = nullptr;
  HRESULT hr = xmlbuf_create_internal(m->Heap, &hb, error);
  if (FAILED(hr)) return hr;

  void *w = nullptr;
  hr = WsCreateWriter(nullptr, 0, &w, error);
  if (FAILED(hr)) return hr;
  WsSetOutputToBuffer(w, hb, nullptr, 0, error);
  hr = ws_write_type_internal(
    w, 3, value_type, nullptr, write_opt, value, size, error
  );
  WsFreeWriter(w);
  if (FAILED(hr)) return hr;

  slot->Used = TRUE;
  slot->IsCustom = FALSE;
  slot->IsMapped = FALSE;
  slot->StdType = header_type;
  slot->ValueType = value_type;
  slot->XmlBuf = hb;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetHeader(
  void *message, DWORD header_type, DWORD value_type, DWORD read_opt,
  void *heap, void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !value) {
    return E_INVALIDARG;
  }

  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && !m->Headers[i].IsCustom &&
        !m->Headers[i].IsMapped && m->Headers[i].StdType == header_type) {
      slot = &m->Headers[i];
      break;
    }
  }

  if (!slot || !slot->XmlBuf) {
    if (read_opt == WS_READ_OPTIONAL_POINTER ||
        read_opt == WS_READ_NILLABLE_POINTER) {
      if (size >= sizeof(void *)) {
        *(void **)value = nullptr;
      }

      return S_OK;
    }

    record_error(error, WS_E_INVALID_FORMAT, L"Standard header not found.");
    return WS_E_INVALID_FORMAT;
  }

  void *r = nullptr;
  HRESULT hr = WsCreateReader(nullptr, 0, &r, error);
  if (FAILED(hr)) return hr;
  WsSetInputToBuffer(r, slot->XmlBuf, nullptr, 0, error);
  WsReadNode(r, error);
  hr = ws_read_type_internal(
    r, 3, value_type, nullptr, read_opt,
    heap ? heap : m->Heap, value, size, error
  );
  WsFreeReader(r);
  return hr;
}

WS_EXPORT HRESULT WINAPI WsRemoveHeader(
  void *message, DWORD header_type, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid message handle.");
    return E_INVALIDARG;
  }

  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && !m->Headers[i].IsCustom &&
        !m->Headers[i].IsMapped && m->Headers[i].StdType == header_type) {
      dyn_free(&m->Headers[i].RawValue);
      memset(&m->Headers[i], 0, sizeof(m->Headers[i]));
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAddressMessage(
  void *message, const void *address, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  const WS_ENDPOINT_ADDRESS *ea = address;
  if (!m || m->Magic != MSG_MAGIC || !ea) {
    record_error(error, E_INVALIDARG, L"Invalid WsAddressMessage args.");
    return E_INVALIDARG;
  }

  if (ea->url.chars && ea->url.length) {
    HRESULT hr = WsSetHeader(
      m, 2, 16, WS_WRITE_REQUIRED_VALUE, &ea->url, sizeof(ea->url), error
    );
    if (FAILED(hr)) return hr;
  }

  m->IsAddressed = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAddCustomHeader(
  void *message, const void *description, DWORD option,
  const void *value, ULONG size, ULONG attributes, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  const WS_ELEMENT_DESCRIPTION *ed = description;
  if (!m || m->Magic != MSG_MAGIC || !ed || (size && !value)) {
    record_error(error, E_INVALIDARG, L"Invalid custom header parameters.");
    return E_INVALIDARG;
  }

  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (!m->Headers[i].Used) {
      slot = &m->Headers[i];
      break;
    }
  }

  if (!slot) {
    return WS_E_QUOTA_EXCEEDED;
  }

  WS_XML_BUFFER_OBJECT *hb = nullptr;
  HRESULT hr = xmlbuf_create_internal(m->Heap, &hb, error);
  if (FAILED(hr)) return hr;

  void *w = nullptr;
  hr = WsCreateWriter(nullptr, 0, &w, error);
  if (FAILED(hr)) return hr;
  WsSetOutputToBuffer(w, hb, nullptr, 0, error);
  hr = WsWriteElement(w, ed, option, value, size, error);
  WsFreeWriter(w);
  if (FAILED(hr)) return hr;

  slot->Used = TRUE;
  slot->IsCustom = TRUE;
  slot->MustUnderstand =
    (attributes & WS_MUST_UNDERSTAND_HEADER_ATTRIBUTE) != 0;
  slot->Relay = (attributes & WS_RELAY_HEADER_ATTRIBUTE) != 0;
  slot->Understood = FALSE;
  if (ed->elementLocalName) {
    WS_XML_STRING *d = heap_dup_xml_str(
      m->Heap, ed->elementLocalName->bytes, ed->elementLocalName->length
    );
    if (d) slot->Name = *d;
  }

  if (ed->elementNs) {
    WS_XML_STRING *d = heap_dup_xml_str(
      m->Heap, ed->elementNs->bytes, ed->elementNs->length
    );
    if (d) slot->Ns = *d;
  }

  slot->XmlBuf = hb;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetCustomHeader(
  void *message, const void *description, DWORD repeating_opt,
  ULONG index, DWORD read_opt, void *heap, void *value,
  ULONG size, ULONG *header_attrs, void *error
) {
  (void)repeating_opt;
  WS_MESSAGE_OBJECT *m = message;
  const WS_ELEMENT_DESCRIPTION *ed = description;
  if (!m || m->Magic != MSG_MAGIC || !ed || !value) {
    return E_INVALIDARG;
  }

  ULONG seen = 0;
  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (!m->Headers[i].Used || !m->Headers[i].IsCustom) continue;
    if (ed->elementLocalName &&
        !xml_str_eq_raw(&m->Headers[i].Name, ed->elementLocalName)) {
      continue;
    }

    if (ed->elementNs && !xml_str_eq_raw(&m->Headers[i].Ns, ed->elementNs)) {
      continue;
    }

    if (seen == index) {
      slot = &m->Headers[i];
      break;
    }

    seen++;
  }

  if (!slot) {
    if (read_opt == WS_READ_OPTIONAL_POINTER ||
        read_opt == WS_READ_NILLABLE_POINTER) {
      if (size >= sizeof(void *)) *(void **)value = nullptr;
      return S_OK;
    }

    return WS_E_INVALID_FORMAT;
  }

  if (header_attrs) {
    *header_attrs =
      (slot->MustUnderstand ? WS_MUST_UNDERSTAND_HEADER_ATTRIBUTE : 0) |
                    (slot->Relay ? WS_RELAY_HEADER_ATTRIBUTE : 0);
  }

  slot->Understood = TRUE;
  void *r = nullptr;
  HRESULT hr = WsCreateReader(nullptr, 0, &r, error);
  if (FAILED(hr)) return hr;
  WsSetInputToBuffer(r, slot->XmlBuf, nullptr, 0, error);
  hr = WsReadElement(
    r, ed, read_opt, heap ? heap : m->Heap, value, size, error
  );
  WsFreeReader(r);
  return hr;
}

WS_EXPORT HRESULT WINAPI WsRemoveCustomHeader(
  void *message, const void *local_name, const void *ns, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !local_name) {
    record_error(error, E_INVALIDARG, L"Invalid WsRemoveCustomHeader args.");
    return E_INVALIDARG;
  }

  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && m->Headers[i].IsCustom &&
        xml_str_eq_raw(&m->Headers[i].Name, local_name) &&
        (!ns || xml_str_eq_raw(&m->Headers[i].Ns, ns))) {
      dyn_free(&m->Headers[i].RawValue);
      memset(&m->Headers[i], 0, sizeof(m->Headers[i]));
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAddMappedHeader(
  void *message, const void *header_name, DWORD value_type,
  DWORD write_opt, const void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  const WS_XML_STRING *hn = header_name;
  if (!m || m->Magic != MSG_MAGIC || !hn || !value) {
    return E_INVALIDARG;
  }

  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (!m->Headers[i].Used) {
      slot = &m->Headers[i];
      break;
    }
  }

  if (!slot) return WS_E_QUOTA_EXCEEDED;
  WS_XML_BUFFER_OBJECT *hb = nullptr;
  HRESULT hr = xmlbuf_create_internal(m->Heap, &hb, error);
  if (FAILED(hr)) return hr;

  void *w = nullptr;
  hr = WsCreateWriter(nullptr, 0, &w, error);
  if (FAILED(hr)) return hr;
  WsSetOutputToBuffer(w, hb, nullptr, 0, error);
  hr = ws_write_type_internal(
    w, 3, value_type, nullptr, write_opt, value, size, error
  );
  WsFreeWriter(w);
  if (FAILED(hr)) return hr;

  slot->Used = TRUE;
  slot->IsMapped = TRUE;
  WS_XML_STRING *dn = heap_dup_xml_str(m->Heap, hn->bytes, hn->length);
  if (dn) slot->Name = *dn;
  slot->ValueType = value_type;
  slot->XmlBuf = hb;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetMappedHeader(
  void *message, const void *header_name, DWORD repeating_opt,
  ULONG index, DWORD value_type, DWORD read_opt, void *heap,
  void *value, ULONG size, void *error
) {
  (void)repeating_opt;
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !header_name || !value) {
    return E_INVALIDARG;
  }

  ULONG seen = 0;
  WS_HEADER_ITEM *slot = nullptr;
  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (!m->Headers[i].Used || !m->Headers[i].IsMapped) continue;
    if (!xml_str_eq_raw(&m->Headers[i].Name, header_name)) continue;
    if (seen == index) {
      slot = &m->Headers[i];
      break;
    }

    seen++;
  }

  if (!slot) {
    if (read_opt == WS_READ_OPTIONAL_POINTER ||
        read_opt == WS_READ_NILLABLE_POINTER) {
      if (size >= sizeof(void *)) *(void **)value = nullptr;
      return S_OK;
    }

    return WS_E_INVALID_FORMAT;
  }

  void *r = nullptr;
  HRESULT hr = WsCreateReader(nullptr, 0, &r, error);
  if (FAILED(hr)) return hr;
  WsSetInputToBuffer(r, slot->XmlBuf, nullptr, 0, error);
  WsReadNode(r, error);
  hr = ws_read_type_internal(
    r, 3, value_type, nullptr, read_opt,
    heap ? heap : m->Heap, value, size, error
  );
  WsFreeReader(r);
  return hr;
}

WS_EXPORT HRESULT WINAPI WsRemoveMappedHeader(
  void *message, const void *header_name, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !header_name) {
    record_error(error, E_INVALIDARG, L"Invalid WsRemoveMappedHeader args.");
    return E_INVALIDARG;
  }

  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && m->Headers[i].IsMapped &&
        xml_str_eq_raw(&m->Headers[i].Name, header_name)) {
      dyn_free(&m->Headers[i].RawValue);
      memset(&m->Headers[i], 0, sizeof(m->Headers[i]));
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetHeaderAttributes(
  void *message, void *reader, ULONG *header_attrs, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  WS_XML_READER_OBJECT *r = reader;
  if (!m || m->Magic != MSG_MAGIC || !r || r->Magic != READER_MAGIC ||
      !header_attrs) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetHeaderAttributes args.");
    return E_INVALIDARG;
  }

  ULONG flags = 0;
  WS_XML_STRING mu = { 14, (BYTE *)"mustUnderstand", nullptr, 0 };
  WS_XML_STRING rl = { 5, (BYTE *)"relay", nullptr, 0 };
  ULONG idx = 0;
  if (WsFindAttribute(r, &mu, nullptr, FALSE, &idx, nullptr) == S_OK) {
    BOOL v = FALSE;
    if (SUCCEEDED(WsReadStartAttribute(r, idx, nullptr))) {
      WsReadValue(r, 0, &v, sizeof(v), nullptr);
      WsReadEndAttribute(r, nullptr);
      if (v) flags |= WS_MUST_UNDERSTAND_HEADER_ATTRIBUTE;
    }
  }

  if (WsFindAttribute(r, &rl, nullptr, FALSE, &idx, nullptr) == S_OK) {
    BOOL v = FALSE;
    if (SUCCEEDED(WsReadStartAttribute(r, idx, nullptr))) {
      WsReadValue(r, 0, &v, sizeof(v), nullptr);
      WsReadEndAttribute(r, nullptr);
      if (v) flags |= WS_RELAY_HEADER_ATTRIBUTE;
    }
  }

  *header_attrs = flags;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsMarkHeaderAsUnderstood(
  void *message, const void *header_pos, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  const WS_XML_NODE_POSITION *pos = header_pos;
  if (!m || m->Magic != MSG_MAGIC || !pos || !pos->node) {
    record_error(error, E_INVALIDARG, L"Invalid WsMarkHeaderAsUnderstood.");
    return E_INVALIDARG;
  }

  WS_DOM_NODE *n = pos->node;
  if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT) {
    for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
      if (m->Headers[i].Used && m->Headers[i].IsCustom &&
          xml_str_eq_raw(&m->Headers[i].Name, n->Pub.Elem.localName)) {
        m->Headers[i].Understood = TRUE;
      }
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCheckMustUnderstandHeaders(
  void *message, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
    if (m->Headers[i].Used && m->Headers[i].MustUnderstand &&
        !m->Headers[i].Understood) {
      record_error(
        error, WS_E_INVALID_FORMAT, L"Unprocessed mustUnderstand header."
      );
      return WS_E_INVALID_FORMAT;
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteEnvelopeStart(
  void *message, void *writer, void (CALLBACK *done_cb)(void *),
  void *done_state, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  WS_XML_WRITER_OBJECT *w = writer;
  if (!m || m->Magic != MSG_MAGIC || !w || w->Magic != WRITER_MAGIC) {
    return E_INVALIDARG;
  }

  m->ExtWriter = w;
  m->DoneCb = done_cb;
  m->DoneState = done_state;
  m->State = WS_MESSAGE_STATE_WRITING;

  if (m->EnvelopeVersion != 3) {
    const char *ns_lit = (m->EnvelopeVersion == 1)
      ? "http://schemas.xmlsoap.org/soap/envelope/"
      : "http://www.w3.org/2003/05/soap-envelope";
    WS_XML_STRING pfx = { 1, (BYTE *)"s", nullptr, 0 };
    WS_XML_STRING env = { 8, (BYTE *)"Envelope", nullptr, 0 };
    WS_XML_STRING hdr = { 6, (BYTE *)"Header", nullptr, 0 };
    WS_XML_STRING body = { 4, (BYTE *)"Body", nullptr, 0 };
    WS_XML_STRING sns = { (ULONG)strlen(ns_lit), (BYTE *)ns_lit, nullptr, 0 };

    HRESULT hr = WsWriteStartElement(w, &pfx, &env, &sns, error);
    if (FAILED(hr)) return hr;

    BOOL has_hdrs = FALSE;
    for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
      if (m->Headers[i].Used && !m->Headers[i].IsMapped) {
        has_hdrs = TRUE;
        break;
      }
    }

    if (has_hdrs) {
      WsWriteStartElement(w, &pfx, &hdr, &sns, error);
      for (ULONG i = 0; i < WS_MAX_HEADERS; i++) {
        if (!m->Headers[i].Used || m->Headers[i].IsMapped ||
            !m->Headers[i].XmlBuf) {
          continue;
        }

        if (m->Headers[i].IsCustom) {
          WsWriteXmlBuffer(w, m->Headers[i].XmlBuf, error);
        }
        else {
          static const char *std_names[] = {
            "", "Action", "To", "MessageID", "RelatesTo",
            "From", "ReplyTo", "FaultTo"
          };
          DWORD st = m->Headers[i].StdType;
          if (st >= 1 && st <= 7) {
            WS_XML_STRING a_pfx = { 1, (BYTE *)"a", nullptr, 0 };
            WS_XML_STRING a_loc = {
              (ULONG)strlen(std_names[st]), (BYTE *)std_names[st], nullptr, 0
            };
            WS_XML_STRING a_ns = {
              36, (BYTE *)"http://www.w3.org/2005/08/addressing", nullptr, 0
            };
            WsWriteStartElement(w, &a_pfx, &a_loc, &a_ns, error);
            WsWriteXmlBuffer(w, m->Headers[i].XmlBuf, error);
            WsWriteEndElement(w, error);
          }
        }
      }

      WsWriteEndElement(w, error);
    }

    return WsWriteStartElement(w, &pfx, &body, &sns, error);
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteEnvelopeEnd(void *message, void *error)
{
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || m->State != WS_MESSAGE_STATE_WRITING) {
    record_error(error, WS_E_INVALID_OPERATION, L"Message not writing.");
    return WS_E_INVALID_OPERATION;
  }

  WS_XML_WRITER_OBJECT *w = m->ExtWriter ? m->ExtWriter : m->BodyWriter;
  if (m->EnvelopeVersion != 3 && w) {
    WsWriteEndElement(w, error);
    WsWriteEndElement(w, error);
  }

  m->State = WS_MESSAGE_STATE_DONE;
  if (m->DoneCb) {
    m->DoneCb(m->DoneState);
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadEnvelopeStart(
  void *message, void *reader, void (CALLBACK *done_cb)(void *),
  void *done_state, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  WS_XML_READER_OBJECT *r = reader;
  if (!m || m->Magic != MSG_MAGIC || !r || r->Magic != READER_MAGIC) {
    return E_INVALIDARG;
  }

  m->ExtReader = r;
  m->DoneCb = done_cb;
  m->DoneState = done_state;
  m->State = WS_MESSAGE_STATE_READING;

  if (m->EnvelopeVersion != 3) {
    WS_XML_STRING env = { 8, (BYTE *)"Envelope", nullptr, 0 };
    WS_XML_STRING hdr = { 6, (BYTE *)"Header", nullptr, 0 };
    WS_XML_STRING body = { 4, (BYTE *)"Body", nullptr, 0 };
    BOOL found = FALSE;
    WsReadToStartElement(r, &env, nullptr, &found, error);
    if (found) {
      WsReadStartElement(r, error);
      WsReadToStartElement(r, &hdr, nullptr, &found, error);
      if (found) {
        WsSkipNode(r, error);
      }

      WsReadToStartElement(r, &body, nullptr, &found, error);
      if (found) {
        WsReadStartElement(r, error);
      }
    }
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadEnvelopeEnd(void *message, void *error)
{
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || m->State != WS_MESSAGE_STATE_READING) {
    record_error(error, WS_E_INVALID_OPERATION, L"Message not reading.");
    return WS_E_INVALID_OPERATION;
  }

  WS_XML_READER_OBJECT *r = m->ExtReader ? m->ExtReader : m->BodyReader;
  if (m->EnvelopeVersion != 3 && r) {
    WsReadEndElement(r, nullptr);
    WsReadEndElement(r, nullptr);
  }

  m->State = WS_MESSAGE_STATE_DONE;
  if (m->DoneCb) {
    m->DoneCb(m->DoneState);
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteBody(
  void *message, const void *body_desc, DWORD write_opt,
  const void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !body_desc) {
    return E_INVALIDARG;
  }

  WS_XML_WRITER_OBJECT *w = m->ExtWriter ? m->ExtWriter : m->BodyWriter;
  return WsWriteElement(w, body_desc, write_opt, value, size, error);
}

WS_EXPORT HRESULT WINAPI WsReadBody(
  void *message, const void *body_desc, DWORD read_opt,
  void *heap, void *value, ULONG size, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC || !body_desc) {
    return E_INVALIDARG;
  }

  WS_XML_READER_OBJECT *r = m->ExtReader ? m->ExtReader : m->BodyReader;
  return WsReadElement(
    r, body_desc, read_opt, heap ? heap : m->Heap, value, size, error
  );
}

WS_EXPORT HRESULT WINAPI WsFlushBody(
  void *message, ULONG min_size, const void *async_ctx, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  WS_XML_WRITER_OBJECT *w = m->ExtWriter ? m->ExtWriter : m->BodyWriter;
  return w ? WsFlushWriter(w, min_size, async_ctx, error) : S_OK;
}

WS_EXPORT HRESULT WINAPI WsFillBody(
  void *message, ULONG min_size, const void *async_ctx, void *error
) {
  WS_MESSAGE_OBJECT *m = message;
  if (!m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  WS_XML_READER_OBJECT *r = m->ExtReader ? m->ExtReader : m->BodyReader;
  return r ? WsFillReader(r, min_size, async_ctx, error) : S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadEndpointAddressExtension(
  void *reader, void *endpoint_addr, DWORD ext_type, DWORD read_opt,
  void *heap, void *value, ULONG size, void *error
) {
  (void)ext_type;
  WS_ENDPOINT_ADDRESS *ea = endpoint_addr;
  if (!ea || !value) {
    return E_INVALIDARG;
  }

  if (!ea->extensions) {
    if (read_opt == WS_READ_OPTIONAL_POINTER ||
        read_opt == WS_READ_NILLABLE_POINTER) {
      if (size >= sizeof(void *)) *(void **)value = nullptr;
      return S_OK;
    }

    return WS_E_INVALID_FORMAT;
  }

  void *r = reader;
  BOOL created = FALSE;
  HRESULT hr = S_OK;
  if (!r) {
    hr = WsCreateReader(nullptr, 0, &r, error);
    if (FAILED(hr)) return hr;
    created = TRUE;
  }

  hr = WsSetInputToBuffer(r, ea->extensions, nullptr, 0, error);
  if (SUCCEEDED(hr)) {
    hr = WsReadType(r, 1, 21, nullptr, read_opt, heap, value, size, error);
  }

  if (created) WsFreeReader(r);
  return hr;
}

/* ===== Channel & Listener APIs ===== */

static void channel_clear_queue(WS_CHANNEL_OBJECT *ch)
{
  AcquireSRWLockExclusive(&ch->QueueLock);
  WS_QUEUED_MSG *q = ch->QueueHead;
  ch->QueueHead = nullptr;
  ch->QueueTail = nullptr;
  ReleaseSRWLockExclusive(&ch->QueueLock);

  while (q) {
    WS_QUEUED_MSG *next = q->Next;
    if (q->Data) HeapFree(GetProcessHeap(), 0, q->Data);
    HeapFree(GetProcessHeap(), 0, q);
    q = next;
  }
}

static HRESULT channel_enqueue(
  WS_CHANNEL_OBJECT *ch, const BYTE *data, ULONG len
) {
  WS_QUEUED_MSG *qm = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*qm)
  );
  if (!qm) return E_OUTOFMEMORY;
  if (len) {
    qm->Data = HeapAlloc(GetProcessHeap(), 0, len);
    if (!qm->Data) {
      HeapFree(GetProcessHeap(), 0, qm);
      return E_OUTOFMEMORY;
    }

    memcpy(qm->Data, data, len);
    qm->Len = len;
  }

  AcquireSRWLockExclusive(&ch->QueueLock);
  if (ch->QueueTail) {
    ch->QueueTail->Next = qm;
  }
  else {
    ch->QueueHead = qm;
  }

  ch->QueueTail = qm;
  ReleaseSRWLockExclusive(&ch->QueueLock);
  return S_OK;
}

static WS_QUEUED_MSG *channel_dequeue(WS_CHANNEL_OBJECT *ch)
{
  AcquireSRWLockExclusive(&ch->QueueLock);
  WS_QUEUED_MSG *qm = ch->QueueHead;
  if (qm) {
    ch->QueueHead = qm->Next;
    if (!ch->QueueHead) {
      ch->QueueTail = nullptr;
    }
  }

  ReleaseSRWLockExclusive(&ch->QueueLock);
  return qm;
}

static void apply_channel_props(
  WS_CHANNEL_OBJECT *ch, const WS_PROP_ENTRY *props, ULONG count
) {
  for (ULONG i = 0; i < count; i++) {
    if (!props[i].value) continue;
    switch (props[i].id) {
      case 0:
        if (props[i].valueSize == sizeof(ULONG))
          ch->MaxBufferedSize = *(const ULONG *)props[i].value;
        break;
      case 1:
        if (props[i].valueSize == sizeof(ULONG))
          ch->MaxStreamedSize = *(const ULONG *)props[i].value;
        break;
      case 4:
        if (props[i].valueSize == sizeof(DWORD))
          ch->Encoding = *(const DWORD *)props[i].value;
        break;
      case 5:
        if (props[i].valueSize == sizeof(DWORD))
          ch->EnvelopeVersion = *(const DWORD *)props[i].value;
        break;
      case 6:
        if (props[i].valueSize == sizeof(DWORD))
          ch->AddressingVersion = *(const DWORD *)props[i].value;
        break;
      case 10:
        if (props[i].valueSize == sizeof(DWORD))
          ch->IpVersion = *(const DWORD *)props[i].value;
        break;
      case 12:
        if (props[i].valueSize == sizeof(ULONG))
          ch->ConnectTimeout = *(const ULONG *)props[i].value;
        break;
      case 13:
        if (props[i].valueSize == sizeof(ULONG))
          ch->SendTimeout = *(const ULONG *)props[i].value;
        break;
      case 15:
        if (props[i].valueSize == sizeof(ULONG))
          ch->ReceiveTimeout = *(const ULONG *)props[i].value;
        break;
      case 16:
        if (props[i].valueSize == sizeof(ULONG))
          ch->CloseTimeout = *(const ULONG *)props[i].value;
        break;
      case 17:
        if (props[i].valueSize == sizeof(BOOL))
          ch->EnableTimeouts = *(const BOOL *)props[i].value;
        break;
      case 18:
        if (props[i].valueSize == sizeof(DWORD))
          ch->TransferMode = *(const DWORD *)props[i].value;
        break;
      case 24:
        if (props[i].valueSize == sizeof(WS_CUSTOM_CHANNEL_CALLBACKS)) {
          ch->CustomCbs = *(const WS_CUSTOM_CHANNEL_CALLBACKS *)props[i].value;
          ch->HasCustomCbs = TRUE;
        }
        break;
      case 38:
        if (props[i].valueSize == sizeof(DWORD))
          ch->ProtectionLevel = *(const DWORD *)props[i].value;
        break;
      case 39:
        if (props[i].valueSize == sizeof(DWORD))
          ch->CookieMode = *(const DWORD *)props[i].value;
        break;
      case 40:
        if (props[i].valueSize == sizeof(DWORD))
          ch->ProxySettingMode = *(const DWORD *)props[i].value;
        break;
      case 45:
        if (props[i].valueSize == sizeof(BOOL))
          ch->FaultsAsErrors = *(const BOOL *)props[i].value;
        break;
      default:
        break;
    }
  }
}

WS_EXPORT HRESULT WINAPI WsCreateChannel(
  DWORD type, DWORD binding, const void *properties, ULONG count,
  const void *security, void **channel, void *error
) {
  (void)security;
  if (!channel || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateChannel args.");
    return E_INVALIDARG;
  }

  WS_CHANNEL_OBJECT *ch = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ch)
  );
  if (!ch) return E_OUTOFMEMORY;

  ch->Magic = CHAN_MAGIC;
  ch->Type = type;
  ch->Binding = binding;
  ch->State = WS_CHANNEL_STATE_CREATED;
  ch->Encoding = 5;
  ch->EnvelopeVersion = 2;
  ch->AddressingVersion = 2;
  ch->IpVersion = 3;
  ch->MaxBufferedSize = 65536;
  ch->MaxStreamedSize = 65536;
  ch->ConnectTimeout = 60000;
  ch->SendTimeout = 60000;
  ch->ReceiveTimeout = 60000;
  ch->CloseTimeout = 60000;
  ch->EnableTimeouts = TRUE;
  ch->FaultsAsErrors = TRUE;
  ch->ProtectionLevel = 1;
  InitializeSRWLock(&ch->QueueLock);
  apply_channel_props(ch, properties, count);

  if (ch->HasCustomCbs && ch->CustomCbs.createChannelCallback) {
    HRESULT hr = ch->CustomCbs.createChannelCallback(
      type, nullptr, 0, &ch->CustomInstance, error
    );
    if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, ch);
      return hr;
    }
  }

  *channel = ch;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateChannelForListener(
  void *listener, const void *properties, ULONG count,
  void **channel, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid listener handle.");
    return E_INVALIDARG;
  }

  return WsCreateChannel(
    l->Type, l->Binding, properties, count, nullptr, channel, error
  );
}

WS_EXPORT HRESULT WINAPI WsResetChannel(void *channel, void *error)
{
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid channel handle.");
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.resetChannelCallback) {
    HRESULT hr = ch->CustomCbs.resetChannelCallback(ch->CustomInstance, error);
    if (FAILED(hr)) return hr;
  }

  channel_clear_queue(ch);
  if (ch->RemoteUrl) {
    HeapFree(GetProcessHeap(), 0, ch->RemoteUrl);
    ch->RemoteUrl = nullptr;
  }

  ch->Peer = nullptr;
  ch->State = WS_CHANNEL_STATE_CREATED;
  ch->IsSessionShutDown = FALSE;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeChannel(void *channel)
{
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) return;
  if (ch->HasCustomCbs && ch->CustomCbs.freeChannelCallback) {
    ch->CustomCbs.freeChannelCallback(ch->CustomInstance);
  }

  channel_clear_queue(ch);
  if (ch->RemoteUrl) {
    HeapFree(GetProcessHeap(), 0, ch->RemoteUrl);
  }

  ch->Magic = 0;
  HeapFree(GetProcessHeap(), 0, ch);
}

WS_EXPORT HRESULT WINAPI WsOpenChannel(
  void *channel, const void *endpoint_addr,
  const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  const WS_ENDPOINT_ADDRESS *ea = endpoint_addr;
  if (!ch || ch->Magic != CHAN_MAGIC || !ea ||
      !ea->url.chars || !ea->url.length) {
    record_error(error, E_INVALIDARG, L"Invalid WsOpenChannel args.");
    return E_INVALIDARG;
  }

  if (ch->State != WS_CHANNEL_STATE_CREATED) {
    record_error(error, WS_E_INVALID_OPERATION, L"Channel not in created.");
    return WS_E_INVALID_OPERATION;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.openChannelCallback) {
    HRESULT hr = ch->CustomCbs.openChannelCallback(
      ch->CustomInstance, ea, async_ctx, error
    );
    if (FAILED(hr)) return hr;
  }

  ch->RemoteUrl = dup_wstr_proc(ea->url.chars, ea->url.length);
  if (!ch->RemoteUrl) return E_OUTOFMEMORY;

  AcquireSRWLockShared(&g_listener_lock);
  for (WS_LISTENER_OBJECT *l = g_listeners; l; l = l->GlobalNext) {
    if (l->State == WS_LISTENER_STATE_OPEN && l->Url &&
        _wcsicmp(l->Url, ch->RemoteUrl) == 0) {
      AcquireSRWLockExclusive(&l->Lock);
      if (!l->PendingHead) {
        l->PendingHead = ch;
      }

      ReleaseSRWLockExclusive(&l->Lock);
      break;
    }
  }

  ReleaseSRWLockShared(&g_listener_lock);
  ch->State = WS_CHANNEL_STATE_OPEN;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCloseChannel(
  void *channel, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid channel handle.");
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.closeChannelCallback) {
    ch->CustomCbs.closeChannelCallback(ch->CustomInstance, async_ctx, error);
  }

  ch->State = WS_CHANNEL_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAbortChannel(void *channel, void *error)
{
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid channel handle.");
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.abortChannelCallback) {
    ch->CustomCbs.abortChannelCallback(ch->CustomInstance, error);
  }

  ch->State = WS_CHANNEL_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsShutdownSessionChannel(
  void *channel, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.shutdownSessionChannelCallback) {
    HRESULT hr = ch->CustomCbs.shutdownSessionChannelCallback(
      ch->CustomInstance, async_ctx, error
    );
    if (FAILED(hr)) return hr;
  }

  ch->IsSessionShutDown = TRUE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetChannelProperty(
  void *channel, DWORD id, void *value, ULONG size, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC || !value) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.getChannelPropertyCallback) {
    return ch->CustomCbs.getChannelPropertyCallback(
      ch->CustomInstance, id, value, size, error
    );
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->MaxBufferedSize;
      return S_OK;
    case 1:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->MaxStreamedSize;
      return S_OK;
    case 4:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->Encoding;
      return S_OK;
    case 5:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->EnvelopeVersion;
      return S_OK;
    case 6:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->AddressingVersion;
      return S_OK;
    case 8:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->State;
      return S_OK;
    case 10:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->IpVersion;
      return S_OK;
    case 12:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->ConnectTimeout;
      return S_OK;
    case 13:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->SendTimeout;
      return S_OK;
    case 15:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->ReceiveTimeout;
      return S_OK;
    case 16:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = ch->CloseTimeout;
      return S_OK;
    case 17:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = ch->EnableTimeouts;
      return S_OK;
    case 18:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->TransferMode;
      return S_OK;
    case 33:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = ch->IsSessionShutDown;
      return S_OK;
    case 34:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->Type;
      return S_OK;
    case 38:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = ch->ProtectionLevel;
      return S_OK;
    case 45:
      if (size != sizeof(BOOL)) return E_INVALIDARG;
      *(BOOL *)value = ch->FaultsAsErrors;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown channel property id.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetChannelProperty(
  void *channel, DWORD id, const void *value, ULONG size, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC || !value) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.setChannelPropertyCallback) {
    return ch->CustomCbs.setChannelPropertyCallback(
      ch->CustomInstance, id, value, size, error
    );
  }

  WS_PROP_ENTRY entry = { id, (void *)value, size };
  apply_channel_props(ch, &entry, 1);
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsWriteMessageStart(
  void *channel, void *message, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  WS_MESSAGE_OBJECT *m = message;
  if (!ch || ch->Magic != CHAN_MAGIC || !m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->State != WS_CHANNEL_STATE_OPEN) {
    record_error(error, WS_E_INVALID_OPERATION, L"Channel is not open.");
    return WS_E_INVALID_OPERATION;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.writeMessageStartCallback) {
    return ch->CustomCbs.writeMessageStartCallback(
      ch->CustomInstance, m, async_ctx, error
    );
  }

  WS_XML_WRITER_TEXT_ENCODING enc = { { 1 }, WS_CHARSET_UTF8 };
  WS_XML_WRITER_OUTPUT out = { 1 };
  WsSetOutput(m->BodyWriter, &enc, &out, nullptr, 0, error);
  return WsWriteEnvelopeStart(m, m->BodyWriter, nullptr, nullptr, error);
}

WS_EXPORT HRESULT WINAPI WsWriteMessageEnd(
  void *channel, void *message, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  WS_MESSAGE_OBJECT *m = message;
  if (!ch || ch->Magic != CHAN_MAGIC || !m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.writeMessageEndCallback) {
    return ch->CustomCbs.writeMessageEndCallback(
      ch->CustomInstance, m, async_ctx, error
    );
  }

  HRESULT hr = WsWriteEnvelopeEnd(m, error);
  if (FAILED(hr)) return hr;

  WS_BYTES wire = { 0 };
  WsGetWriterProperty(m->BodyWriter, 9, &wire, sizeof(wire), nullptr);
  if (ch->Peer && ch->Peer->Magic == CHAN_MAGIC) {
    return channel_enqueue(ch->Peer, wire.bytes, wire.length);
  }

  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsReadMessageStart(
  void *channel, void *message, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  WS_MESSAGE_OBJECT *m = message;
  if (!ch || ch->Magic != CHAN_MAGIC || !m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->State != WS_CHANNEL_STATE_OPEN) {
    return WS_E_INVALID_OPERATION;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.readMessageStartCallback) {
    return ch->CustomCbs.readMessageStartCallback(
      ch->CustomInstance, m, async_ctx, error
    );
  }

  WS_QUEUED_MSG *qm = channel_dequeue(ch);
  if (!qm) {
    if (ch->IsSessionShutDown) {
      return WS_S_END;
    }

    record_error(error, WS_E_ENDPOINT_UNREACHABLE, L"No incoming message.");
    return WS_E_ENDPOINT_UNREACHABLE;
  }

  dyn_free(&m->WireBuf);
  m->WireBuf.Data = qm->Data;
  m->WireBuf.Len = qm->Len;
  m->WireBuf.Cap = qm->Len;
  HeapFree(GetProcessHeap(), 0, qm);

  WS_XML_READER_TEXT_ENCODING enc = { { 1 }, WS_CHARSET_UTF8 };
  WS_XML_READER_BUFFER_INPUT inp = { { 1 }, m->WireBuf.Data, m->WireBuf.Len };
  HRESULT hr = WsSetInput(m->BodyReader, &enc, &inp, nullptr, 0, error);
  if (FAILED(hr)) return hr;
  return WsReadEnvelopeStart(m, m->BodyReader, nullptr, nullptr, error);
}

WS_EXPORT HRESULT WINAPI WsReadMessageEnd(
  void *channel, void *message, const void *async_ctx, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  WS_MESSAGE_OBJECT *m = message;
  if (!ch || ch->Magic != CHAN_MAGIC || !m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.readMessageEndCallback) {
    return ch->CustomCbs.readMessageEndCallback(
      ch->CustomInstance, m, async_ctx, error
    );
  }

  return WsReadEnvelopeEnd(m, error);
}

WS_EXPORT HRESULT WINAPI WsAbandonMessage(
  void *channel, void *message, void *error
) {
  WS_CHANNEL_OBJECT *ch = channel;
  WS_MESSAGE_OBJECT *m = message;
  if (!ch || ch->Magic != CHAN_MAGIC || !m || m->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (ch->HasCustomCbs && ch->CustomCbs.abandonMessageCallback) {
    return ch->CustomCbs.abandonMessageCallback(ch->CustomInstance, m, error);
  }

  m->State = WS_MESSAGE_STATE_DONE;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsSendMessage(
  void *channel, void *message, const void *msg_desc, DWORD write_opt,
  const void *body_val, ULONG body_size, const void *async_ctx, void *error
) {
  const WS_MESSAGE_DESCRIPTION *md = msg_desc;
  if (!channel || !message || !md) {
    return E_INVALIDARG;
  }

  WS_MESSAGE_OBJECT *m = message;
  if (m->Magic != MSG_MAGIC) return E_INVALIDARG;
  if (m->State == WS_MESSAGE_STATE_EMPTY) {
    WsInitializeMessage(m, 0, nullptr, error);
  }

  if (md->action && md->action->length) {
    WsSetHeader(
      m, 1, 19, WS_WRITE_REQUIRED_VALUE, md->action, sizeof(*md->action), error
    );
  }

  HRESULT hr = WsWriteMessageStart(channel, m, async_ctx, error);
  if (FAILED(hr)) return hr;
  if (md->bodyElementDescription) {
    hr = WsWriteBody(
      m, md->bodyElementDescription, write_opt, body_val, body_size, error
    );
    if (FAILED(hr)) return hr;
  }

  return WsWriteMessageEnd(channel, m, async_ctx, error);
}

WS_EXPORT HRESULT WINAPI WsReceiveMessage(
  void *channel, void *message, const void **msg_descs, ULONG desc_count,
  DWORD recv_opt, DWORD read_opt, void *heap, void *value, ULONG value_size,
  ULONG *matched_index, const void *async_ctx, void *error
) {
  HRESULT hr = WsReadMessageStart(channel, message, async_ctx, error);
  if (hr == WS_S_END && recv_opt == 2) {
    return WS_S_END;
  }

  if (FAILED(hr)) return hr;

  if (matched_index) {
    *matched_index = 0;
  }

  if (desc_count > 0 && msg_descs && msg_descs[0]) {
    const WS_MESSAGE_DESCRIPTION *md = msg_descs[0];
    if (md->bodyElementDescription && value) {
      hr = WsReadBody(
        message, md->bodyElementDescription, read_opt,
        heap, value, value_size, error
      );
      if (FAILED(hr)) return hr;
    }
  }

  return WsReadMessageEnd(channel, message, async_ctx, error);
}

WS_EXPORT HRESULT WINAPI WsSendReplyMessage(
  void *channel, void *reply_msg, const void *msg_desc, DWORD write_opt,
  const void *body_val, ULONG body_size, void *req_msg,
  const void *async_ctx, void *error
) {
  WS_MESSAGE_OBJECT *rep = reply_msg;
  if (!channel || !rep || rep->Magic != MSG_MAGIC || !msg_desc) {
    return E_INVALIDARG;
  }

  if (rep->State == WS_MESSAGE_STATE_EMPTY) {
    WsInitializeMessage(rep, 3, req_msg, error);
  }

  return WsSendMessage(
    channel, reply_msg, msg_desc, write_opt,
    body_val, body_size, async_ctx, error
  );
}

WS_EXPORT HRESULT WINAPI WsRequestReply(
  void *channel, void *req_msg, const void *req_desc, DWORD write_opt,
  const void *req_body, ULONG req_size, void *rep_msg, const void *rep_desc,
  DWORD read_opt, void *heap, void *rep_body, ULONG rep_size,
  const void *async_ctx, void *error
) {
  HRESULT hr = WsSendMessage(
    channel, req_msg, req_desc, write_opt,
    req_body, req_size, async_ctx, error
  );
  if (FAILED(hr)) return hr;

  const void *descs[1] = { rep_desc };
  return WsReceiveMessage(
    channel, rep_msg, descs, rep_desc ? 1 : 0, 1, read_opt,
    heap, rep_body, rep_size, nullptr, async_ctx, error
  );
}

WS_EXPORT HRESULT WINAPI WsSendFaultMessageForError(
  void *channel, void *reply_msg, void *fault_error, HRESULT fault_code,
  DWORD disclosure, void *req_msg, const void *async_ctx, void *error
) {
  WS_MESSAGE_OBJECT *rep = reply_msg;
  if (!channel || !rep || rep->Magic != MSG_MAGIC) {
    return E_INVALIDARG;
  }

  if (rep->State == WS_MESSAGE_STATE_EMPTY) {
    WsInitializeMessage(rep, 4, req_msg, error);
  }

  WS_FAULT fault = { 0 };
  WsCreateFaultFromError(
    fault_error, fault_code, disclosure, rep->Heap, &fault
  );
  WS_XML_STRING fn = { 5, (BYTE *)"Fault", nullptr, 0 };
  WS_XML_STRING sns = {
    39, (BYTE *)"http://www.w3.org/2003/05/soap-envelope", nullptr, 0
  };
  WS_ELEMENT_DESCRIPTION ed = { &fn, &sns, 30, nullptr };
  WS_MESSAGE_DESCRIPTION md = { nullptr, &ed };
  return WsSendMessage(
    channel, reply_msg, &md, WS_WRITE_REQUIRED_VALUE,
    &fault, sizeof(fault), async_ctx, error
  );
}

WS_EXPORT HRESULT WINAPI WsCreateListener(
  DWORD type, DWORD binding, const void *properties, ULONG count,
  const void *security, void **listener, void *error
) {
  (void)security;
  if (!listener || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateListener args.");
    return E_INVALIDARG;
  }

  WS_LISTENER_OBJECT *l = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*l)
  );
  if (!l) return E_OUTOFMEMORY;

  l->Magic = LIST_MAGIC;
  l->Type = type;
  l->Binding = binding;
  l->State = WS_LISTENER_STATE_CREATED;
  l->IpVersion = 3;
  l->ListenBacklog = 128;
  l->ConnectTimeout = 60000;
  l->CloseTimeout = 60000;
  InitializeSRWLock(&l->Lock);

  const WS_PROP_ENTRY *props = properties;
  for (ULONG i = 0; i < count; i++) {
    if (!props[i].value) continue;
    if (props[i].id == 0 && props[i].valueSize == sizeof(ULONG)) {
      l->ListenBacklog = *(const ULONG *)props[i].value;
    }
    else if (props[i].id == 1 && props[i].valueSize == sizeof(DWORD)) {
      l->IpVersion = *(const DWORD *)props[i].value;
    }
    else if (props[i].id == 13 &&
             props[i].valueSize == sizeof(WS_CUSTOM_LISTENER_CALLBACKS)) {
      l->CustomCbs = *(const WS_CUSTOM_LISTENER_CALLBACKS *)props[i].value;
      l->HasCustomCbs = TRUE;
    }
  }

  if (l->HasCustomCbs && l->CustomCbs.createListenerCallback) {
    HRESULT hr = l->CustomCbs.createListenerCallback(
      type, nullptr, 0, &l->CustomInstance, error
    );
    if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, l);
      return hr;
    }
  }

  *listener = l;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetListener(void *listener, void *error)
{
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC) {
    return E_INVALIDARG;
  }

  if (l->HasCustomCbs && l->CustomCbs.resetListenerCallback) {
    HRESULT hr = l->CustomCbs.resetListenerCallback(l->CustomInstance, error);
    if (FAILED(hr)) return hr;
  }

  if (l->Url) {
    HeapFree(GetProcessHeap(), 0, l->Url);
    l->Url = nullptr;
  }

  l->State = WS_LISTENER_STATE_CREATED;
  return S_OK;
}

static void listener_unregister(WS_LISTENER_OBJECT *l)
{
  AcquireSRWLockExclusive(&g_listener_lock);
  WS_LISTENER_OBJECT **pp = &g_listeners;
  while (*pp) {
    if (*pp == l) {
      *pp = l->GlobalNext;
      l->GlobalNext = nullptr;
      break;
    }

    pp = &(*pp)->GlobalNext;
  }

  ReleaseSRWLockExclusive(&g_listener_lock);
}

WS_EXPORT void WINAPI WsFreeListener(void *listener)
{
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC) return;
  listener_unregister(l);
  if (l->HasCustomCbs && l->CustomCbs.freeListenerCallback) {
    l->CustomCbs.freeListenerCallback(l->CustomInstance);
  }

  if (l->Url) HeapFree(GetProcessHeap(), 0, l->Url);
  l->Magic = 0;
  HeapFree(GetProcessHeap(), 0, l);
}

WS_EXPORT HRESULT WINAPI WsOpenListener(
  void *listener, const void *url_str, const void *async_ctx, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  const WS_STRING *u = url_str;
  if (!l || l->Magic != LIST_MAGIC || !u || !u->chars || !u->length) {
    return E_INVALIDARG;
  }

  if (l->State != WS_LISTENER_STATE_CREATED) {
    return WS_E_INVALID_OPERATION;
  }

  if (l->HasCustomCbs && l->CustomCbs.openListenerCallback) {
    HRESULT hr = l->CustomCbs.openListenerCallback(
      l->CustomInstance, u, async_ctx, error
    );
    if (FAILED(hr)) return hr;
  }

  l->Url = dup_wstr_proc(u->chars, u->length);
  if (!l->Url) return E_OUTOFMEMORY;

  l->State = WS_LISTENER_STATE_OPEN;
  AcquireSRWLockExclusive(&g_listener_lock);
  l->GlobalNext = g_listeners;
  g_listeners = l;
  ReleaseSRWLockExclusive(&g_listener_lock);
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCloseListener(
  void *listener, const void *async_ctx, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC) return E_INVALIDARG;
  listener_unregister(l);
  if (l->HasCustomCbs && l->CustomCbs.closeListenerCallback) {
    l->CustomCbs.closeListenerCallback(l->CustomInstance, async_ctx, error);
  }

  l->State = WS_LISTENER_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAbortListener(void *listener, void *error)
{
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC) return E_INVALIDARG;
  listener_unregister(l);
  if (l->HasCustomCbs && l->CustomCbs.abortListenerCallback) {
    l->CustomCbs.abortListenerCallback(l->CustomInstance, error);
  }

  l->State = WS_LISTENER_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAcceptChannel(
  void *listener, void *channel, const void *async_ctx, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  WS_CHANNEL_OBJECT *ch = channel;
  if (!l || l->Magic != LIST_MAGIC || !ch || ch->Magic != CHAN_MAGIC) {
    return E_INVALIDARG;
  }

  if (l->State != WS_LISTENER_STATE_OPEN) {
    return WS_E_INVALID_OPERATION;
  }

  if (l->HasCustomCbs && l->CustomCbs.acceptChannelCallback) {
    return l->CustomCbs.acceptChannelCallback(
      l->CustomInstance, ch->CustomInstance, async_ctx, error
    );
  }

  AcquireSRWLockExclusive(&l->Lock);
  WS_CHANNEL_OBJECT *client = l->PendingHead;
  l->PendingHead = nullptr;
  ReleaseSRWLockExclusive(&l->Lock);

  if (client && client->Magic == CHAN_MAGIC) {
    ch->Peer = client;
    client->Peer = ch;
    ch->State = WS_CHANNEL_STATE_OPEN;
    return S_OK;
  }

  record_error(error, WS_E_OPERATION_TIMED_OUT, L"No pending channel.");
  return WS_E_OPERATION_TIMED_OUT;
}

WS_EXPORT HRESULT WINAPI WsGetListenerProperty(
  void *listener, DWORD id, void *value, ULONG size, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC || !value) return E_INVALIDARG;
  if (l->HasCustomCbs && l->CustomCbs.getListenerPropertyCallback) {
    return l->CustomCbs.getListenerPropertyCallback(
      l->CustomInstance, id, value, size, error
    );
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = l->ListenBacklog;
      return S_OK;
    case 1:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = l->IpVersion;
      return S_OK;
    case 2:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = l->State;
      return S_OK;
    case 4:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = l->Type;
      return S_OK;
    case 5:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = l->Binding;
      return S_OK;
    case 6:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = l->ConnectTimeout;
      return S_OK;
    case 10:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = l->CloseTimeout;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown listener property id.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsSetListenerProperty(
  void *listener, DWORD id, const void *value, ULONG size, void *error
) {
  WS_LISTENER_OBJECT *l = listener;
  if (!l || l->Magic != LIST_MAGIC || !value) return E_INVALIDARG;
  if (l->HasCustomCbs && l->CustomCbs.setListenerPropertyCallback) {
    return l->CustomCbs.setListenerPropertyCallback(
      l->CustomInstance, id, value, size, error
    );
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      l->ListenBacklog = *(const ULONG *)value;
      return S_OK;
    case 1:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      l->IpVersion = *(const DWORD *)value;
      return S_OK;
    case 6:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      l->ConnectTimeout = *(const ULONG *)value;
      return S_OK;
    case 10:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      l->CloseTimeout = *(const ULONG *)value;
      return S_OK;
    default:
      return S_OK;
  }
}

/* ===== Service Proxy APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateServiceProxy(
  DWORD type, DWORD binding, const void *security,
  const void *properties, ULONG count,
  const void *channel_properties, ULONG channel_count,
  void **proxy, void *error
) {
  if (!proxy || (count && !properties) ||
      (channel_count && !channel_properties)) {
    record_error(error, E_INVALIDARG, L"Invalid service proxy argument.");
    return E_INVALIDARG;
  }

  WS_PROXY_OBJECT *obj = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*obj)
  );
  if (!obj) {
    return E_OUTOFMEMORY;
  }

  obj->Magic = PROXY_MAGIC;
  obj->Type = type;
  obj->Binding = binding;
  obj->State = WS_SERVICE_PROXY_STATE_CREATED;
  obj->CallTimeout = 60000;
  obj->MaxCallPool = 16;
  obj->MaxPendingCalls = 16;
  obj->MaxCloseTimeout = 60000;
  obj->FaultLangId = 0x0409;
  obj->NextCallId = 1;

  const WS_PROP_ENTRY *props = properties;
  for (ULONG i = 0; i < count; i++) {
    if (!props[i].value) continue;
    if (props[i].id == 0 && props[i].valueSize == sizeof(ULONG)) {
      obj->CallTimeout = *(const ULONG *)props[i].value;
    }
    else if (props[i].id == 2 && props[i].valueSize == sizeof(ULONG)) {
      obj->MaxCallPool = *(const ULONG *)props[i].value;
    }
    else if (props[i].id == 4 && props[i].valueSize == sizeof(ULONG)) {
      obj->MaxPendingCalls = *(const ULONG *)props[i].value;
    }
    else if (props[i].id == 5 && props[i].valueSize == sizeof(ULONG)) {
      obj->MaxCloseTimeout = *(const ULONG *)props[i].value;
    }
    else if (props[i].id == 6 && props[i].valueSize == sizeof(USHORT)) {
      obj->FaultLangId = *(const USHORT *)props[i].value;
    }
  }

  void *ch = nullptr;
  HRESULT hr = WsCreateChannel(
    type, binding, channel_properties, channel_count, security, &ch, error
  );
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, obj);
    return hr;
  }

  obj->Channel = ch;
  *proxy = obj;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateServiceProxyFromTemplate(
  DWORD channel_type, const void *properties, ULONG count,
  DWORD template_type, void *template_val, ULONG template_size,
  const void *template_desc, ULONG template_desc_size,
  void **proxy, void *error
) {
  (void)template_size;
  (void)template_desc;
  (void)template_desc_size;
  DWORD binding = (template_type >= 6 && template_type <= 9) ||
                  (template_type >= 12)
    ? 1
    : 0;
  const WS_PROP_ARRAY *ch_props = template_val;
  return WsCreateServiceProxy(
    channel_type, binding, nullptr, properties, count,
    ch_props ? ch_props->properties : nullptr,
    ch_props ? ch_props->propertyCount : 0,
    proxy, error
  );
}

WS_EXPORT HRESULT WINAPI WsOpenServiceProxy(
  void *proxy, const void *address, const void *context, void *error
) {
  WS_PROXY_OBJECT *obj = proxy;
  const WS_ENDPOINT_ADDRESS *addr = address;
  if (!obj || obj->Magic != PROXY_MAGIC || !addr) {
    record_error(error, E_INVALIDARG, L"Invalid proxy or endpoint address.");
    return E_INVALIDARG;
  }

  if (obj->State != WS_SERVICE_PROXY_STATE_CREATED) {
    record_error(
      error, WS_E_INVALID_OPERATION, L"Proxy is not in created state."
    );
    return WS_E_INVALID_OPERATION;
  }

  if (!addr->url.chars || !addr->url.length) {
    record_error(error, WS_E_INVALID_ENDPOINT_URL, L"Empty endpoint URL.");
    return WS_E_INVALID_ENDPOINT_URL;
  }

  WCHAR *url = dup_wstr_proc(addr->url.chars, addr->url.length);
  if (!url) return E_OUTOFMEMORY;

  if (obj->Channel) {
    HRESULT hr = WsOpenChannel(obj->Channel, addr, context, error);
    if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, url);
      return hr;
    }
  }

  obj->Url = url;
  obj->State = WS_SERVICE_PROXY_STATE_OPEN;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCloseServiceProxy(
  void *proxy, const void *async_ctx, void *error
) {
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC) {
    return E_INVALIDARG;
  }

  if (obj->Channel) {
    WsCloseChannel(obj->Channel, async_ctx, error);
  }

  obj->State = WS_SERVICE_PROXY_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAbortServiceProxy(void *proxy, void *error)
{
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC) {
    return E_INVALIDARG;
  }

  if (obj->Channel) {
    WsAbortChannel(obj->Channel, error);
  }

  obj->State = WS_SERVICE_PROXY_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetServiceProxy(void *proxy, void *error)
{
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC) {
    return E_INVALIDARG;
  }

  if (obj->Channel) {
    WsResetChannel(obj->Channel, error);
  }

  if (obj->Url) {
    HeapFree(GetProcessHeap(), 0, obj->Url);
    obj->Url = nullptr;
  }

  obj->State = WS_SERVICE_PROXY_STATE_CREATED;
  obj->CallAbandoned = FALSE;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeServiceProxy(void *proxy)
{
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC) return;
  if (obj->Channel) WsFreeChannel(obj->Channel);
  if (obj->Url) HeapFree(GetProcessHeap(), 0, obj->Url);
  obj->Magic = 0;
  HeapFree(GetProcessHeap(), 0, obj);
}

WS_EXPORT HRESULT WINAPI WsGetServiceProxyProperty(
  void *proxy, DWORD id, void *value, ULONG size, void *error
) {
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC || !value) {
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = obj->CallTimeout;
      return S_OK;
    case 2:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = obj->MaxCallPool;
      return S_OK;
    case 3:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = obj->State;
      return S_OK;
    case 4:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = obj->MaxPendingCalls;
      return S_OK;
    case 5:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = obj->MaxCloseTimeout;
      return S_OK;
    case 6:
      if (size != sizeof(USHORT)) return E_INVALIDARG;
      *(USHORT *)value = obj->FaultLangId;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown service proxy property.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsCall(
  void *proxy, const void *operation, const void **arguments,
  void *heap, const void *properties, ULONG count,
  const void *context, void *error
) {
  (void)arguments;
  WS_PROXY_OBJECT *obj = proxy;
  WS_HEAP_OBJECT *hp = heap;
  if (!obj || obj->Magic != PROXY_MAGIC || !operation ||
      !hp || hp->Magic != HEAP_MAGIC || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid service call arguments.");
    return E_INVALIDARG;
  }

  if (obj->State != WS_SERVICE_PROXY_STATE_OPEN) {
    record_error(error, WS_E_INVALID_OPERATION, L"Service proxy is not open.");
    return WS_E_INVALID_OPERATION;
  }

  if (obj->CallAbandoned) {
    obj->CallAbandoned = FALSE;
    return WS_E_OPERATION_ABANDONED;
  }

  if (obj->Channel && obj->Channel->Peer) {
    void *req = nullptr;
    void *rep = nullptr;
    if (SUCCEEDED(WsCreateMessageForChannel(
          obj->Channel, nullptr, 0, &req, error
        )) &&
        SUCCEEDED(WsCreateMessageForChannel(
          obj->Channel, nullptr, 0, &rep, error
        ))) {
      WS_XML_STRING act = { 0 };
      WS_MESSAGE_DESCRIPTION md = { &act, nullptr };
      HRESULT hr = WsRequestReply(
        obj->Channel, req, &md, WS_WRITE_REQUIRED_VALUE, nullptr, 0,
        rep, &md, WS_READ_REQUIRED_VALUE, hp, nullptr, 0, context, error
      );
      WsFreeMessage(req);
      WsFreeMessage(rep);
      return hr;
    }

    if (req) WsFreeMessage(req);
    if (rep) WsFreeMessage(rep);
  }

  record_error(
    error, WS_E_ENDPOINT_NOT_FOUND, L"Remote service endpoint unreachable."
  );
  return WS_E_ENDPOINT_NOT_FOUND;
}

WS_EXPORT HRESULT WINAPI WsAbandonCall(
  void *proxy, ULONG call_id, void *error
) {
  (void)call_id;
  WS_PROXY_OBJECT *obj = proxy;
  if (!obj || obj->Magic != PROXY_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid service proxy handle.");
    return E_INVALIDARG;
  }

  obj->CallAbandoned = TRUE;
  return S_OK;
}

/* ===== Service Host & Operation Context APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateServiceEndpointFromTemplate(
  DWORD channel_type, const void *properties, ULONG prop_count,
  const WCHAR *address_url, const void *contract, void *auth_cb,
  void *heap, DWORD template_type, void *template_val, ULONG template_size,
  const void *template_desc, ULONG template_desc_size,
  void **endpoint_out, void *error
) {
  (void)template_val;
  (void)template_size;
  (void)template_desc;
  (void)template_desc_size;
  WS_HEAP_OBJECT *hp = heap;
  if (!hp || hp->Magic != HEAP_MAGIC || !endpoint_out) {
    record_error(error, E_INVALIDARG, L"Invalid endpoint template args.");
    return E_INVALIDARG;
  }

  WS_SERVICE_ENDPOINT *ep = nullptr;
  HRESULT hr = heap_alloc_raw(hp, sizeof(*ep), (void **)&ep, error);
  if (FAILED(hr)) return hr;

  ep->channelType = channel_type;
  ep->channelBinding = (template_type >= 6 && template_type <= 9) ||
                       (template_type >= 12)
    ? 1
    : 0;
  ep->contract = contract;
  ep->authorizationCallback = auth_cb;
  ep->properties = properties;
  ep->propertyCount = prop_count;
  if (address_url) {
    ULONG ulen = (ULONG)lstrlenW(address_url);
    ep->address.url.chars = heap_dup_wstr(hp, address_url, ulen, TRUE);
    ep->address.url.length = ulen;
  }

  *endpoint_out = ep;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateServiceHost(
  const void **endpoints, USHORT endpoint_count,
  const void *properties, ULONG prop_count,
  void **service_host, void *error
) {
  if (!service_host || (endpoint_count && !endpoints) ||
      (prop_count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateServiceHost args.");
    return E_INVALIDARG;
  }

  WS_HOST_OBJECT *h = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h)
  );
  if (!h) return E_OUTOFMEMORY;

  h->Magic = HOST_MAGIC;
  h->State = WS_SERVICE_HOST_STATE_CREATED;
  h->MaxPendingAccepts = 16;
  h->CloseTimeout = 60000;
  h->EndpointCount = endpoint_count;

  if (endpoint_count) {
    h->Listeners = HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY,
      endpoint_count * sizeof(WS_LISTENER_OBJECT *)
    );
    h->Urls = HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, endpoint_count * sizeof(WCHAR *)
    );
    if (!h->Listeners || !h->Urls) {
      if (h->Listeners) HeapFree(GetProcessHeap(), 0, h->Listeners);
      if (h->Urls) HeapFree(GetProcessHeap(), 0, h->Urls);
      HeapFree(GetProcessHeap(), 0, h);
      return E_OUTOFMEMORY;
    }

    for (USHORT i = 0; i < endpoint_count; i++) {
      const WS_SERVICE_ENDPOINT *ep = endpoints[i];
      if (!ep) continue;
      void *l = nullptr;
      WsCreateListener(
        ep->channelType, ep->channelBinding, nullptr, 0,
        ep->securityDescription, &l, error
      );
      h->Listeners[i] = l;
      if (ep->address.url.chars && ep->address.url.length) {
        h->Urls[i] = dup_wstr_proc(
          ep->address.url.chars, ep->address.url.length
        );
      }
    }
  }

  const WS_PROP_ENTRY *props = properties;
  for (ULONG i = 0; i < prop_count; i++) {
    if (!props[i].value) continue;
    if (props[i].id == 1 && props[i].valueSize == sizeof(ULONG)) {
      h->CloseTimeout = *(const ULONG *)props[i].value;
    }
  }

  *service_host = h;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsOpenServiceHost(
  void *service_host, const void *async_ctx, void *error
) {
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC) return E_INVALIDARG;
  if (h->State != WS_SERVICE_HOST_STATE_CREATED) {
    return WS_E_INVALID_OPERATION;
  }

  for (ULONG i = 0; i < h->EndpointCount; i++) {
    if (h->Listeners && h->Listeners[i] && h->Urls && h->Urls[i]) {
      WS_STRING u = { (ULONG)lstrlenW(h->Urls[i]), h->Urls[i] };
      WsOpenListener(h->Listeners[i], &u, async_ctx, error);
    }
  }

  h->State = WS_SERVICE_HOST_STATE_OPEN;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCloseServiceHost(
  void *service_host, const void *async_ctx, void *error
) {
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC) return E_INVALIDARG;
  for (ULONG i = 0; i < h->EndpointCount; i++) {
    if (h->Listeners && h->Listeners[i]) {
      WsCloseListener(h->Listeners[i], async_ctx, error);
    }
  }

  h->State = WS_SERVICE_HOST_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsAbortServiceHost(void *service_host, void *error)
{
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC) return E_INVALIDARG;
  for (ULONG i = 0; i < h->EndpointCount; i++) {
    if (h->Listeners && h->Listeners[i]) {
      WsAbortListener(h->Listeners[i], error);
    }
  }

  h->State = WS_SERVICE_HOST_STATE_CLOSED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetServiceHost(void *service_host, void *error)
{
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC) return E_INVALIDARG;
  for (ULONG i = 0; i < h->EndpointCount; i++) {
    if (h->Listeners && h->Listeners[i]) {
      WsResetListener(h->Listeners[i], error);
    }
  }

  h->State = WS_SERVICE_HOST_STATE_CREATED;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeServiceHost(void *service_host)
{
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC) return;
  for (ULONG i = 0; i < h->EndpointCount; i++) {
    if (h->Listeners && h->Listeners[i]) {
      WsFreeListener(h->Listeners[i]);
    }

    if (h->Urls && h->Urls[i]) {
      HeapFree(GetProcessHeap(), 0, h->Urls[i]);
    }
  }

  if (h->Listeners) HeapFree(GetProcessHeap(), 0, h->Listeners);
  if (h->Urls) HeapFree(GetProcessHeap(), 0, h->Urls);
  h->Magic = 0;
  HeapFree(GetProcessHeap(), 0, h);
}

WS_EXPORT HRESULT WINAPI WsGetServiceHostProperty(
  void *service_host, DWORD id, void *value, ULONG size, void *error
) {
  WS_HOST_OBJECT *h = service_host;
  if (!h || h->Magic != HOST_MAGIC || !value) return E_INVALIDARG;
  switch (id) {
    case 0:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = h->State;
      return S_OK;
    case 1:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = h->CloseTimeout;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown service host property.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsGetOperationContextProperty(
  const void *context, DWORD id, void *value, ULONG size, void *error
) {
  const WS_OPCTX_OBJECT *ctx = context;
  if (!ctx || ctx->Magic != OPCTX_MAGIC || !value) {
    record_error(error, E_INVALIDARG, L"Invalid operation context.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 0:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = ctx->Channel;
      return S_OK;
    case 1:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = ctx->InputMessage;
      return S_OK;
    case 2:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = ctx->Heap;
      return S_OK;
    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsRegisterOperationForCancel(
  const void *context, void (CALLBACK *cancel_cb)(DWORD, void *),
  void (CALLBACK *free_cb)(void *), void *user_state, void *error
) {
  WS_OPCTX_OBJECT *ctx = (WS_OPCTX_OBJECT *)context;
  if (!ctx || ctx->Magic != OPCTX_MAGIC || !cancel_cb) {
    record_error(error, E_INVALIDARG, L"Invalid cancel registration.");
    return E_INVALIDARG;
  }

  ctx->CancelCb = cancel_cb;
  ctx->FreeStateCb = free_cb;
  ctx->CancelState = user_state;
  return S_OK;
}

/* ===== Async Execution API ===== */

WS_EXPORT HRESULT WINAPI WsAsyncExecute(
  void *async_state_ptr, void *operation, DWORD callback_model,
  void *callback_state, const void *async_ctx_ptr, void *error
) {
  WS_ASYNC_STATE *st = async_state_ptr;
  const WS_ASYNC_CONTEXT *ctx = async_ctx_ptr;
  if (!st || !operation) {
    record_error(error, E_INVALIDARG, L"Invalid WsAsyncExecute args.");
    return E_INVALIDARG;
  }

  typedef HRESULT (CALLBACK *WS_OP_FN)(
    HRESULT, DWORD, void *, void *, const WS_ASYNC_CONTEXT *, void *
  );
  typedef struct WS_ASYNC_OP_STEP {
    WS_OP_FN function;
  } WS_ASYNC_OP_STEP;

  WS_ASYNC_OP_STEP next = { (WS_OP_FN)operation };
  HRESULT hr = S_OK;
  while (next.function) {
    WS_OP_FN fn = next.function;
    next.function = nullptr;
    hr = fn(hr, callback_model, callback_state, &next, ctx, error);
    if (hr == WS_S_ASYNC) {
      return WS_S_ASYNC;
    }
  }

  return hr;
}

/* ===== Security Token & Security Context APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateXmlSecurityToken(
  void *token_xml, void *security_key, const void *properties,
  ULONG count, void **token_out, void *error
) {
  (void)properties;
  (void)count;
  WS_XML_BUFFER_OBJECT *buf = token_xml;
  if (!buf || buf->Magic != XMLBUF_MAGIC || !token_out) {
    record_error(error, E_INVALIDARG, L"Invalid security token args.");
    return E_INVALIDARG;
  }

  WS_TOKEN_OBJECT *tok = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*tok)
  );
  if (!tok) return E_OUTOFMEMORY;

  tok->Magic = TOKEN_MAGIC;
  tok->XmlBuf = buf;
  tok->KeyHandle = security_key;
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  WsFileTimeToDateTime(&ft, &tok->ValidFrom, nullptr);
  tok->ValidUntil.ticks = tok->ValidFrom.ticks + 36000000000ULL;
  tok->ValidUntil.format = 0;
  *token_out = tok;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeSecurityToken(void *token)
{
  WS_TOKEN_OBJECT *tok = token;
  if (!tok || tok->Magic != TOKEN_MAGIC) return;
  tok->Magic = 0;
  HeapFree(GetProcessHeap(), 0, tok);
}

WS_EXPORT HRESULT WINAPI WsGetSecurityTokenProperty(
  void *token, DWORD id, void *value, ULONG size, void *error
) {
  WS_TOKEN_OBJECT *tok = token;
  if (!tok || tok->Magic != TOKEN_MAGIC || !value) {
    record_error(error, E_INVALIDARG, L"Invalid security token handle.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 1:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = tok->KeyHandle;
      return S_OK;
    case 2:
      if (size != sizeof(WS_DATETIME)) return E_INVALIDARG;
      *(WS_DATETIME *)value = tok->ValidFrom;
      return S_OK;
    case 3:
      if (size != sizeof(WS_DATETIME)) return E_INVALIDARG;
      *(WS_DATETIME *)value = tok->ValidUntil;
      return S_OK;
    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsRequestSecurityToken(
  void *channel, const void *properties, ULONG count,
  void **token_out, const void *async_ctx, void *error
) {
  (void)properties;
  (void)count;
  (void)async_ctx;
  WS_CHANNEL_OBJECT *ch = channel;
  if (!ch || ch->Magic != CHAN_MAGIC || !token_out) {
    record_error(error, E_INVALIDARG, L"Invalid WsRequestSecurityToken args.");
    return E_INVALIDARG;
  }

  if (ch->State != WS_CHANNEL_STATE_OPEN) {
    record_error(error, WS_E_INVALID_OPERATION, L"Channel is not open.");
    return WS_E_INVALID_OPERATION;
  }

  record_error(error, WS_E_ENDPOINT_UNREACHABLE, L"STS endpoint unreachable.");
  return WS_E_ENDPOINT_UNREACHABLE;
}

WS_EXPORT HRESULT WINAPI WsGetSecurityContextProperty(
  void *sec_ctx, DWORD id, void *value, ULONG size, void *error
) {
  WS_SECCTX_OBJECT *sc = sec_ctx;
  if (!sc || sc->Magic != SECCTX_MAGIC || !value) {
    record_error(error, E_INVALIDARG, L"Invalid security context handle.");
    return E_INVALIDARG;
  }

  switch (id) {
    case 1:
      if (size != sizeof(GUID)) return E_INVALIDARG;
      *(GUID *)value = sc->Id;
      return S_OK;
    case 2:
      if (size != sizeof(WS_DATETIME)) return E_INVALIDARG;
      *(WS_DATETIME *)value = sc->ValidFrom;
      return S_OK;
    case 3:
      if (size != sizeof(WS_DATETIME)) return E_INVALIDARG;
      *(WS_DATETIME *)value = sc->ValidUntil;
      return S_OK;
    default:
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsRevokeSecurityContext(void *sec_ctx, void *error)
{
  WS_SECCTX_OBJECT *sc = sec_ctx;
  if (!sc || sc->Magic != SECCTX_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid security context handle.");
    return E_INVALIDARG;
  }

  sc->Revoked = TRUE;
  return S_OK;
}

/* ===== Metadata & Policy APIs ===== */

WS_EXPORT HRESULT WINAPI WsCreateMetadata(
  const void *properties, ULONG count, void **metadata, void *error
) {
  if (!metadata || (count && !properties)) {
    record_error(error, E_INVALIDARG, L"Invalid WsCreateMetadata args.");
    return E_INVALIDARG;
  }

  WS_METADATA_OBJECT *m = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m)
  );
  if (!m) return E_OUTOFMEMORY;

  void *hp = nullptr;
  HRESULT hr = WsCreateHeap(0, 0, nullptr, 0, &hp, error);
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, m);
    return hr;
  }

  m->Magic = META_MAGIC;
  m->State = WS_METADATA_STATE_CREATED;
  m->MaxDocs = 32;
  m->Heap = hp;

  WS_POLICY_OBJECT *pol = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pol)
  );
  if (pol) {
    pol->Magic = POLICY_MAGIC;
    pol->State = WS_POLICY_STATE_CREATED;
    pol->MaxAlternatives = 32;
    pol->AlternativeCount = 1;
    m->Policy = pol;
  }

  *metadata = m;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetMetadata(void *metadata, void *error)
{
  WS_METADATA_OBJECT *m = metadata;
  if (!m || m->Magic != META_MAGIC) {
    record_error(error, E_INVALIDARG, L"Invalid metadata handle.");
    return E_INVALIDARG;
  }

  if (m->Heap) WsResetHeap(m->Heap, nullptr);
  if (m->MissingUrl) {
    HeapFree(GetProcessHeap(), 0, m->MissingUrl);
    m->MissingUrl = nullptr;
  }

  m->Endpoints = nullptr;
  m->EndpointCount = 0;
  m->EndpointCap = 0;
  m->State = WS_METADATA_STATE_CREATED;
  return S_OK;
}

WS_EXPORT void WINAPI WsFreeMetadata(void *metadata)
{
  WS_METADATA_OBJECT *m = metadata;
  if (!m || m->Magic != META_MAGIC) return;
  if (m->MissingUrl) HeapFree(GetProcessHeap(), 0, m->MissingUrl);
  if (m->Policy) {
    m->Policy->Magic = 0;
    HeapFree(GetProcessHeap(), 0, m->Policy);
  }

  if (m->Heap) WsFreeHeap(m->Heap);
  m->Magic = 0;
  HeapFree(GetProcessHeap(), 0, m);
}

WS_EXPORT HRESULT WINAPI WsReadMetadata(
  void *metadata, void *reader, const void *url_str, void *error
) {
  (void)url_str;
  WS_METADATA_OBJECT *m = metadata;
  WS_XML_READER_OBJECT *r = reader;
  if (!m || m->Magic != META_MAGIC || !r || r->Magic != READER_MAGIC) {
    return E_INVALIDARG;
  }

  if (!r->Buf) {
    return WS_E_INVALID_OPERATION;
  }

  ULONG count = 0;
  for (WS_DOM_NODE *n = r->Buf->Bof->Next; n && n != r->Buf->Eof; n = n->Next) {
    if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
        xml_str_eq_lit(n->Pub.Elem.localName, "port")) {
      count++;
    }
  }

  if (count > 0) {
    WS_METADATA_ENDPOINT *arr = nullptr;
    HRESULT hr = heap_alloc_raw(
      m->Heap, count * sizeof(*arr), (void **)&arr, error
    );
    if (FAILED(hr)) return hr;

    ULONG idx = 0;
    for (WS_DOM_NODE *n = r->Buf->Bof->Next;
         n && n != r->Buf->Eof && idx < count; n = n->Next) {
      if (n->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
          xml_str_eq_lit(n->Pub.Elem.localName, "port")) {
        arr[idx].endpointPolicy = m->Policy;
        for (ULONG a = 0; a < n->Pub.Elem.attributeCount; a++) {
          WS_XML_ATTRIBUTE *at = n->Pub.Elem.attributes[a];
          if (xml_str_eq_lit(at->localName, "name") &&
              at->value && at->value->textType == WS_XML_TEXT_TYPE_UTF8) {
            WS_XML_UTF8_TEXT *ut = (WS_XML_UTF8_TEXT *)at->value;
            arr[idx].portName = heap_dup_xml_str(
              m->Heap, ut->value.bytes, ut->value.length
            );
          }
          else if (xml_str_eq_lit(at->localName, "binding") &&
                   at->value && at->value->textType == WS_XML_TEXT_TYPE_UTF8) {
            WS_XML_UTF8_TEXT *ut = (WS_XML_UTF8_TEXT *)at->value;
            arr[idx].bindingName = heap_dup_xml_str(
              m->Heap, ut->value.bytes, ut->value.length
            );
          }
        }

        for (WS_DOM_NODE *c = n->Next; c && c != n->EndNode; c = c->Next) {
          if (c->Pub.Base.nodeType == WS_XML_NODE_TYPE_ELEMENT &&
              xml_str_eq_lit(c->Pub.Elem.localName, "address")) {
            for (ULONG a = 0; a < c->Pub.Elem.attributeCount; a++) {
              WS_XML_ATTRIBUTE *at = c->Pub.Elem.attributes[a];
              if (xml_str_eq_lit(at->localName, "location") &&
                  at->value && at->value->textType == WS_XML_TEXT_TYPE_UTF8) {
                WS_XML_UTF8_TEXT *ut = (WS_XML_UTF8_TEXT *)at->value;
                ULONG wl = utf8_to_utf16_buf(
                  ut->value.bytes, ut->value.length, nullptr, 0
                );
                WCHAR *ws = heap_dup_wstr(m->Heap, nullptr, wl, TRUE);
                if (ws) {
                  utf8_to_utf16_buf(ut->value.bytes, ut->value.length, ws, wl);
                  arr[idx].endpointAddress.url.chars = ws;
                  arr[idx].endpointAddress.url.length = wl;
                }
              }
            }
          }
        }

        idx++;
      }
    }

    m->Endpoints = arr;
    m->EndpointCount = idx;
  }

  m->State = WS_METADATA_STATE_RESOLVED;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetMetadataProperty(
  void *metadata, DWORD id, void *value, ULONG size, void *error
) {
  WS_METADATA_OBJECT *m = metadata;
  if (!m || m->Magic != META_MAGIC || !value) return E_INVALIDARG;
  switch (id) {
    case 1:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = m->State;
      return S_OK;
    case 2:
      if (size != sizeof(void *)) return E_INVALIDARG;
      *(void **)value = m->Heap;
      return S_OK;
    case 5:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = m->MaxDocs;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown metadata property.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsGetMetadataEndpoints(
  void *metadata, void *endpoints_out, void *error
) {
  WS_METADATA_OBJECT *m = metadata;
  WS_METADATA_ENDPOINTS *out = endpoints_out;
  if (!m || m->Magic != META_MAGIC || !out) {
    record_error(error, E_INVALIDARG, L"Invalid WsGetMetadataEndpoints args.");
    return E_INVALIDARG;
  }

  out->endpoints = m->Endpoints;
  out->endpointCount = m->EndpointCount;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetMissingMetadataDocumentAddress(
  void *metadata, void **address_out, void *error
) {
  WS_METADATA_OBJECT *m = metadata;
  if (!m || m->Magic != META_MAGIC || !address_out) {
    record_error(error, E_INVALIDARG, L"Invalid metadata handle.");
    return E_INVALIDARG;
  }

  *address_out = nullptr;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetPolicyAlternativeCount(
  void *policy, ULONG *count_out, void *error
) {
  WS_POLICY_OBJECT *p = policy;
  if (!p || p->Magic != POLICY_MAGIC || !count_out) {
    record_error(error, E_INVALIDARG, L"Invalid policy handle.");
    return E_INVALIDARG;
  }

  *count_out = p->AlternativeCount;
  return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetPolicyProperty(
  void *policy, DWORD id, void *value, ULONG size, void *error
) {
  WS_POLICY_OBJECT *p = policy;
  if (!p || p->Magic != POLICY_MAGIC || !value) return E_INVALIDARG;
  switch (id) {
    case 1:
      if (size != sizeof(DWORD)) return E_INVALIDARG;
      *(DWORD *)value = p->State;
      return S_OK;
    case 2:
      if (size != sizeof(ULONG)) return E_INVALIDARG;
      *(ULONG *)value = p->MaxAlternatives;
      return S_OK;
    default:
      record_error(error, E_INVALIDARG, L"Unknown policy property.");
      return E_INVALIDARG;
  }
}

WS_EXPORT HRESULT WINAPI WsMatchPolicyAlternative(
  void *policy, ULONG alt_index, void *constraints,
  BOOL match_required, void *heap, void *error
) {
  (void)constraints;
  (void)heap;
  WS_POLICY_OBJECT *p = policy;
  if (!p || p->Magic != POLICY_MAGIC) return E_INVALIDARG;
  if (alt_index >= p->AlternativeCount) {
    if (match_required) {
      record_error(error, WS_E_INVALID_FORMAT, L"Policy alternative invalid.");
      return WS_E_INVALID_FORMAT;
    }

    return S_FALSE;
  }

  return S_OK;
}
