/*
 * configuration manager internals: the registry is a tree of nodes kept in
 * memory, loaded lazily from the hive files of the c: drive. nonvolatile
 * changes are committed to a separate journal before becoming visible.
 */
#ifndef MIME_CM_H
#define MIME_CM_H

#include "../ntos.h"
#include "journal_format.h"

#define REG_NONE 0
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_LINK 6
#define REG_MULTI_SZ 7
#define REG_QWORD 11

#define REG_OPTION_VOLATILE 0x00000001
#define REG_OPTION_CREATE_LINK 0x00000002
#define REG_CREATED_NEW_KEY 1
#define REG_OPENED_EXISTING_KEY 2

#define STATUS_KEY_DELETED ((NTSTATUS)0xC000017CL)
#define STATUS_CHILD_MUST_BE_VOLATILE ((NTSTATUS)0xC0000181L)
#define STATUS_CANNOT_DELETE ((NTSTATUS)0xC0000121L)
#define STATUS_REGISTRY_CORRUPT ((NTSTATUS)0xC000014CL)
#define STATUS_NOTIFY_CLEANUP ((NTSTATUS)0x0000010BL)
#define STATUS_NOTIFY_ENUM_DIR ((NTSTATUS)0x0000010CL)

#define REG_NOTIFY_CHANGE_NAME 0x00000001
#define REG_NOTIFY_CHANGE_ATTRIBUTES 0x00000002
#define REG_NOTIFY_CHANGE_LAST_SET 0x00000004
#define REG_NOTIFY_CHANGE_SECURITY 0x00000008

/* ------------------------------------------------------------------ hive.c */

/* a regf hive file, read on demand through the file cache, or from memory when the ROM carries it. */
typedef struct CM_HIVE {
    PFILE_OBJECT File;
    const UCHAR *Image; /* the whole file, for a hive in the ROM */
    ULONG64 Size;
    ULONG RootCell;
    ULONG Minor;
} CM_HIVE;

/* the fixed part of a key node cell. */
typedef struct CM_HIVE_KEY {
    USHORT Flags;
    LARGE_INTEGER LastWrite;
    ULONG SubKeyCount;
    ULONG SubKeyList;
    ULONG ValueCount;
    ULONG ValueList;
    USHORT NameLength; /* in characters */
    WCHAR Name[256];
} CM_HIVE_KEY;

#define CM_HIVE_KEY_LINK 0x0010
#define CM_HIVE_NAME_ASCII 0x0020

NTSTATUS CmpOpenHive(PCWSTR path, CM_HIVE **out);
/* the hive's security descriptor for a key node, whole, in a blob. */
NTSTATUS CmpReadSecurity(CM_HIVE *hive, ULONG cell, SD_BLOB **out);
NTSTATUS CmpReadKey(CM_HIVE *hive, ULONG cell, CM_HIVE_KEY *key);
/* in the hive's sorted order. */
NTSTATUS CmpForEachSubKey(CM_HIVE *hive, const CM_HIVE_KEY *key, NTSTATUS (*fn)(PVOID ctx, ULONG cell), PVOID ctx);
/* data gets a pool copy. */
NTSTATUS CmpReadValue(CM_HIVE *hive, const CM_HIVE_KEY *key, ULONG index, PWCHAR name, PUSHORT name_chars,
                      PULONG type, PUCHAR *data, PULONG data_length);

/* ------------------------------------------------------------------ registry.c */

typedef struct CM_VALUE {
    struct CM_VALUE *Next;
    ULONG Type;
    ULONG DataLength;
    PUCHAR Data;
    ULONG NameHash;
    BOOLEAN Written; /* set since boot or by the journal, not read from the hive */
    USHORT NameLength; /* in characters */
    WCHAR Name[];
} CM_VALUE;

#define CM_NODE_CHILDREN_LOADED 0x01
#define CM_NODE_VALUES_LOADED 0x02
#define CM_NODE_VOLATILE 0x04
#define CM_NODE_DELETED 0x08
#define CM_NODE_LINK 0x10
#define CM_NODE_SD_UNREADABLE 0x20 /* the hive has no usable descriptor for the key */
#define CM_NODE_APP_HIVE 0x40 /* in a hive loaded for one program, changes stay in memory */

typedef struct CM_NODE {
    struct CM_NODE *Parent;
    struct CM_NODE *ChildTree; /* AVL root of children sorted by name */
    struct CM_NODE *TreeLeft;
    struct CM_NODE *TreeRight;
    ULONG TreeCount;
    USHORT TreeMaxNameLen;
    UCHAR TreeHeight;
    CM_HIVE *Hive; /* NULL for keys created since boot */
    ULONG Cell;
    ULONG Flags;
    CM_VALUE *Values;
    CM_VALUE *ValueTail;
    CM_VALUE **ValueBuckets;
    ULONG ValueCount;
    ULONG ValueMask;
    ULONG ValueTombstones;
    SD_BLOB *Sd; /* set by a program, or the hive's own once read */
    LARGE_INTEGER LastWrite;
    USHORT NameLength;
    WCHAR Name[];
} CM_NODE;

