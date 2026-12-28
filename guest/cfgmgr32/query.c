/*
 * the device query calls: DevGetObjects, DevFreeObjects, DevCreateObjectQuery and DevCloseObjectQuery. windows asks
 * the kernel's device query driver, here the objects are the ones the other calls of this library know and the
 * filter runs in the caller.
 *
 * - the objects of a device are every device with the root, of an interface every link, of the two class types the
 *   class keys by their guid in lower case, of a container the container ids of the devices. the type 0 and types
 *   past the last one give no object and no error.
 * - a requested property an object does not have comes back with the type DEVPROP_TYPE_EMPTY, no size and no buffer.
 *   a key of another store than the system's is always that. a key with a locale is refused.
 * - a filter is a row of comparisons, which must all hold, or one group. a group opens with one of the logical
 *   operators and closes with its partner, holds comparisons and groups, one only for a negation, and is refused
 *   when it is empty, left open or closed by another partner. what follows the closing of the first group is not
 *   read. a logical operator after a comparison at the top is refused.
 * - a comparison whose value has no buffer or not the size of its type is refused. one against a property of
 *   another type does not hold. strings compare by case unless the operator says otherwise.
 * - DevGetObjects takes the flags for all properties and for localization, the others are refused, and so is a
 *   count without its array. a failure leaves the outputs as they were.
 * - a query calls back with one addition per object and then with the state that says the enumeration is done. a
 *   query that was closed calls back no more.
 */
#define MIME_BUILD_CFGMGR32
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/pnp.h>
#include <mime/win32/cfgmgr32.h>
#include "cfgmgr32_private.h"

/* the float and double properties compare as numbers. */
int _fltused = 0x9875;

#define QUERY_S_OK ((HRESULT)0)
#define QUERY_E_INVALIDARG ((HRESULT)0x80070057)
#define QUERY_E_OUTOFMEMORY ((HRESULT)0x8007000E)

enum {
    TYPE_INTERFACE = 1,
    TYPE_CONTAINER = 2,
    TYPE_DEVICE = 3,
    TYPE_INTERFACE_CLASS = 4,
    TYPE_INSTALLER_CLASS = 7,
};

enum {
    FLAG_UPDATE_RESULTS = 1,
    FLAG_ALL_PROPERTIES = 2,
    FLAG_LOCALIZE = 4,
    FLAG_ASYNC_CLOSE = 8,
};

enum {
    ACTION_STATE = 0,
    ACTION_ADD = 1,
    ACTION_UPDATE = 2,
    ACTION_REMOVE = 3,
    STATE_ENUM_COMPLETED = 1,
    STATE_ABORTED = 2,
    STATE_CLOSED = 3,
};

/* the operators of devfiltertypes.h. */
enum {
    OP_EXISTS = 1,
    OP_EQUALS = 2,
    OP_GREATER = 3,
    OP_LESS = 4,
    OP_GREATER_EQUALS = 5,
    OP_LESS_EQUALS = 6,
    OP_BITWISE_AND = 7,
    OP_BITWISE_OR = 8,
    OP_BEGINS_WITH = 9,
    OP_ENDS_WITH = 10,
    OP_CONTAINS = 11,
    OP_MASK_EVAL = 0x00000FFF,
    OP_LIST_CONTAINS = 0x00001000,
    OP_LIST_BEGINS_WITH = 0x00002000,
    OP_LIST_ENDS_WITH = 0x00003000,
    OP_LIST_ELEMENT_CONTAINS = 0x00004000,
    OP_MASK_LIST = 0x0000F000,
    OP_NOT = 0x00010000,
    OP_IGNORE_CASE = 0x00020000,
    OP_AND_OPEN = 0x00100000,
    OP_AND_CLOSE = 0x00200000,
    OP_OR_OPEN = 0x00300000,
    OP_OR_CLOSE = 0x00400000,
    OP_NOT_OPEN = 0x00500000,
    OP_NOT_CLOSE = 0x00600000,
    OP_MASK_LOGICAL = 0x0FF00000,
    OP_ARRAY_CONTAINS = 0x10000000,
};

typedef struct COMPOUND_KEY {
    DEVPROPKEY Key;
    ULONG Store;
    PCWSTR LocaleName;
} COMPOUND_KEY;

typedef struct PROPERTY {
    COMPOUND_KEY CompKey;
    DEVPROPTYPE Type;
    ULONG BufferSize;
    PVOID Buffer;
} PROPERTY;

typedef struct OBJECT {
    ULONG ObjectType;
    PCWSTR pszObjectId;
    ULONG cPropertyCount;
    const PROPERTY *pProperties;
} OBJECT;

typedef struct FILTER {
    ULONG Operator;
    PROPERTY Property;
} FILTER;

typedef struct ACTION_DATA {
    ULONG Action;
    union {
        ULONG State;
        OBJECT DeviceObject;
    } Data;
} ACTION_DATA;

typedef void(WINAPI *QUERY_CALLBACK)(HANDLE query, PVOID context, const ACTION_DATA *action);

/* an object that passed the filter, with the properties it goes out with. */
typedef struct FOUND {
    WCHAR *Id;
    ULONG Count;
    PROPERTY *Values;
} FOUND;

typedef struct FOUND_LIST {
    ULONG Count, Room;
    FOUND *Items;
} FOUND_LIST;

static void *alloc(SIZE_T bytes)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1);
}

