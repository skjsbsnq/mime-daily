#include "cryptsvc_private.h"

#define CATDB_SHA1_SIZE 20
#define CATDB_SHA256_SIZE 32
#define CATDB_ENTRY_LIMIT 0x400000
#define CATDB_MAX_SUBSYSTEMS 8
#define CATDB_GUID_CHARS 38

typedef struct CAT_ENTRY {
  ULONG64 Key;
  DWORD Catalog;
  DWORD Offset;
} CAT_ENTRY;

typedef struct CAT_SUBSYSTEM {
  WCHAR Guid[CATDB_GUID_CHARS + 1];
  FILETIME Stamp;
  BOOL Valid;
  CAT_ENTRY *Entries;
  DWORD EntryCount;
  DWORD EntryCapacity;
  WCHAR (*Names)[MAX_PATH];
  DWORD NameCount;
  DWORD NameCapacity;
} CAT_SUBSYSTEM;

static SRWLOCK g_catdb_lock = SRWLOCK_INIT;
static CAT_SUBSYSTEM g_subsystems[CATDB_MAX_SUBSYSTEMS];

static BOOL is_hex(WCHAR c)
{
  return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') ||
         (c >= L'A' && c <= L'F');
}

static BOOL valid_guid_string(const WCHAR *s)
{
  if (!s)
    return FALSE;

  static const WCHAR pattern[] = L"{00000000-0000-0000-0000-000000000000}";

  for (SIZE_T i = 0; i < CATDB_GUID_CHARS; i++) {
    if (!s[i])
      return FALSE;

    if (pattern[i] == L'0') {
      if (!is_hex(s[i]))
        return FALSE;
    }
    else if (s[i] != pattern[i]) {
      return FALSE;
    }
  }

  return s[CATDB_GUID_CHARS] == 0;
}

static BOOL is_plain_filename(const WCHAR *s)
{
  if (!s || !s[0])
    return FALSE;

  for (const WCHAR *p = s; *p; p++) {
    if (*p == L'\\' || *p == L'/' || *p == L':')
      return FALSE;
  }

  return wcscmp(s, L".") != 0 && wcscmp(s, L"..") != 0;
}

static BOOL catroot_dir(const WCHAR *base, const WCHAR *guid, WCHAR *out,
                        SIZE_T chars)
{
  WCHAR sysdir[MAX_PATH];
  UINT n = GetSystemDirectoryW(sysdir, RTL_NUMBER_OF(sysdir));

  if (!n || n >= RTL_NUMBER_OF(sysdir))
    return FALSE;

  int wrote = _snwprintf(out, chars, L"%ls\\%ls\\%ls", sysdir, base, guid);
  return wrote > 0 && (SIZE_T)wrote < chars;
}

static BOOL ensure_cat_dir(const WCHAR *base, const WCHAR *guid)
{
  WCHAR dir[MAX_PATH];
  WCHAR sysdir[MAX_PATH];
  UINT n = GetSystemDirectoryW(sysdir, RTL_NUMBER_OF(sysdir));

  if (!n || n >= RTL_NUMBER_OF(sysdir))
    return FALSE;

  if (_snwprintf(dir, RTL_NUMBER_OF(dir), L"%ls\\%ls", sysdir, base) >=
      (int)RTL_NUMBER_OF(dir)) {
    return FALSE;
  }

  CreateDirectoryW(dir, nullptr);

  if (!catroot_dir(base, guid, dir, RTL_NUMBER_OF(dir)))
    return FALSE;

  if (CreateDirectoryW(dir, nullptr))
    return TRUE;

  DWORD err = GetLastError();
  return err == ERROR_ALREADY_EXISTS;
}

static BOOL entry_before(const CAT_ENTRY *a, const CAT_ENTRY *b)
{
  if (a->Key != b->Key)
    return a->Key < b->Key;

  if (a->Catalog != b->Catalog)
    return a->Catalog < b->Catalog;

  return a->Offset < b->Offset;
}

static void sift(CAT_ENTRY *e, DWORD at, DWORD count)
{
  for (;;) {
    DWORD child = at * 2 + 1;

    if (child >= count)
      return;

    if (child + 1 < count && entry_before(&e[child], &e[child + 1]))
      child++;

    if (!entry_before(&e[at], &e[child]))
      return;

    CAT_ENTRY t = e[at];
    e[at] = e[child];
    e[child] = t;
    at = child;
  }
}