extern FAST_MUTEX CmpLock;
extern CM_NODE *CmpRoot;
extern POBJECT_TYPE CmKeyType;

/* an open key handle: the node, and the notify block of requests on the handle. */
typedef struct CM_NOTIFY CM_NOTIFY;
typedef struct CM_KEY_BODY {
    CM_NODE *Node;
    CM_NOTIFY *Notify;
    USHORT HandleTags;
    UCHAR RegistryView;
    BOOLEAN PhysicalView;
} CM_KEY_BODY;

NTSTATUS CmpMapRegistryView(CM_KEY_BODY *root, ULONG view, PWCHAR path, ULONG *length, ULONG capacity,
                            CM_NODE **start, BOOLEAN *physical, BOOLEAN *container);

/* change notifications are answered once the lock is released, so release it with this. */
extern volatile LONG CmpNotifyReady;
void CmpNotifyFinish(void);
static inline void CmpUnlock(void)
{
    ExReleaseFastMutex(&CmpLock);
    if (CmpNotifyReady)
        CmpNotifyFinish();
}

/* lock held for all of these. */
CM_NODE *CmpFindChild(CM_NODE *node, const WCHAR *name, ULONG chars);
CM_NODE *CmpCreateChild(CM_NODE *node, const WCHAR *name, ULONG chars, ULONG flags);
CM_NODE *CmpMount(CM_NODE *node, PCWSTR name, CM_HIVE *hive);
CM_NODE *CmpOpenPath(PCWSTR path, BOOLEAN create);
CM_VALUE *CmpFindValue(CM_NODE *node, const WCHAR *name, ULONG chars);
NTSTATUS CmpSetValue(CM_NODE *node, const WCHAR *name, ULONG chars, ULONG type, const void *data, ULONG length);
NTSTATUS CmpDeleteValue(CM_NODE *node, const WCHAR *name, ULONG chars);
NTSTATUS CmpLoadValues(CM_NODE *node);
NTSTATUS CmpLoadChildren(CM_NODE *node);
ULONG CmpFullPath(CM_NODE *node, PWCHAR out, ULONG capacity);
typedef struct CM_REPLAY_PATH {
    PWCHAR Buffer;
    ULONG Chars;
    CM_NODE *Node;
} CM_REPLAY_PATH;

NTSTATUS CmpRestoreJournal(const CmJournalRecord *record, const UCHAR *payload, CM_REPLAY_PATH *previous);
/* references the body a handle opened with this access would refer to. */
NTSTATUS CmpReferenceKeyByName(POBJECT_ATTRIBUTES attributes, KPROCESSOR_MODE mode, ACCESS_MASK access,
                               CM_KEY_BODY **body);

/* ------------------------------------------------------------------ notify.c */

void CmpNotifyInitialize(void);
/* lock held: a key's names, values, attributes or security changed. */
BOOLEAN CmpRootWatchPending(CM_KEY_BODY *body);
void CmpNotifyChange(CM_NODE *node, ULONG filter);
/* lock held. */
void CmpNotifyKeyDeleted(CM_NODE *node);
/* lock not held. */
void CmpNotifyClose(CM_KEY_BODY *body);
void CmpNotifyDelete(CM_KEY_BODY *body);

/* ------------------------------------------------------------------ journal.c */

void CmpJournalInitialize(void);
void CmpJournalEnable(void);
NTSTATUS CmpJournalAppend(CM_NODE *node, ULONG operation, ULONG type, const WCHAR *name, ULONG chars,
                         const void *data, ULONG length, LARGE_INTEGER last_write);
/* compact.c: rewrites the records of a long journal that still count as the new journal. */
PVOID CmpCompactBegin(void);
void CmpCompactNote(PVOID context, ULONG64 offset, const CmJournalRecord *record, const UCHAR *payload);
void CmpCompactFinish(PVOID context, PFILE_OBJECT *journal, ULONG64 *offset, ULONG64 *sequence);
void CmpCompactAbandon(PVOID context);
NTSTATUS CmpJournalReadBytes(void *data, ULONG bytes, ULONG64 offset);
/* starts the worker that makes appended records durable, once threads can run. */
void CmpJournalStart(void);
/* RegFlushKey: on success every record appended before the call is on the host disk. */
NTSTATUS CmpJournalFlush(BOOLEAN volatile_key);

/* ------------------------------------------------------------------ boot.c */

void CmpSpecialize(void);

/* ------------------------------------------------------------------ certs.c */

/* unjournaled, so never saved. */
void CmpImportHostRoots(void);

#endif