static void release(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ the objects of a type */

static void lower(WCHAR *text)
{
    for (; *text; text++)
        if (*text >= L'A' && *text <= L'Z')
            *text = (WCHAR)(*text - L'A' + L'a');
}

static BOOL add_id(WCHAR **list, ULONG *used, ULONG *room, PCWSTR id)
{
    ULONG chars = (ULONG)lstrlenW(id) + 1;
    for (PCWSTR p = *list; p && *p; p += lstrlenW(p) + 1)
        if (!lstrcmpiW(p, id))
            return TRUE;
    const ULONG limit = UINT32_MAX / sizeof(WCHAR);
    if (chars >= limit - *used)
        return FALSE;
    ULONG needed = *used + chars + 1;
    if (needed > *room) {
        ULONG wanted = needed <= limit / 2 ? needed * 2 : needed;
        WCHAR *grown = *list ? HeapReAlloc(GetProcessHeap(), 0, *list, wanted * sizeof(WCHAR)) : alloc(wanted * sizeof(WCHAR));
        if (!grown)
            return FALSE;
        *list = grown;
        *room = wanted;
    }
    memcpy(*list + *used, id, chars * sizeof(WCHAR));
    *used += chars;
    (*list)[*used] = 0;
    return TRUE;
}

static CONFIGRET fetch_into(ULONG type, PCWSTR id, const DEVPROPKEY *key, DEVPROPTYPE *kind, BYTE *buffer, ULONG *size);

static HRESULT hr_from_cr(CONFIGRET cr);

static HRESULT add_ids(WCHAR **list, ULONG *used, ULONG *room, PCWSTR ids)
{
    for (PCWSTR p = ids; *p; p += lstrlenW(p) + 1)
        if (!add_id(list, used, room, p))
            return QUERY_E_OUTOFMEMORY;
    return QUERY_S_OK;
}

/* Publish only complete results. An empty MULTI_SZ is still a successful enumeration. */
static HRESULT object_ids(ULONG type, WCHAR **out)
{
    *out = nullptr;
    ULONG used = 0, room = 1;
    WCHAR *list = alloc(sizeof(WCHAR));
    if (!list)
        return QUERY_E_OUTOFMEMORY;
    HRESULT hr = QUERY_S_OK;
    if (type == TYPE_DEVICE || type == TYPE_CONTAINER) {
        ULONG chars = 0;
        CONFIGRET cr = CM_Get_Device_ID_List_SizeW(&chars, nullptr, 0);
        if (cr)
            hr = hr_from_cr(cr);
        else if (chars > UINT32_MAX / sizeof(WCHAR))
            hr = QUERY_E_OUTOFMEMORY;
        else if (chars) {
            WCHAR *devices = alloc(chars * sizeof(WCHAR));
            if (!devices)
                hr = QUERY_E_OUTOFMEMORY;
            else if ((cr = CM_Get_Device_ID_ListW(nullptr, devices, chars, 0)))
                hr = hr_from_cr(cr);
            else if (type == TYPE_DEVICE)
                hr = add_ids(&list, &used, &room, devices);
            else {
                for (PCWSTR p = devices; *p && !hr; p += lstrlenW(p) + 1) {
                    GUID value;
                    DEVPROPTYPE kind;
                    ULONG size = sizeof(value);
                    cr = fetch_into(TYPE_DEVICE, p, &DEVPKEY_Device_ContainerId, &kind, (BYTE *)&value, &size);
                    if (cr == CR_NO_SUCH_VALUE || cr == CR_NO_SUCH_DEVNODE)
                        continue;
                    if (cr) {
                        hr = cr == CR_OUT_OF_MEMORY ? QUERY_E_OUTOFMEMORY : hr_from_cr(cr);
                        break;
                    }
                    if (kind == DEVPROP_TYPE_GUID && size == sizeof(value)) {
                        WCHAR text[MAX_GUID_STRING_LEN];
                        format_guid(&value, text);
                        lower(text);
                        if (!add_id(&list, &used, &room, text))
                            hr = QUERY_E_OUTOFMEMORY;
                    }
                }
            }
            release(devices);
        }
    } else if (type == TYPE_INTERFACE || type == TYPE_INTERFACE_CLASS || type == TYPE_INSTALLER_CLASS) {
        if (type == TYPE_INTERFACE) {
            MIME_PNP_REQUEST *r;
            NTSTATUS status = request(MIME_PNP_LIST_INTERFACES, 1, nullptr, nullptr, &r);
            if (NT_SUCCESS(status)) {
                hr = add_ids(&list, &used, &room, r->Out);
                release(r);
            } else {
                hr = status == STATUS_NO_MEMORY || status == STATUS_INSUFFICIENT_RESOURCES
                         ? QUERY_E_OUTOFMEMORY : hr_from_cr(CR_FAILURE);
            }
        }
        for (ULONG i = 0; !hr; i++) {
            GUID klass;
            CONFIGRET cr = CM_Enumerate_Classes(i, &klass, type != TYPE_INSTALLER_CLASS);
            if (cr == CR_NO_SUCH_VALUE)
                break;
            if (cr) {
                hr = hr_from_cr(cr);
                break;
            }
            if (type == TYPE_INTERFACE) {
                ULONG chars;
                WCHAR *registered = registered_interfaces(&klass, nullptr, &chars);
                if (!registered) {
                    DWORD error = GetLastError();
                    hr = error == ERROR_NOT_ENOUGH_MEMORY ? QUERY_E_OUTOFMEMORY
                                                         : (HRESULT)(0x80070000u | (error & 0xffffu));
                    break;
                }
                hr = add_ids(&list, &used, &room, registered);
                release(registered);
            } else {
                WCHAR text[MAX_GUID_STRING_LEN];
                format_guid(&klass, text);
                lower(text);
                if (!add_id(&list, &used, &room, text))
                    hr = QUERY_E_OUTOFMEMORY;
            }
        }
    }
    if (hr)
        release(list);
    else
        *out = list;
    return hr;
}

/* ------------------------------------------------------------------ the properties of an object */

static CONFIGRET fetch_into(ULONG type, PCWSTR id, const DEVPROPKEY *key, DEVPROPTYPE *kind, BYTE *buffer, ULONG *size)
{
    GUID klass;
    DEVINST node;
    switch (type) {
    case TYPE_DEVICE: {
        CONFIGRET cr = CM_Locate_DevNodeW(&node, id, CM_LOCATE_DEVNODE_PHANTOM);
        return cr ? cr : CM_Get_DevNode_PropertyW(node, key, kind, buffer, size, 0);
    }
    case TYPE_INTERFACE:
        return CM_Get_Device_Interface_PropertyW(id, key, kind, buffer, size, 0);
    case TYPE_INTERFACE_CLASS:
    case TYPE_INSTALLER_CLASS:
        if (!parse_guid(id, &klass))
            return CR_INVALID_DATA;
        return CM_Get_Class_PropertyW(&klass, key, kind, buffer, size, type == TYPE_INTERFACE_CLASS);
    default:
        return CR_NO_SUCH_VALUE;
    }
}

/* a property of an object, in memory the caller frees. FALSE when the object does not have it. */
static BOOL fetch(ULONG type, PCWSTR id, const DEVPROPKEY *key, DEVPROPTYPE *kind, BYTE **data, ULONG *size)
{
    BYTE small[512];
    ULONG bytes = sizeof(small);
    *kind = DEVPROP_TYPE_EMPTY;
    CONFIGRET cr = fetch_into(type, id, key, kind, small, &bytes);
    BYTE *copy = nullptr;
    if (cr == CR_BUFFER_SMALL) {
        copy = alloc(bytes);
        if (!copy)
            return FALSE;
        cr = fetch_into(type, id, key, kind, copy, &bytes);
    } else if (!cr) {
        copy = alloc(bytes);
        if (copy)
            memcpy(copy, small, bytes);
    }
    if (cr || !copy || *kind == DEVPROP_TYPE_EMPTY) {
        release(copy);
        return FALSE;
    }
    *data = copy;
    *size = bytes;
    return TRUE;
}

static ULONG all_keys(ULONG type, PCWSTR id, DEVPROPKEY *keys, ULONG room)
{
    ULONG count = room;
    GUID klass;
    DEVINST node;
    CONFIGRET cr = CR_FAILURE;
    if (type == TYPE_DEVICE && !CM_Locate_DevNodeW(&node, id, CM_LOCATE_DEVNODE_PHANTOM))
        cr = CM_Get_DevNode_Property_Keys(node, keys, &count, 0);
    else if (type == TYPE_INTERFACE)
        cr = CM_Get_Device_Interface_Property_KeysW(id, keys, &count, 0);
    else if ((type == TYPE_INTERFACE_CLASS || type == TYPE_INSTALLER_CLASS) && parse_guid(id, &klass))
        cr = CM_Get_Class_Property_Keys(&klass, keys, &count, type == TYPE_INTERFACE_CLASS);
    if (cr == CR_BUFFER_SMALL)
        return room;
    return cr ? 0 : count;
}

/* ------------------------------------------------------------------ the filter */

static ULONG fixed_size(DEVPROPTYPE type)
{
    static const BYTE sizes[] = {0, 0, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 16, 16, 8, 8, 8, 1, 0, 0, 0, 20, 4, 4, 4, 0};
    return type < RTL_NUMBER_OF(sizes) ? sizes[type] : 0;
}

static BOOL is_logical(ULONG op)
{
    return (op & OP_MASK_LOGICAL) != 0;
}

static BOOL comparison_valid(const FILTER *f)
{
    ULONG eval = f->Operator & OP_MASK_EVAL;
    if (f->Property.CompKey.LocaleName)
        return FALSE;
    if (eval == OP_EXISTS || !(f->Operator & (OP_MASK_EVAL | OP_MASK_LIST | OP_ARRAY_CONTAINS)))
        return TRUE;
    if (!f->Property.Buffer || !f->Property.BufferSize)
        return FALSE;
    ULONG fixed = fixed_size(f->Property.Type);
    if (fixed && f->Property.BufferSize != fixed)
        return FALSE;
    if (f->Property.Type == DEVPROP_TYPE_STRING && (f->Property.BufferSize & 1))
        return FALSE;
    return TRUE;
}

/* the end of the group that opens at start, or 0 when the rows from there are no well formed group. */
static ULONG group_end(const FILTER *filters, ULONG count, ULONG start)
{
    ULONG open = filters[start].Operator, members = 0, i = start + 1;
    if (open != OP_AND_OPEN && open != OP_OR_OPEN && open != OP_NOT_OPEN)
        return 0;
    for (; i < count; members++) {
        ULONG op = filters[i].Operator;
        if (op == open + 0x00100000)
            return members && (open != OP_NOT_OPEN || members == 1) ? i : 0;
        if (is_logical(op)) {
            ULONG end = group_end(filters, count, i);
            if (!end)
                return 0;
            i = end + 1;
        } else {
            if (!comparison_valid(&filters[i]))
                return 0;
            i++;
        }
    }
    return 0;
}

static BOOL filter_valid(const FILTER *filters, ULONG count)
{
    if (!count)
        return TRUE;
    if (is_logical(filters[0].Operator))
        return group_end(filters, count, 0) != 0;
    for (ULONG i = 0; i < count; i++)
        if (is_logical(filters[i].Operator) || !comparison_valid(&filters[i]))
            return FALSE;
    return TRUE;
}

static WCHAR fold(WCHAR c, BOOL ignore_case)
{
    return ignore_case ? RtlUpcaseUnicodeChar(c) : c;
}

static BOOL text_equal(PCWSTR a, PCWSTR b, ULONG chars, BOOL ignore_case)
{
    for (ULONG i = 0; i < chars; i++)
        if (fold(a[i], ignore_case) != fold(b[i], ignore_case))
            return FALSE;
    return TRUE;
}

/* how the text a relates to the text b: the comparison is one of equals, begins, ends and contains. */
static BOOL text_test(ULONG eval, PCWSTR a, PCWSTR b, BOOL ignore_case)
{
    ULONG la = (ULONG)lstrlenW(a), lb = (ULONG)lstrlenW(b);
    if (lb > la)
        return FALSE;
    switch (eval) {
    case OP_EQUALS:
        return la == lb && text_equal(a, b, la, ignore_case);
    case OP_BEGINS_WITH:
        return text_equal(a, b, lb, ignore_case);
    case OP_ENDS_WITH:
        return text_equal(a + la - lb, b, lb, ignore_case);
    case OP_CONTAINS:
        for (ULONG i = 0; i + lb <= la; i++)
            if (text_equal(a + i, b, lb, ignore_case))
                return TRUE;
        return FALSE;
    default:
        return FALSE;
    }
}

static int text_order(PCWSTR a, PCWSTR b, BOOL ignore_case)
{
    for (;; a++, b++) {
        WCHAR x = fold(*a, ignore_case), y = fold(*b, ignore_case);
        if (x != y)
            return x < y ? -1 : 1;
        if (!x)
            return 0;
    }
}

/* the order of two numbers of a type, read: the signed types compare signed, the others as unsigned values. */
static int number_order(DEVPROPTYPE type, const BYTE *a, const BYTE *b, ULONG size)
{
    LONGLONG x = 0, y = 0;
    memcpy(&x, a, size);
    memcpy(&y, b, size);
    if (type == 2 || type == 4 || type == 6 || type == 8 || type == 0x0E) {
        ULONG shift = 64 - size * 8;
        x = (LONGLONG)((ULONGLONG)x << shift) >> shift;
        y = (LONGLONG)((ULONGLONG)y << shift) >> shift;
        return x < y ? -1 : x > y;
    }
    if (type == 0x0A) {
        float fx, fy;
        memcpy(&fx, a, 4);
        memcpy(&fy, b, 4);
        return fx < fy ? -1 : fx > fy;
    }
    if (type == 0x0B || type == 0x0F) {
        double dx, dy;
        memcpy(&dx, a, 8);
        memcpy(&dy, b, 8);
        return dx < dy ? -1 : dx > dy;
    }
    return (ULONGLONG)x < (ULONGLONG)y ? -1 : (ULONGLONG)x > (ULONGLONG)y;
}

static BOOL ordered(ULONG eval, int order)
{
    return eval == OP_GREATER ? order > 0 : eval == OP_LESS ? order < 0 : eval == OP_GREATER_EQUALS ? order >= 0 : order <= 0;
}

/* whether a value an object has passes one comparison. */
static BOOL value_test(ULONG op, DEVPROPTYPE kind, const BYTE *data, ULONG size, const PROPERTY *wanted)
{
    ULONG eval = op & OP_MASK_EVAL, list = op & OP_MASK_LIST;
    BOOL ignore_case = (op & OP_IGNORE_CASE) != 0;
    const BYTE *value = wanted->Buffer;
    if (op & OP_ARRAY_CONTAINS) {
        /* read: an array property holds an element equal to the value. */
        ULONG element = fixed_size(wanted->Type);
        if (kind != (wanted->Type | DEVPROP_TYPEMOD_ARRAY) || !element)
            return FALSE;
        for (ULONG at = 0; at + element <= size; at += element)
            if (!memcmp(data + at, value, element))
                return TRUE;
        return FALSE;
    }
    if (list) {
        /* read: one string of a list equals, begins with, ends with or contains the value. */
        if (kind != DEVPROP_TYPE_STRING_LIST || wanted->Type != DEVPROP_TYPE_STRING)
            return FALSE;
        ULONG how = list == OP_LIST_CONTAINS ? OP_EQUALS : list == OP_LIST_BEGINS_WITH ? OP_BEGINS_WITH
                    : list == OP_LIST_ENDS_WITH ? OP_ENDS_WITH : OP_CONTAINS;
        for (PCWSTR p = (PCWSTR)data; (const BYTE *)p < data + size && *p; p += lstrlenW(p) + 1)
            if (text_test(how, p, (PCWSTR)value, ignore_case))
                return TRUE;
        return FALSE;
    }
    if (kind != wanted->Type)
        return FALSE;
    if (kind == DEVPROP_TYPE_STRING) {
        if (eval == OP_EQUALS || (eval >= OP_BEGINS_WITH && eval <= OP_CONTAINS))
            return text_test(eval, (PCWSTR)data, (PCWSTR)value, ignore_case);
        if (eval >= OP_GREATER && eval <= OP_LESS_EQUALS)
            return ordered(eval, text_order((PCWSTR)data, (PCWSTR)value, ignore_case));
        return FALSE;
    }
    if (eval == OP_EQUALS)
        return size == wanted->BufferSize && !memcmp(data, value, size);
    ULONG fixed = fixed_size(kind);
    if (!fixed || fixed > 8 || size != fixed || kind == DEVPROP_TYPE_GUID)
        return FALSE;
    if (eval >= OP_GREATER && eval <= OP_LESS_EQUALS)
        return ordered(eval, number_order(kind, data, value, fixed));
    if (eval == OP_BITWISE_AND || eval == OP_BITWISE_OR) {
        /* read: the bits the two have in common, or the bits of either, are not none. */
        ULONGLONG x = 0, y = 0;
        memcpy(&x, data, fixed);
        memcpy(&y, value, fixed);
        return eval == OP_BITWISE_AND ? (x & y) != 0 : (x | y) != 0;
    }
    return FALSE;
}

static BOOL comparison_holds(ULONG type, PCWSTR id, const FILTER *f)
{
    DEVPROPTYPE kind;
    BYTE *data = nullptr;
    ULONG size = 0;
    ULONG op = f->Operator, eval = op & OP_MASK_EVAL;
    BOOL has = !f->Property.CompKey.Store && fetch(type, id, &f->Property.CompKey.Key, &kind, &data, &size);
    BOOL result;
    if (eval == OP_EXISTS && !(op & (OP_MASK_LIST | OP_ARRAY_CONTAINS)))
        result = has;
    else if (!(op & (OP_MASK_EVAL | OP_MASK_LIST | OP_ARRAY_CONTAINS)))
        return release(data), FALSE;
    else
        result = has && value_test(op, kind, data, size, &f->Property);
    release(data);
    return (op & OP_NOT) ? !result : result;
}

static BOOL group_holds(ULONG type, PCWSTR id, const FILTER *filters, ULONG count, ULONG start, ULONG *next)
{
    ULONG open = filters[start].Operator, i = start + 1;
    BOOL result = open != OP_OR_OPEN;
    while (i < count && filters[i].Operator != open + 0x00100000) {
        BOOL member;
        if (is_logical(filters[i].Operator)) {
            member = group_holds(type, id, filters, count, i, &i);
        } else {
            member = comparison_holds(type, id, &filters[i]);
            i++;
        }
        if (open == OP_OR_OPEN)
            result = result || member;
        else if (open == OP_NOT_OPEN)
            result = !member;
        else
            result = result && member;
    }
    *next = i + 1;
    return result;
}

static BOOL filter_holds(ULONG type, PCWSTR id, const FILTER *filters, ULONG count)
{
    if (!count)
        return TRUE;
    if (is_logical(filters[0].Operator)) {
        ULONG next;
        return group_holds(type, id, filters, count, 0, &next);
    }
    for (ULONG i = 0; i < count; i++)
        if (!comparison_holds(type, id, &filters[i]))
            return FALSE;
    return TRUE;
}

/* ------------------------------------------------------------------ collecting */

static void found_free(FOUND *item)
{
    for (ULONG i = 0; i < item->Count; i++)
        release(item->Values[i].Buffer);
    release(item->Values);
    release(item->Id);
}

static void list_free(FOUND_LIST *list)
{
    for (ULONG i = 0; i < list->Count; i++)
        found_free(&list->Items[i]);
    release(list->Items);
    *list = (FOUND_LIST){0};
}

/* the properties an object goes out with: the requested ones in their order, or every one it has. */
static BOOL found_fill(FOUND *item, ULONG type, PCWSTR id, ULONG flags, ULONG key_count, const COMPOUND_KEY *keys)
{
    DEVPROPKEY every[128];
    ULONG count = key_count;
    if (flags & FLAG_ALL_PROPERTIES)
        count = all_keys(type, id, every, RTL_NUMBER_OF(every));
    ULONG chars = (ULONG)lstrlenW(id) + 1;
    item->Id = alloc(chars * sizeof(WCHAR));
    item->Values = alloc(count * sizeof(PROPERTY));
    if (!item->Id || !item->Values)
        return FALSE;
    memcpy(item->Id, id, chars * sizeof(WCHAR));
    item->Count = count;
    for (ULONG i = 0; i < count; i++) {
        PROPERTY *p = &item->Values[i];
        if (flags & FLAG_ALL_PROPERTIES)
            p->CompKey.Key = every[i];
        else
            p->CompKey = keys[i];
        p->CompKey.LocaleName = nullptr;
        BYTE *data;
        if (!p->CompKey.Store && fetch(type, id, &p->CompKey.Key, &p->Type, &data, &p->BufferSize))
            p->Buffer = data;
        else
            p->Type = DEVPROP_TYPE_EMPTY, p->BufferSize = 0;
    }
    return TRUE;
}

static HRESULT collect(ULONG type, ULONG flags, ULONG key_count, const COMPOUND_KEY *keys, ULONG filter_count,
                       const FILTER *filters, FOUND_LIST *out)
{
    *out = (FOUND_LIST){0};
    WCHAR *ids;
    HRESULT hr = object_ids(type, &ids);
    if (hr)
        return hr;
    for (PCWSTR id = ids; *id && hr == QUERY_S_OK; id += lstrlenW(id) + 1) {
        if (!filter_holds(type, id, filters, filter_count))
            continue;
        if (out->Count == out->Room) {
            if (out->Room > UINT32_MAX / sizeof(FOUND) / 2) {
                hr = QUERY_E_OUTOFMEMORY;
                break;
            }
            ULONG room = out->Room ? out->Room * 2 : 32;
            FOUND *grown = out->Items ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, out->Items, room * sizeof(FOUND))
                                      : alloc(room * sizeof(FOUND));
            if (!grown) {
                hr = QUERY_E_OUTOFMEMORY;
                break;
            }
            out->Items = grown;
            out->Room = room;
        }
        if (!found_fill(&out->Items[out->Count++], type, id, flags, key_count, keys))
            hr = QUERY_E_OUTOFMEMORY;
    }
    release(ids);
    if (hr != QUERY_S_OK)
        list_free(out);
    return hr;
}