static void sort_entries(CAT_ENTRY *e, DWORD count)
{
  for (DWORD i = count / 2; i-- > 0;)
    sift(e, i, count);

  for (DWORD i = count; i-- > 1;) {
    CAT_ENTRY t = e[0];
    e[0] = e[i];
    e[i] = t;
    sift(e, 0, i);
  }
}

static void free_subsystem(CAT_SUBSYSTEM *sub)
{
  if (sub->Entries)
    VirtualFree(sub->Entries, 0, MEM_RELEASE);

  if (sub->Names)
    VirtualFree(sub->Names, 0, MEM_RELEASE);

  sub->Entries = nullptr;
  sub->Names = nullptr;
  sub->EntryCount = 0;
  sub->EntryCapacity = 0;
  sub->NameCount = 0;
  sub->NameCapacity = 0;
  sub->Valid = FALSE;
}

static BOOL grow_entries(CAT_SUBSYSTEM *sub)
{
  DWORD next = sub->EntryCapacity ? sub->EntryCapacity * 2 : 0x10000;

  if (next > CATDB_ENTRY_LIMIT)
    next = CATDB_ENTRY_LIMIT;

  if (next <= sub->EntryCapacity)
    return FALSE;

  CAT_ENTRY *buf = VirtualAlloc(nullptr, (SIZE_T)next * sizeof(CAT_ENTRY),
                                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);

  if (!buf)
    return FALSE;

  if (sub->Entries) {
    memcpy(buf, sub->Entries, (SIZE_T)sub->EntryCount * sizeof(CAT_ENTRY));
    VirtualFree(sub->Entries, 0, MEM_RELEASE);
  }

  sub->Entries = buf;
  sub->EntryCapacity = next;
  return TRUE;
}

static BOOL grow_names(CAT_SUBSYSTEM *sub)
{
  DWORD next = sub->NameCapacity ? sub->NameCapacity * 2 : 0x1000;
  WCHAR (*buf)[MAX_PATH] = VirtualAlloc(nullptr, (SIZE_T)next * sizeof(*buf),
                                        MEM_RESERVE | MEM_COMMIT,
                                        PAGE_READWRITE);

  if (!buf)
    return FALSE;

  if (sub->Names) {
    memcpy(buf, sub->Names, (SIZE_T)sub->NameCount * sizeof(*buf));
    VirtualFree(sub->Names, 0, MEM_RELEASE);
  }

  sub->Names = buf;
  sub->NameCapacity = next;
  return TRUE;
}

static void build_subsystem_index(CAT_SUBSYSTEM *sub, const WCHAR *dir,
                                  FILETIME stamp)
{
  free_subsystem(sub);
  sub->Stamp = stamp;
  sub->Valid = TRUE;

  WCHAR pattern[MAX_PATH];

  if (_snwprintf(pattern, RTL_NUMBER_OF(pattern), L"%ls\\*.cat", dir) >=
      (int)RTL_NUMBER_OF(pattern)) {
    return;
  }

  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW(pattern, &found);

  if (search == INVALID_HANDLE_VALUE)
    return;

  BYTE *bytes = nullptr;
  DWORD held = 0;

  do {
    if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;

    if (sub->NameCount == sub->NameCapacity && !grow_names(sub))
      break;

    WCHAR full[MAX_PATH];

    if (_snwprintf(full, RTL_NUMBER_OF(full), L"%ls\\%ls", dir,
                   found.cFileName) >= (int)RTL_NUMBER_OF(full)) {
      continue;
    }

    HANDLE file = CreateFileW(
        full, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);

    if (file == INVALID_HANDLE_VALUE)
      continue;

    DWORD size = GetFileSize(file, nullptr);
    DWORD got = 0;

    if (size != INVALID_FILE_SIZE && size > held) {
      if (bytes)
        VirtualFree(bytes, 0, MEM_RELEASE);

      held = (size + 0xFFFFFu) & ~0xFFFFFu;
      bytes = VirtualAlloc(nullptr, held, MEM_RESERVE | MEM_COMMIT,
                           PAGE_READWRITE);
    }

    if (size != INVALID_FILE_SIZE && bytes &&
        ReadFile(file, bytes, size, &got, nullptr)) {
      DWORD cat_index = sub->NameCount;
      lstrcpynW(sub->Names[cat_index], found.cFileName, MAX_PATH);
      sub->NameCount++;

      for (DWORD i = 0;
           i + 2 + CATDB_SHA1_SIZE <= got && sub->EntryCount < CATDB_ENTRY_LIMIT;
           i++) {
        if (bytes[i] != 4 ||
            (bytes[i + 1] != CATDB_SHA1_SIZE &&
             bytes[i + 1] != CATDB_SHA256_SIZE) ||
            i + 2 + bytes[i + 1] > got) {
          continue;
        }

        if (sub->EntryCount == sub->EntryCapacity && !grow_entries(sub))
          break;

        CAT_ENTRY *e = &sub->Entries[sub->EntryCount++];
        memcpy(&e->Key, bytes + i + 2, sizeof(e->Key));
        e->Catalog = cat_index;
        e->Offset = i;
      }
    }

    CloseHandle(file);
  } while (FindNextFileW(search, &found));

  FindClose(search);

  if (bytes)
    VirtualFree(bytes, 0, MEM_RELEASE);

  if (sub->Entries && sub->EntryCount > 1)
    sort_entries(sub->Entries, sub->EntryCount);
}