static ULONG round8(ULONG n)
{
    return (n + 7) & ~7u;
}

/* the objects as one block: the array, then the property arrays, then the ids and the values. */
static OBJECT *pack(ULONG type, const FOUND *items, ULONG count)
{
    ULONG head = count * sizeof(OBJECT), properties = 0, data = 0;
    for (ULONG i = 0; i < count; i++) {
        properties += items[i].Count * sizeof(PROPERTY);
        data += round8((ULONG)(lstrlenW(items[i].Id) + 1) * sizeof(WCHAR));
        for (ULONG j = 0; j < items[i].Count; j++)
            data += round8(items[i].Values[j].BufferSize);
    }
    BYTE *block = alloc(head + properties + data);
    if (!block)
        return nullptr;
    OBJECT *objects = (OBJECT *)block;
    PROPERTY *next_property = (PROPERTY *)(block + head);
    BYTE *next_data = block + head + properties;
    for (ULONG i = 0; i < count; i++) {
        ULONG id_bytes = (ULONG)(lstrlenW(items[i].Id) + 1) * sizeof(WCHAR);
        memcpy(next_data, items[i].Id, id_bytes);
        objects[i].ObjectType = type;
        objects[i].pszObjectId = (PCWSTR)next_data;
        next_data += round8(id_bytes);
        objects[i].cPropertyCount = items[i].Count;
        objects[i].pProperties = items[i].Count ? next_property : nullptr;
        for (ULONG j = 0; j < items[i].Count; j++, next_property++) {
            *next_property = items[i].Values[j];
            if (next_property->Buffer) {
                memcpy(next_data, items[i].Values[j].Buffer, next_property->BufferSize);
                next_property->Buffer = next_data;
                next_data += round8(next_property->BufferSize);
            }
        }
    }
    return objects;
}