static CAT_SUBSYSTEM *get_subsystem(const WCHAR *guid)
{
  CAT_SUBSYSTEM *empty = nullptr;

  for (SIZE_T i = 0; i < CATDB_MAX_SUBSYSTEMS; i++) {
    if (g_subsystems[i].Guid[0] &&
        _wcsicmp(g_subsystems[i].Guid, guid) == 0) {
      return &g_subsystems[i];
    }

    if (!empty && !g_subsystems[i].Guid[0])
      empty = &g_subsystems[i];
  }

  CAT_SUBSYSTEM *slot = empty ? empty : &g_subsystems[0];
  free_subsystem(slot);
  lstrcpynW(slot->Guid, guid, CATDB_GUID_CHARS + 1);
  return slot;
}

static void invalidate_subsystem(const WCHAR *guid)
{
  AcquireSRWLockExclusive(&g_catdb_lock);

  for (SIZE_T i = 0; i < CATDB_MAX_SUBSYSTEMS; i++) {
    if (g_subsystems[i].Guid[0] &&
        _wcsicmp(g_subsystems[i].Guid, guid) == 0) {
      g_subsystems[i].Valid = FALSE;
      break;
    }
  }

  ReleaseSRWLockExclusive(&g_catdb_lock);
}

static BOOL catalog_holds(const WCHAR *dir, const WCHAR *name, DWORD offset,
                          const BYTE *hash, DWORD hash_size)
{
  WCHAR path[MAX_PATH];

  if (_snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\%ls", dir, name) >=
      (int)RTL_NUMBER_OF(path)) {
    return FALSE;
  }

  HANDLE file = CreateFileW(
      path, GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, 0, nullptr);

  if (file == INVALID_HANDLE_VALUE)
    return FALSE;

  BYTE there[2 + CATDB_SHA256_SIZE];
  DWORD got = 0;
  BOOL ok = SetFilePointer(file, (LONG)offset, nullptr, FILE_BEGIN) !=
                INVALID_SET_FILE_POINTER &&
            ReadFile(file, there, 2 + hash_size, &got, nullptr) &&
            got == 2 + hash_size && there[0] == 4 && there[1] == hash_size &&
            memcmp(there + 2, hash, hash_size) == 0;
  CloseHandle(file);
  return ok;
}

static WCHAR *midl_dup_wstr(const WCHAR *s)
{
  SIZE_T bytes = (wcslen(s) + 1) * sizeof(WCHAR);
  WCHAR *copy = MIDL_user_allocate(bytes);

  if (copy)
    memcpy(copy, s, bytes);

  return copy;
}

void CatDbCleanup(void)
{
  AcquireSRWLockExclusive(&g_catdb_lock);

  for (SIZE_T i = 0; i < CATDB_MAX_SUBSYSTEMS; i++) {
    free_subsystem(&g_subsystems[i]);
    g_subsystems[i].Guid[0] = 0;
  }

  ReleaseSRWLockExclusive(&g_catdb_lock);
}