static BOOL arguments_valid(ULONG flags, ULONG allowed, ULONG key_count, const COMPOUND_KEY *keys, ULONG filter_count,
                            const FILTER *filters)
{
    if ((flags & ~allowed) || (key_count && !keys) || (filter_count && !filters))
        return FALSE;
    /* read: every property is asked for with no list of properties. */
    if ((flags & FLAG_ALL_PROPERTIES) && key_count)
        return FALSE;
    for (ULONG i = 0; i < key_count; i++)
        if (keys[i].LocaleName)
            return FALSE;
    return filter_valid(filters, filter_count);
}

CMAPI HRESULT WINAPI DevGetObjects(ULONG type, ULONG flags, ULONG key_count, const COMPOUND_KEY *keys, ULONG filter_count,
                                   const FILTER *filters, ULONG *count, const OBJECT **objects)
{
    if (!count || !objects)
        return QUERY_E_INVALIDARG;
    if (!arguments_valid(flags, FLAG_ALL_PROPERTIES | FLAG_LOCALIZE, key_count, keys, filter_count, filters))
        return QUERY_E_INVALIDARG;
    FOUND_LIST list;
    HRESULT hr = collect(type, flags, key_count, keys, filter_count, filters, &list);
    if (hr != QUERY_S_OK)
        return hr;
    OBJECT *block = list.Count ? pack(type, list.Items, list.Count) : nullptr;
    if (list.Count && !block)
        hr = QUERY_E_OUTOFMEMORY;
    if (hr == QUERY_S_OK) {
        *count = list.Count;
        *objects = block;
    }
    list_free(&list);
    return hr;
}

CMAPI void WINAPI DevFreeObjects(ULONG count, const OBJECT *objects)
{
    release((void *)objects);
}

/* ------------------------------------------------------------------ queries that call back */

#define QUERY_SIGNATURE 0x79725144

typedef struct QUERY {
    ULONG Signature;
    ULONG Type, Flags;
    WCHAR *TargetId;
    BOOL TargetMulti;
    ULONG KeyCount, FilterCount;
    COMPOUND_KEY *Keys;
    FILTER *Filters;
    QUERY_CALLBACK Callback;
    PVOID Context;
    SRWLOCK Lock;
    HANDLE Thread;
    ULONG ThreadId;
    volatile LONG Closing;
} QUERY;

static void query_free(QUERY *q)
{
    for (ULONG i = 0; i < q->FilterCount; i++)
        release(q->Filters[i].Property.Buffer);
    release(q->Filters);
    release(q->Keys);
    release(q->TargetId);
    if (q->Thread)
        CloseHandle(q->Thread);
    q->Signature = 0;
    release(q);
}

static void call_state(QUERY *q, ULONG state)
{
    ACTION_DATA action = {ACTION_STATE, {.State = state}};
    q->Callback(q, q->Context, &action);
}

static void call_object(QUERY *q, ULONG kind, const FOUND *item)
{
    OBJECT *object = pack(q->Type, item, 1);
    if (!object)
        return;
    ACTION_DATA action = {kind, {.DeviceObject = *object}};
    q->Callback(q, q->Context, &action);
    release(object);
}

static const FOUND *found_in(const FOUND_LIST *list, PCWSTR id)
{
    for (ULONG i = 0; i < list->Count; i++)
        if (!lstrcmpiW(list->Items[i].Id, id))
            return &list->Items[i];
    return nullptr;
}

static BOOL found_same(const FOUND *a, const FOUND *b)
{
    if (a->Count != b->Count)
        return FALSE;
    for (ULONG i = 0; i < a->Count; i++) {
        const PROPERTY *x = &a->Values[i], *y = &b->Values[i];
        if (x->Type != y->Type || x->BufferSize != y->BufferSize ||
            memcmp(&x->CompKey.Key, &y->CompKey.Key, sizeof(DEVPROPKEY)) ||
            (x->BufferSize && memcmp(x->Buffer, y->Buffer, x->BufferSize)))
            return FALSE;
    }
    return TRUE;
}

/*
 * the thread of a query: the objects there are, the state that ends the enumeration, and for a query that asked for
 * updates what came, changed and went each time the kernel's device tree moves. read, the header of the calls: a
 * removal names the object without properties, and a query closed without waiting ends with the closed state.
 */
static HRESULT object_exists(ULONG type, PCWSTR id, BOOL *found);
CMAPI HRESULT WINAPI DevGetObjectProperties(
  ULONG type,
  PCWSTR id,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG *count,
  const PROPERTY **properties
);

static HRESULT collect_for_query(
  QUERY *q,
  FOUND_LIST *out
) {
  if (!q->TargetId) {
    return collect(
      q->Type, q->Flags, q->KeyCount, q->Keys,
      q->FilterCount, q->Filters, out
    );
  }

  *out = (FOUND_LIST){0};

  if (!q->TargetMulti) {
    BOOL found;
    HRESULT hr = object_exists(q->Type, q->TargetId, &found);
    if (hr || !found)
      return hr;

    if (!filter_holds(q->Type, q->TargetId, q->Filters, q->FilterCount)) {
      return QUERY_S_OK;
    }

    out->Items = alloc(sizeof(FOUND));
    if (!out->Items) {
      return QUERY_E_OUTOFMEMORY;
    }

    out->Room = 1;
    out->Count = 1;
    if (!found_fill(&out->Items[0], q->Type, q->TargetId,
                    q->Flags, q->KeyCount, q->Keys)) {
      list_free(out);
      return QUERY_E_OUTOFMEMORY;
    }

    return QUERY_S_OK;
  }

  ULONG total = 0;
  for (PCWSTR p = q->TargetId; *p; p += lstrlenW(p) + 1) {
    total++;
  }

  if (!total) {
    return QUERY_S_OK;
  }

  if (total > UINT32_MAX / sizeof(FOUND))
    return QUERY_E_OUTOFMEMORY;
  out->Items = alloc(total * sizeof(FOUND));
  if (!out->Items) {
    return QUERY_E_OUTOFMEMORY;
  }

  out->Room = total;
  for (PCWSTR p = q->TargetId; *p; p += lstrlenW(p) + 1) {
    BOOL found;
    HRESULT hr = object_exists(q->Type, p, &found);
    if (hr) {
      list_free(out);
      return hr;
    }
    if (!found || !filter_holds(q->Type, p, q->Filters, q->FilterCount)) {
      continue;
    }

    if (!found_fill(&out->Items[out->Count++], q->Type, p,
                    q->Flags, q->KeyCount, q->Keys)) {
      list_free(out);
      return QUERY_E_OUTOFMEMORY;
    }

  }

  return QUERY_S_OK;
}


static DWORD WINAPI query_thread(void *param)
{
    QUERY *q = param;
    /* CreateThread can run us before it returns the handle to the creator. */
    AcquireSRWLockExclusive(&q->Lock);
    q->ThreadId = GetCurrentThreadId();
    ReleaseSRWLockExclusive(&q->Lock);
    FOUND_LIST seen;
    HRESULT hr = collect_for_query(q, &seen);
    for (ULONG i = 0; hr == QUERY_S_OK && i < seen.Count && !q->Closing; i++)
        call_object(q, ACTION_ADD, &seen.Items[i]);
    if (!q->Closing)
        call_state(q, hr == QUERY_S_OK ? STATE_ENUM_COMPLETED : STATE_ABORTED);
    ULONG generation = 0xFFFFFFFF;
    while (hr == QUERY_S_OK && (q->Flags & FLAG_UPDATE_RESULTS) && !q->Closing) {
        MIME_PNP_REQUEST *r;
        NTSTATUS status = request(MIME_PNP_WAIT_CHANGE, generation, nullptr, nullptr, &r);
        if (!NT_SUCCESS(status)) {
            if (status == STATUS_ALERTED || status == STATUS_USER_APC)
                continue;
            break;
        }
        BOOL first = generation == 0xFFFFFFFF;
        generation = r->Flags;
        release(r);
        if (first || q->Closing)
            continue;
        FOUND_LIST now;
        if (collect_for_query(q, &now) != QUERY_S_OK) {
            if (!q->Closing)
                call_state(q, STATE_ABORTED);
            break;
        }
        for (ULONG i = 0; i < seen.Count && !q->Closing; i++)
            if (!found_in(&now, seen.Items[i].Id)) {
                FOUND gone = {seen.Items[i].Id, 0, nullptr};
                call_object(q, ACTION_REMOVE, &gone);
            }
        for (ULONG i = 0; i < now.Count && !q->Closing; i++) {
            const FOUND *before = found_in(&seen, now.Items[i].Id);
            if (!before)
                call_object(q, ACTION_ADD, &now.Items[i]);
            else if (!found_same(before, &now.Items[i]))
                call_object(q, ACTION_UPDATE, &now.Items[i]);
        }
        list_free(&seen);
        seen = now;
    }
    list_free(&seen);
    if (q->Flags & FLAG_ASYNC_CLOSE) {
        /* nobody waits for this thread: it tells the closing itself and takes the query with it. */
        while (!q->Closing)
            NtDelayExecution(TRUE, &(LARGE_INTEGER){.QuadPart = -10000000});
        /* Finish using the handle in DevCloseObjectQuery before freeing it. */
        AcquireSRWLockExclusive(&q->Lock);
        ReleaseSRWLockExclusive(&q->Lock);
        call_state(q, STATE_CLOSED);
        query_free(q);
    }
    return 0;
}

static HRESULT create_query(
  ULONG type,
  PCWSTR target_id,
  BOOL target_multi,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (!callback || !query) {
    return QUERY_E_INVALIDARG;
  }

  ULONG allowed = FLAG_UPDATE_RESULTS | FLAG_ALL_PROPERTIES |
                  FLAG_LOCALIZE | FLAG_ASYNC_CLOSE;
  if (!arguments_valid(flags, allowed, key_count, keys,
                       filter_count, filters)) {
    return QUERY_E_INVALIDARG;
  }

  QUERY *q = alloc(sizeof(*q));
  if (!q) {
    return QUERY_E_OUTOFMEMORY;
  }

  q->Signature = QUERY_SIGNATURE;
  q->Type = type;
  q->Flags = flags;
  q->TargetMulti = target_multi;
  q->Callback = callback;
  q->Context = context;
  q->Keys = key_count ? alloc(key_count * sizeof(COMPOUND_KEY)) : nullptr;
  q->Filters = filter_count ? alloc(filter_count * sizeof(FILTER)) : nullptr;

  BOOL ok = (!key_count || q->Keys) && (!filter_count || q->Filters);
  if (ok && target_id) {
    ULONG chars = 0;
    if (target_multi) {
      while (target_id[chars]) {
        chars += (ULONG)lstrlenW(target_id + chars) + 1;
      }

      chars++;
    }
    else {
      chars = (ULONG)lstrlenW(target_id) + 1;
    }

    q->TargetId = alloc(chars * sizeof(WCHAR));
    ok = q->TargetId != nullptr;
    if (ok) {
      memcpy(q->TargetId, target_id, chars * sizeof(WCHAR));
    }
  }

  if (ok) {
    if (key_count) {
      memcpy(q->Keys, keys, key_count * sizeof(COMPOUND_KEY));
    }

    q->KeyCount = key_count;
    for (ULONG i = 0; i < filter_count && ok; i++) {
      q->Filters[i] = filters[i];
      q->Filters[i].Property.Buffer = nullptr;
      q->FilterCount = i + 1;
      if (filters[i].Property.Buffer && filters[i].Property.BufferSize &&
          !is_logical(filters[i].Operator)) {
        q->Filters[i].Property.Buffer = alloc(filters[i].Property.BufferSize);
        ok = q->Filters[i].Property.Buffer != nullptr;
        if (ok) {
          memcpy(q->Filters[i].Property.Buffer,
                 filters[i].Property.Buffer,
                 filters[i].Property.BufferSize);
        }
      }
    }
  }

  if (ok) {
    AcquireSRWLockExclusive(&q->Lock);
    q->Thread = start_device_worker(query_thread, q, nullptr);
    ok = q->Thread != nullptr;
    if (ok)
      *query = q;
    ReleaseSRWLockExclusive(&q->Lock);
  }

  if (!ok) {
    query_free(q);
    return QUERY_E_OUTOFMEMORY;
  }

  return QUERY_S_OK;
}