unsigned long WINAPI catdb_SSCatDBAddCatalog2_s(
    handle_t h, unsigned long dwFlags, unsigned short *pwszSubSysGUID,
    unsigned short *pwszCatalogFile, unsigned short *pwszCatName,
    unsigned short **ppwszCatalogNameUsed)
{
  (void)dwFlags;

  if (!h || !valid_guid_string(pwszSubSysGUID) || !pwszCatalogFile ||
      !ppwszCatalogNameUsed) {
    return ERROR_INVALID_PARAMETER;
  }

  *ppwszCatalogNameUsed = nullptr;
  const WCHAR *leaf = pwszCatName;

  if (!leaf || !leaf[0]) {
    leaf = pwszCatalogFile;

    for (const WCHAR *p = pwszCatalogFile; *p; p++) {
      if (*p == L'\\' || *p == L'/')
        leaf = p + 1;
    }
  }

  if (!is_plain_filename(leaf))
    return ERROR_INVALID_PARAMETER;

  if (!ensure_cat_dir(L"CatRoot", pwszSubSysGUID) ||
      !ensure_cat_dir(L"CatRoot2", pwszSubSysGUID)) {
    return GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
  }

  WCHAR dir[MAX_PATH], dest[MAX_PATH];

  if (!catroot_dir(L"CatRoot", pwszSubSysGUID, dir, RTL_NUMBER_OF(dir)) ||
      _snwprintf(dest, RTL_NUMBER_OF(dest), L"%ls\\%ls", dir, leaf) >=
          (int)RTL_NUMBER_OF(dest)) {
    return ERROR_FILENAME_EXCED_RANGE;
  }

  if (!CopyFileW(pwszCatalogFile, dest, FALSE))
    return GetLastError() ? GetLastError() : ERROR_ACCESS_DENIED;

  invalidate_subsystem(pwszSubSysGUID);
  WCHAR *used = midl_dup_wstr(leaf);

  if (!used)
    return ERROR_OUTOFMEMORY;

  *ppwszCatalogNameUsed = used;
  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBAddCatalog_s(
    handle_t h, unsigned short *pwszSubSysGUID, unsigned short *pwszCatalogFile,
    unsigned short *pwszCatName, unsigned short **ppwszCatalogNameUsed)
{
  return catdb_SSCatDBAddCatalog2_s(h, 0, pwszSubSysGUID, pwszCatalogFile,
                                    pwszCatName, ppwszCatalogNameUsed);
}

unsigned long WINAPI catdb_SSCatDBDeleteCatalog_s(
    handle_t h, unsigned short *pwszSubSysGUID, unsigned short *pwszCatalogFile)
{
  if (!h || !valid_guid_string(pwszSubSysGUID) ||
      !is_plain_filename(pwszCatalogFile)) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR dir[MAX_PATH], path[MAX_PATH];

  if (!catroot_dir(L"CatRoot", pwszSubSysGUID, dir, RTL_NUMBER_OF(dir)) ||
      _snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\%ls", dir, pwszCatalogFile) >=
          (int)RTL_NUMBER_OF(path)) {
    return ERROR_FILENAME_EXCED_RANGE;
  }

  if (!DeleteFileW(path))
    return GetLastError() ? GetLastError() : ERROR_FILE_NOT_FOUND;

  invalidate_subsystem(pwszSubSysGUID);
  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBEnumCatalogs_s(
    handle_t h, unsigned short *pwszSubSysGUID, int dwHashAlg,
    unsigned long cbHash, unsigned char *pbHash,
    unsigned long *pdwNumCatalogNames, unsigned short ***pppwszCatalogNames)
{
  if (pdwNumCatalogNames)
    *pdwNumCatalogNames = 0;

  if (pppwszCatalogNames)
    *pppwszCatalogNames = nullptr;

  DWORD expected = dwHashAlg == 0 ? CATDB_SHA1_SIZE
                   : dwHashAlg == 1 ? CATDB_SHA256_SIZE
                                    : 0;

  if (!h || !expected || cbHash != expected || !pbHash || !pdwNumCatalogNames ||
      !pppwszCatalogNames || !valid_guid_string(pwszSubSysGUID)) {
    return ERROR_BAD_ARGUMENTS;
  }

  WCHAR dir[MAX_PATH];

  if (!catroot_dir(L"CatRoot", pwszSubSysGUID, dir, RTL_NUMBER_OF(dir)))
    return ERROR_NOT_FOUND;

  WIN32_FILE_ATTRIBUTE_DATA attr;

  if (!GetFileAttributesExW(dir, GetFileExInfoStandard, &attr) ||
      !(attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
    return ERROR_NOT_FOUND;
  }

  AcquireSRWLockExclusive(&g_catdb_lock);
  CAT_SUBSYSTEM *sub = get_subsystem(pwszSubSysGUID);

  if (!sub->Valid ||
      sub->Stamp.dwLowDateTime != attr.ftLastWriteTime.dwLowDateTime ||
      sub->Stamp.dwHighDateTime != attr.ftLastWriteTime.dwHighDateTime) {
    build_subsystem_index(sub, dir, attr.ftLastWriteTime);
  }

  ULONG64 key;
  memcpy(&key, pbHash, sizeof(key));
  DWORD low = 0;
  DWORD high = sub->EntryCount;

  while (low < high) {
    DWORD mid = low + (high - low) / 2;

    if (sub->Entries[mid].Key < key)
      low = mid + 1;
    else
      high = mid;
  }

  WCHAR **found = nullptr;
  DWORD count = 0;
  DWORD capacity = 0;
  DWORD err = ERROR_SUCCESS;

  for (DWORD i = low; i < sub->EntryCount && sub->Entries[i].Key == key; i++) {
    DWORD cat = sub->Entries[i].Catalog;

    if (cat >= sub->NameCount)
      continue;

    const WCHAR *name = sub->Names[cat];
    BOOL seen = FALSE;

    for (DWORD j = 0; j < count; j++) {
      if (_wcsicmp(found[j], name) == 0) {
        seen = TRUE;
        break;
      }
    }

    if (seen)
      continue;

    if (!catalog_holds(dir, name, sub->Entries[i].Offset, pbHash, cbHash))
      continue;

    if (count == capacity) {
      DWORD next = capacity ? capacity * 2 : 4;
      WCHAR **grown = MIDL_user_allocate(next * sizeof(WCHAR *));

      if (!grown) {
        err = ERROR_OUTOFMEMORY;
        break;
      }

      if (found) {
        memcpy(grown, found, count * sizeof(WCHAR *));
        MIDL_user_free(found);
      }

      found = grown;
      capacity = next;
    }

    WCHAR *copy = midl_dup_wstr(name);

    if (!copy) {
      err = ERROR_OUTOFMEMORY;
      break;
    }

    found[count++] = copy;
  }

  ReleaseSRWLockExclusive(&g_catdb_lock);

  if (err != ERROR_SUCCESS) {
    for (DWORD j = 0; j < count; j++)
      MIDL_user_free(found[j]);

    if (found)
      MIDL_user_free(found);

    return err;
  }

  if (!count)
    return ERROR_NOT_FOUND;

  *pdwNumCatalogNames = count;
  *pppwszCatalogNames = found;
  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBPauseResumeService_s(handle_t h,
                                                       unsigned long fResume)
{
  (void)fResume;
  return h ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

unsigned long WINAPI catdb_SSCatDBRebuildDatabase_s(
    handle_t h, unsigned short *pwszSubSysGUID)
{
  if (!h || !valid_guid_string(pwszSubSysGUID))
    return ERROR_INVALID_PARAMETER;

  invalidate_subsystem(pwszSubSysGUID);
  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBPrepareForCall_s(
    handle_t h, unsigned short *pwszSubSysGUID)
{
  if (!h || !valid_guid_string(pwszSubSysGUID))
    return ERROR_INVALID_PARAMETER;

  if (!ensure_cat_dir(L"CatRoot", pwszSubSysGUID) ||
      !ensure_cat_dir(L"CatRoot2", pwszSubSysGUID)) {
    return GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
  }

  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBSmartlockerDefenderCheck2_s(handle_t h)
{
  (void)h;
  return ERROR_CALL_NOT_IMPLEMENTED;
}

unsigned long WINAPI catdb_SSCatDBSendSmartAppControlBlockToast2_s(
    handle_t h, unsigned short *pwszPath, unsigned short *pwszName,
    unsigned short *pwszPublisher, unsigned long dwFlags,
    unsigned long *pdwResult)
{
  (void)h;
  (void)pwszPath;
  (void)pwszName;
  (void)pwszPublisher;
  (void)dwFlags;

  if (pdwResult)
    *pdwResult = 0;

  return ERROR_CALL_NOT_IMPLEMENTED;
}

unsigned long WINAPI catdb_SSCatDBSendSmartAppControlSwitchEnforceToast_s(
    handle_t h)
{
  (void)h;
  return ERROR_CALL_NOT_IMPLEMENTED;
}

unsigned long WINAPI catdb_SSCatDBQueryChainByCerts2_s(handle_t h)
{
  (void)h;
  return ERROR_CALL_NOT_IMPLEMENTED;
}

unsigned long WINAPI catdb_SSCatDBMpSmartLockerEnable_s(handle_t h,
                                                        unsigned long fEnable)
{
  (void)h;
  (void)fEnable;
  return ERROR_CALL_NOT_IMPLEMENTED;
}

unsigned long WINAPI catdb_SSCatDBShouldFireWintrustTelemetry_s(
    handle_t h, unsigned long *pfFire)
{
  if (!h || !pfFire)
    return ERROR_BAD_ARGUMENTS;

  *pfFire = 0;
  return ERROR_SUCCESS;
}

unsigned long WINAPI catdb_SSCatDBVerifyCertInStore_s(handle_t h)
{
  (void)h;
  return ERROR_CALL_NOT_IMPLEMENTED;
}