CMAPI HRESULT WINAPI DevCreateObjectQuery(
  ULONG type,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  return create_query(
    type, nullptr, FALSE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevCreateObjectQueryEx(
  ULONG type,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  ULONG param_count,
  const void *params,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (param_count && !params) {
    return QUERY_E_INVALIDARG;
  }

  return create_query(
    type, nullptr, FALSE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevCreateObjectQueryFromId(
  ULONG type,
  PCWSTR id,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (!id || !*id) {
    return QUERY_E_INVALIDARG;
  }

  return create_query(
    type, id, FALSE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevCreateObjectQueryFromIdEx(
  ULONG type,
  PCWSTR id,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  ULONG param_count,
  const void *params,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (!id || !*id || (param_count && !params)) {
    return QUERY_E_INVALIDARG;
  }

  return create_query(
    type, id, FALSE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevCreateObjectQueryFromIds(
  ULONG type,
  PCWSTR ids,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (!ids) {
    return QUERY_E_INVALIDARG;
  }

  return create_query(
    type, ids, TRUE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevCreateObjectQueryFromIdsEx(
  ULONG type,
  PCWSTR ids,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  ULONG param_count,
  const void *params,
  QUERY_CALLBACK callback,
  PVOID context,
  HANDLE *query
) {
  if (!ids || (param_count && !params)) {
    return QUERY_E_INVALIDARG;
  }

  return create_query(
    type, ids, TRUE, flags, key_count, keys,
    filter_count, filters, callback, context, query
  );
}

CMAPI HRESULT WINAPI DevGetObjectsEx(
  ULONG type,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG filter_count,
  const FILTER *filters,
  ULONG param_count,
  const void *params,
  ULONG *count,
  const OBJECT **objects
) {
  if (param_count && !params) {
    return QUERY_E_INVALIDARG;
  }

  return DevGetObjects(
    type, flags, key_count, keys, filter_count, filters, count, objects
  );
}

CMAPI HRESULT WINAPI DevGetObjectPropertiesEx(
  ULONG type,
  PCWSTR id,
  ULONG flags,
  ULONG key_count,
  const COMPOUND_KEY *keys,
  ULONG param_count,
  const void *params,
  ULONG *count,
  const PROPERTY **properties
) {
  if (param_count && !params) {
    return QUERY_E_INVALIDARG;
  }

  return DevGetObjectProperties(
    type, id, flags, key_count, keys, count, properties
  );
}

CMAPI void WINAPI DevCloseObjectQuery(HANDLE query)
{
    QUERY *q = query;
    if (!q || q->Signature != QUERY_SIGNATURE)
        return;
    AcquireSRWLockExclusive(&q->Lock);
    if (q->Closing) {
        ReleaseSRWLockExclusive(&q->Lock);
        return;
    }
    /* A callback cannot wait for its own thread. Hand cleanup to the worker. */
    if (GetCurrentThreadId() == q->ThreadId)
        q->Flags |= FLAG_ASYNC_CLOSE;
    BOOL async = (q->Flags & FLAG_ASYNC_CLOSE) != 0;
    HANDLE thread = q->Thread;
    InterlockedExchange(&q->Closing, 1);
    NtAlertThread(thread);
    ReleaseSRWLockExclusive(&q->Lock);
    if (!async) {
        WaitForSingleObject(thread, INFINITE);
        query_free(q);
    }
}

/* ------------------------------------------------------------------ the properties of one object */

#define QUERY_E_NOT_FOUND ((HRESULT)0x80070002)

static HRESULT object_exists(ULONG type, PCWSTR id, BOOL *found)
{
    WCHAR *ids;
    HRESULT hr = object_ids(type, &ids);
    if (hr)
        return hr;
    *found = FALSE;
    for (PCWSTR p = ids; *p && !*found; p += lstrlenW(p) + 1)
        *found = !lstrcmpiW(p, id);
    release(ids);
    return QUERY_S_OK;
}

/*
 * measured on windows 11: the requested properties in their order, the ones the object has not as empty ones, or
 * every property with the flag. an object that is not there, of any type, is the error of a file that is not found
 * and leaves the outputs alone. no list of properties gives none.
 */
CMAPI HRESULT WINAPI DevGetObjectProperties(ULONG type, PCWSTR id, ULONG flags, ULONG key_count, const COMPOUND_KEY *keys,
                                            ULONG *count, const PROPERTY **properties)
{
    if (!id || !count || !properties)
        return QUERY_E_INVALIDARG;
    if (!arguments_valid(flags, FLAG_ALL_PROPERTIES | FLAG_LOCALIZE, key_count, keys, 0, nullptr))
        return QUERY_E_INVALIDARG;
    BOOL found;
    HRESULT hr = object_exists(type, id, &found);
    if (hr || !found)
        return hr ? hr : QUERY_E_NOT_FOUND;
    FOUND item = {0};
    if (!found_fill(&item, type, id, flags, key_count, keys)) {
        found_free(&item);
        return QUERY_E_OUTOFMEMORY;
    }
    ULONG data = 0;
    for (ULONG i = 0; i < item.Count; i++)
        data += round8(item.Values[i].BufferSize);
    PROPERTY *block = item.Count ? alloc(item.Count * sizeof(PROPERTY) + data) : nullptr;
    if (item.Count && !block) {
        found_free(&item);
        return QUERY_E_OUTOFMEMORY;
    }
    BYTE *next = (BYTE *)(block + item.Count);
    for (ULONG i = 0; i < item.Count; i++) {
        block[i] = item.Values[i];
        if (block[i].Buffer) {
            memcpy(next, item.Values[i].Buffer, block[i].BufferSize);
            block[i].Buffer = next;
            next += round8(block[i].BufferSize);
        }
    }
    *count = item.Count;
    *properties = block;
    found_free(&item);
    return QUERY_S_OK;
}


CMAPI void WINAPI DevFreeObjectProperties(ULONG count, const PROPERTY *properties)
{
    release((void *)properties);
}

/* the entry of a key in a list of properties: the key, the store and the locale all match. an empty entry counts. */
CMAPI const PROPERTY *WINAPI DevFindProperty(const DEVPROPKEY *key, ULONG store, PCWSTR locale, ULONG count,
                                             const PROPERTY *properties)
{
    if (!key || !properties)
        return nullptr;
    for (ULONG i = 0; i < count; i++) {
        const COMPOUND_KEY *have = &properties[i].CompKey;
        if (memcmp(&have->Key, key, sizeof(*key)) || have->Store != store)
            continue;
        if (!locale ? have->LocaleName != nullptr : !have->LocaleName || lstrcmpiW(locale, have->LocaleName))
            continue;
        return &properties[i];
    }
    return nullptr;
}

static HRESULT hr_from_cr(CONFIGRET cr)
{
  if (cr == CR_SUCCESS) {
    return QUERY_S_OK;
  }

  DWORD err = CM_MapCrToWin32Err(cr, ERROR_GEN_FAILURE);
  return (HRESULT)(0x80070000u | (err & 0xFFFFu));
}

CMAPI HRESULT WINAPI DevSetObjectProperties(
  ULONG type,
  PCWSTR id,
  ULONG count,
  const PROPERTY *properties
) {
  if (!id || !*id || (count && !properties)) {
    return QUERY_E_INVALIDARG;
  }

  for (ULONG i = 0; i < count; i++) {
    const PROPERTY *p = &properties[i];
    if (p->CompKey.Store != 0 || p->CompKey.LocaleName) {
      return QUERY_E_INVALIDARG;
    }

    if (p->BufferSize && !p->Buffer) {
      return QUERY_E_INVALIDARG;
    }
  }

  BOOL found;
  HRESULT hr = object_exists(type, id, &found);
  if (hr || !found)
    return hr ? hr : QUERY_E_NOT_FOUND;

  for (ULONG i = 0; i < count; i++) {
    const PROPERTY *p = &properties[i];
    CONFIGRET cr = CR_SUCCESS;

    if (type == TYPE_DEVICE) {
      DEVINST dev = node_of(id);
      if (!dev) {
        return QUERY_E_NOT_FOUND;
      }

      cr = CM_Set_DevNode_PropertyW(
        dev, &p->CompKey.Key, p->Type, (PBYTE)p->Buffer, p->BufferSize, 0
      );
    }
    else if (type == TYPE_INTERFACE) {
      cr = CM_Set_Device_Interface_PropertyW(
        id, &p->CompKey.Key, p->Type, (PBYTE)p->Buffer, p->BufferSize, 0
      );
    }
    else if (type == TYPE_INTERFACE_CLASS || type == TYPE_INSTALLER_CLASS) {
      GUID guid;
      if (!parse_guid(id, &guid)) {
        return QUERY_E_INVALIDARG;
      }

      ULONG flags = type == TYPE_INTERFACE_CLASS ? 1 : 0;
      cr = CM_Set_Class_PropertyW(
        &guid, &p->CompKey.Key, p->Type, (PBYTE)p->Buffer, p->BufferSize, flags
      );
    }
    else if (type == TYPE_CONTAINER) {
      cr = CR_SUCCESS;
    }
    else {
      return QUERY_E_INVALIDARG;
    }

    if (cr != CR_SUCCESS) {
      return hr_from_cr(cr);
    }
  }

  return QUERY_S_OK;
}

/* -------------------------------------------------- software devices */

#define SW_DEVICE_SIG 0x56445753u
#define SW_ENUM_PATH L"SYSTEM\\CurrentControlSet\\Enum\\"

typedef struct _SW_DEVICE_CREATE_INFO {
  ULONG cbSize;
  PCWSTR pszInstanceId;
  PCWSTR pszzHardwareIds;
  PCWSTR pszzCompatibleIds;
  const GUID *pContainerId;
  ULONG CapabilityFlags;
  PCWSTR pszDeviceDescription;
  PCWSTR pszDeviceLocation;
  const void *pSecurityDescriptor;
} SW_DEVICE_CREATE_INFO;

typedef void (WINAPI *SW_DEVICE_CREATE_CALLBACK)(
  HANDLE hSwDevice,
  HRESULT CreateResult,
  PVOID pContext,
  PCWSTR pszDeviceInstanceId
);

typedef struct SW_IFACE_NODE {
  struct SW_IFACE_NODE *Next;
  BOOL Enabled;
  WCHAR Link[MAX_PATH + 128];
} SW_IFACE_NODE;

typedef struct SW_DEVICE_OBJ {
  struct SW_DEVICE_OBJ *Next;
  ULONG Signature;
  DEVINST DevInst;
  ULONG Lifetime;
  ULONG Attributes;
  SW_DEVICE_CREATE_CALLBACK Callback;
  PVOID Context;
  HANDLE Thread;
  DWORD ThreadId;
  SW_IFACE_NODE *Ifaces;
  WCHAR InstanceId[MAX_DEVICE_ID_LEN];
} SW_DEVICE_OBJ;

static RTL_CRITICAL_SECTION g_sw_lock = RTL_CRITICAL_SECTION_INIT;
static SW_DEVICE_OBJ *g_sw_devices;

static SW_DEVICE_OBJ *sw_find_locked(HANDLE h)
{
  if (!h) {
    return nullptr;
  }

  SW_DEVICE_OBJ *target = (SW_DEVICE_OBJ *)h;
  for (SW_DEVICE_OBJ *cur = g_sw_devices; cur; cur = cur->Next) {
    if (cur == target && cur->Signature == SW_DEVICE_SIG) {
      return cur;
    }
  }

  return nullptr;
}

static ULONG multisz_bytes(PCWSTR s)
{
  ULONG n = 0;
  while (s[n]) {
    n += (ULONG)lstrlenW(s + n) + 1;
  }

  return (n + 1) * (ULONG)sizeof(WCHAR);
}

static DWORD WINAPI sw_create_thread(void *param)
{
  SW_DEVICE_OBJ *sw = param;
  if (sw->Callback) {
    sw->Callback(sw, QUERY_S_OK, sw->Context, sw->InstanceId);
  }

  return 0;
}

CMAPI HRESULT WINAPI SwDeviceCreate(
  PCWSTR enumerator,
  PCWSTR parent_id,
  const SW_DEVICE_CREATE_INFO *info,
  ULONG prop_count,
  const PROPERTY *props,
  SW_DEVICE_CREATE_CALLBACK callback,
  PVOID context,
  HANDLE *handle_out
) {
  if (!enumerator || !*enumerator || !parent_id || !*parent_id ||
      !info || !handle_out || !callback) {
    return QUERY_E_INVALIDARG;
  }

  if (info->cbSize != sizeof(*info) || !info->pszInstanceId ||
      !*info->pszInstanceId || (prop_count && !props)) {
    return QUERY_E_INVALIDARG;
  }

  *handle_out = nullptr;

  SW_DEVICE_OBJ *sw = alloc(sizeof(*sw));
  if (!sw) {
    return QUERY_E_OUTOFMEMORY;
  }

  sw->Signature = SW_DEVICE_SIG;
  sw->Lifetime = 0;
  sw->Attributes = 0;
  sw->Callback = callback;
  sw->Context = context;

  int n = _snwprintf(
    sw->InstanceId, RTL_NUMBER_OF(sw->InstanceId),
    L"SWD\\%ls\\%ls", enumerator, info->pszInstanceId
  );
  if (n <= 0 || n >= (int)RTL_NUMBER_OF(sw->InstanceId)) {
    release(sw);
    return QUERY_E_INVALIDARG;
  }

  WCHAR key_path[MAX_DEVICE_ID_LEN + 64];
  lstrcpyW(key_path, SW_ENUM_PATH);
  lstrcatW(key_path, sw->InstanceId);

  HKEY key = nullptr;
  LSTATUS st = RegCreateKeyExW(
    HKEY_LOCAL_MACHINE, key_path, 0, nullptr, 0,
    KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &key, nullptr
  );
  if (st == ERROR_SUCCESS) {
    if (info->pszzHardwareIds && *info->pszzHardwareIds) {
      RegSetValueExW(
        key, L"HardwareID", 0, REG_MULTI_SZ,
        (const BYTE *)info->pszzHardwareIds,
        multisz_bytes(info->pszzHardwareIds)
      );
    }

    if (info->pszzCompatibleIds && *info->pszzCompatibleIds) {
      RegSetValueExW(
        key, L"CompatibleIDs", 0, REG_MULTI_SZ,
        (const BYTE *)info->pszzCompatibleIds,
        multisz_bytes(info->pszzCompatibleIds)
      );
    }

    if (info->pszDeviceDescription && *info->pszDeviceDescription) {
      RegSetValueExW(
        key, L"DeviceDesc", 0, REG_SZ,
        (const BYTE *)info->pszDeviceDescription,
        (DWORD)((lstrlenW(info->pszDeviceDescription) + 1) * sizeof(WCHAR))
      );
    }

    if (info->pszDeviceLocation && *info->pszDeviceLocation) {
      RegSetValueExW(
        key, L"LocationInformation", 0, REG_SZ,
        (const BYTE *)info->pszDeviceLocation,
        (DWORD)((lstrlenW(info->pszDeviceLocation) + 1) * sizeof(WCHAR))
      );
    }

    if (info->pContainerId) {
      WCHAR guid_buf[MAX_GUID_STRING_LEN];
      format_guid(info->pContainerId, guid_buf);
      RegSetValueExW(
        key, L"ContainerID", 0, REG_SZ,
        (const BYTE *)guid_buf,
        (DWORD)((lstrlenW(guid_buf) + 1) * sizeof(WCHAR))
      );
    }

    DWORD caps = info->CapabilityFlags;
    RegSetValueExW(
      key, L"Capabilities", 0, REG_DWORD,
      (const BYTE *)&caps, sizeof(caps)
    );
    RegCloseKey(key);
  }

  sw->DevInst = node_of(sw->InstanceId);
  if (sw->DevInst && prop_count) {
    for (ULONG i = 0; i < prop_count; i++) {
      CM_Set_DevNode_PropertyW(
        sw->DevInst, &props[i].CompKey.Key, props[i].Type,
        (PBYTE)props[i].Buffer, props[i].BufferSize, 0
      );
    }
  }

  RtlEnterCriticalSection(&g_sw_lock);
  sw->Next = g_sw_devices;
  g_sw_devices = sw;
  RtlLeaveCriticalSection(&g_sw_lock);

  *handle_out = sw;
  sw->Thread = start_device_worker(sw_create_thread, sw, &sw->ThreadId);
  if (!sw->Thread) {
    sw->Callback(sw, QUERY_S_OK, sw->Context, sw->InstanceId);
  }

  return QUERY_S_OK;
}

CMAPI void WINAPI SwDeviceClose(HANDLE handle)
{
  SW_DEVICE_OBJ *sw = nullptr;

  RtlEnterCriticalSection(&g_sw_lock);
  for (SW_DEVICE_OBJ **pp = &g_sw_devices; *pp; pp = &(*pp)->Next) {
    if (*pp == (SW_DEVICE_OBJ *)handle &&
        (*pp)->Signature == SW_DEVICE_SIG) {
      sw = *pp;
      *pp = sw->Next;
      sw->Signature = 0;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_sw_lock);

  if (!sw) {
    return;
  }

  if (sw->Thread) {
    if (GetCurrentThreadId() != sw->ThreadId) {
      WaitForSingleObject(sw->Thread, INFINITE);
    }

    CloseHandle(sw->Thread);
  }

  SW_IFACE_NODE *iface = sw->Ifaces;
  while (iface) {
    SW_IFACE_NODE *next = iface->Next;
    if (sw->Lifetime == 0) {
      CM_Unregister_Device_InterfaceW(iface->Link, 0);
    }

    release(iface);
    iface = next;
  }

  release(sw);
}

CMAPI HRESULT WINAPI SwDevicePropertySet(
  HANDLE handle,
  ULONG prop_count,
  const PROPERTY *props
) {
  if (!handle || (prop_count && !props)) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  DEVINST dev = sw ? sw->DevInst : 0;
  RtlLeaveCriticalSection(&g_sw_lock);

  if (!sw || !dev) {
    return QUERY_E_INVALIDARG;
  }

  for (ULONG i = 0; i < prop_count; i++) {
    CONFIGRET cr = CM_Set_DevNode_PropertyW(
      dev, &props[i].CompKey.Key, props[i].Type,
      (PBYTE)props[i].Buffer, props[i].BufferSize, 0
    );
    if (cr != CR_SUCCESS) {
      return hr_from_cr(cr);
    }
  }

  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceSetLifetime(HANDLE handle, ULONG lifetime)
{
  if (lifetime > 1) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  if (!sw) {
    RtlLeaveCriticalSection(&g_sw_lock);
    return QUERY_E_INVALIDARG;
  }

  sw->Lifetime = lifetime;
  RtlLeaveCriticalSection(&g_sw_lock);
  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceGetLifetime(HANDLE handle, PULONG lifetime)
{
  if (!lifetime) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  if (!sw) {
    RtlLeaveCriticalSection(&g_sw_lock);
    return QUERY_E_INVALIDARG;
  }

  *lifetime = sw->Lifetime;
  RtlLeaveCriticalSection(&g_sw_lock);
  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceSetAttributes(HANDLE handle, ULONG attrs)
{
  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  if (!sw) {
    RtlLeaveCriticalSection(&g_sw_lock);
    return QUERY_E_INVALIDARG;
  }

  sw->Attributes = attrs;
  RtlLeaveCriticalSection(&g_sw_lock);
  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceGetAttributes(HANDLE handle, PULONG attrs)
{
  if (!attrs) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  if (!sw) {
    RtlLeaveCriticalSection(&g_sw_lock);
    return QUERY_E_INVALIDARG;
  }

  *attrs = sw->Attributes;
  RtlLeaveCriticalSection(&g_sw_lock);
  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceInterfaceRegister(
  HANDLE handle,
  const GUID *iface_class,
  PCWSTR ref_str,
  ULONG prop_count,
  const PROPERTY *props,
  BOOL enabled,
  PWSTR *iface_id_out
) {
  if (!handle || !iface_class || (prop_count && !props)) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  DEVINST dev = sw ? sw->DevInst : 0;
  RtlLeaveCriticalSection(&g_sw_lock);

  if (!sw || !dev) {
    return QUERY_E_INVALIDARG;
  }

  WCHAR link[MAX_PATH + 128];
  ULONG len = RTL_NUMBER_OF(link);
  GUID cls = *iface_class;
  CONFIGRET cr = CM_Register_Device_InterfaceW(
    dev, &cls, ref_str, link, &len, 0
  );
  if (cr != CR_SUCCESS) {
    return hr_from_cr(cr);
  }

  for (ULONG i = 0; i < prop_count; i++) {
    CM_Set_Device_Interface_PropertyW(
      link, &props[i].CompKey.Key, props[i].Type,
      (PBYTE)props[i].Buffer, props[i].BufferSize, 0
    );
  }

  SW_IFACE_NODE *node = alloc(sizeof(*node));
  if (!node) {
    return QUERY_E_OUTOFMEMORY;
  }

  node->Enabled = enabled;
  lstrcpynW(node->Link, link, RTL_NUMBER_OF(node->Link));

  RtlEnterCriticalSection(&g_sw_lock);
  sw = sw_find_locked(handle);
  if (sw) {
    node->Next = sw->Ifaces;
    sw->Ifaces = node;
  }
  RtlLeaveCriticalSection(&g_sw_lock);

  if (!sw) {
    release(node);
    return QUERY_E_INVALIDARG;
  }

  if (iface_id_out) {
    ULONG bytes = (ULONG)(lstrlenW(link) + 1) * sizeof(WCHAR);
    PWSTR dup = alloc(bytes);
    if (!dup) {
      return QUERY_E_OUTOFMEMORY;
    }

    memcpy(dup, link, bytes);
    *iface_id_out = dup;
  }

  return QUERY_S_OK;
}

CMAPI HRESULT WINAPI SwDeviceInterfaceSetState(
  HANDLE handle,
  PCWSTR iface_id,
  BOOL enabled
) {
  if (!handle || !iface_id || !*iface_id) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  if (!sw) {
    RtlLeaveCriticalSection(&g_sw_lock);
    return QUERY_E_INVALIDARG;
  }

  BOOL found = FALSE;
  for (SW_IFACE_NODE *n = sw->Ifaces; n; n = n->Next) {
    if (!lstrcmpiW(n->Link, iface_id)) {
      n->Enabled = enabled;
      found = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_sw_lock);

  return found ? QUERY_S_OK : QUERY_E_NOT_FOUND;
}

CMAPI HRESULT WINAPI SwDeviceInterfacePropertySet(
  HANDLE handle,
  PCWSTR iface_id,
  ULONG prop_count,
  const PROPERTY *props
) {
  if (!handle || !iface_id || !*iface_id || (prop_count && !props)) {
    return QUERY_E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_sw_lock);
  SW_DEVICE_OBJ *sw = sw_find_locked(handle);
  RtlLeaveCriticalSection(&g_sw_lock);

  if (!sw) {
    return QUERY_E_INVALIDARG;
  }

  for (ULONG i = 0; i < prop_count; i++) {
    CONFIGRET cr = CM_Set_Device_Interface_PropertyW(
      iface_id, &props[i].CompKey.Key, props[i].Type,
      (PBYTE)props[i].Buffer, props[i].BufferSize, 0
    );
    if (cr != CR_SUCCESS) {
      return hr_from_cr(cr);
    }
  }

  return QUERY_S_OK;
}

CMAPI void WINAPI SwMemFree(PVOID mem)
{
  release(mem);
}
