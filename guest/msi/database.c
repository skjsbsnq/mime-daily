#include "msi_private.h"

static void destroy_database(MIME_MSI_OBJECT *object)
{
    MIME_MSI_DATABASE *database = (void *)object;
    while (database->Transforms) {
        MIME_MSI_TRANSFORM *transform = database->Transforms;
        database->Transforms = transform->Next;
        MimeMsiRelease(&transform->Database->Object);
        MimeMsiFree(transform->Name);
        MimeMsiFree(transform);
    }
    while (database->Streams) {
        MIME_MSI_STREAM *stream = database->Streams;
        database->Streams = stream->Next;
        MimeMsiFree(stream->Data);
        MimeMsiFree(stream);
    }
    for (ULONG i = 0; i < database->StringCount; i++)
        MimeMsiFree(database->Strings[i]);
    MimeMsiFree(database->Strings);
    while (database->Tables) {
        MIME_MSI_TABLE *table = database->Tables;
        database->Tables = table->Next;
        MimeMsiFree(table->Data);
        MimeMsiFree(table);
    }
    MimeCfbClose(&database->File);
    if (database->Parent)
        MimeMsiRelease(&database->Parent->Object);
    else if (database->OwnedData)
        MimeMsiFree(database->Data);
    else if (database->Data)
        UnmapViewOfFile(database->Data);
    for (ULONG i = 0; i < database->PatchCount; i++)
        MimeMsiRelease(&database->Patches[i]->Object);
    MimeMsiFree(database->Patches);
    if (database->WriteLock)
        CloseHandle(database->WriteLock);
    MimeMsiFree(database->OutputPath);
    MimeMsiFree(database->Path);
    MimeMsiFree(database);
}

/* opens a sub storage, such as a transform inside a patch, as a database rooted there. */
UINT MimeMsiOpenSubStorage(MIME_MSI_DATABASE *parent, PCWSTR name, MIME_MSI_DATABASE **out)
{
    *out = nullptr;
    ULONG *list, count;
    UINT error = MimeMsiChildren(parent, &list, &count);
    if (error)
        return error;
    ULONG index = UINT32_MAX;
    for (ULONG i = 0; i < count && index == UINT32_MAX; i++) {
        MIME_CFB_ENTRY entry;
        if (MimeCfbEntry(&parent->File, list[i], &entry) && entry.Type == 1 && !_wcsicmp((PCWSTR)entry.Name, name))
            index = list[i];
    }
    MimeMsiFree(list);
    if (index == UINT32_MAX)
        return ERROR_FILE_NOT_FOUND;
    MIME_MSI_DATABASE *database = MimeMsiAllocate(sizeof(*database));
    if (!database)
        return ERROR_NOT_ENOUGH_MEMORY;
    database->Data = parent->Data;
    database->Root = index;
    if (!MimeCfbOpen(&database->File, parent->Data, parent->File.Size, MimeMsiAllocate, MimeMsiFree)) {
        MimeMsiFree(database);
        return ERROR_INSTALL_PACKAGE_INVALID;
    }
    database->Path = MimeMsiDuplicate(parent->Path);
    if (!database->Path) {
        MimeCfbClose(&database->File);
        MimeMsiFree(database);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    database->Parent = parent;
    parent->Object.References++;
    database->Object.Kind = MIME_MSI_KIND_DATABASE;
    database->Object.Destroy = destroy_database;
    error = MimeMsiLoadStrings(database);
    if (error) {
        destroy_database(&database->Object);
        return error;
    }
    *out = database;
    return ERROR_SUCCESS;
}

UINT MimeMsiOpenStorageFile(PCWSTR path, BYTE kind, MIME_MSI_DATABASE **out)
{
    if (!path || !out)
        return ERROR_INVALID_PARAMETER;
    *out = nullptr;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return GetLastError();
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || (ULONGLONG)size.QuadPart > SIZE_MAX) {
        CloseHandle(file);
        return ERROR_INSTALL_PACKAGE_INVALID;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping)
        return GetLastError();
    MIME_MSI_DATABASE *database = MimeMsiAllocate(sizeof(*database));
    if (!database) {
        CloseHandle(mapping);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    database->Data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, (SIZE_T)size.QuadPart);
    CloseHandle(mapping);
    if (database->Data) {
        PVOID snapshot = MimeMsiAllocate((SIZE_T)size.QuadPart);
        if (!snapshot) {
            destroy_database(&database->Object);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        memcpy(snapshot, database->Data, (SIZE_T)size.QuadPart);
        UnmapViewOfFile(database->Data);
        database->Data = snapshot;
        database->OwnedData = TRUE;
    }
    if (!database->Data || !MimeCfbOpen(&database->File, database->Data, (SIZE_T)size.QuadPart,
                                       MimeMsiAllocate, MimeMsiFree)) {
        destroy_database(&database->Object);
        return ERROR_INSTALL_PACKAGE_INVALID;
    }
    BYTE actual = database->File.Directory[80];
    BYTE database_clsid[] = {kind ? kind : actual, 0x10, 0x0c, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
    if ((actual != 0x82 && actual != 0x84 && actual != 0x86) ||
        memcmp(database->File.Directory + 80, database_clsid, sizeof(database_clsid))) {
        destroy_database(&database->Object);
        return ERROR_INSTALL_PACKAGE_INVALID;
    }
    DWORD characters = GetFullPathNameW(path, 0, nullptr, nullptr);
    database->Path = characters ? MimeMsiAllocate((SIZE_T)characters * sizeof(WCHAR)) : nullptr;
    if (!database->Path || !GetFullPathNameW(path, characters, database->Path, nullptr)) {
        destroy_database(&database->Object);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    database->Object.Kind = MIME_MSI_KIND_DATABASE;
    database->Object.Destroy = destroy_database;
    *out = database;
    return ERROR_SUCCESS;
}

UINT MimeMsiOpenDatabaseFile(PCWSTR path, BOOL transform, MIME_MSI_DATABASE **out)
{
    UINT error = MimeMsiOpenStorageFile(path, transform ? 0x82 : 0x84, out);
    if (error)
        return error;
    error = MimeMsiLoadStrings(*out);
    if (error) {
        destroy_database(&(*out)->Object);
        *out = nullptr;
    }
    return error;
}

UINT WINAPI MsiOpenDatabaseW(LPCWSTR path, LPCWSTR persist, MSIHANDLE *out)
{
    MIME_REMOTE(PROXY_OpenDatabaseW, UINT, MIME_ARG(path), MIME_ARG(persist), MIME_ARG(out));
    if (!path || !out)
        return ERROR_INVALID_PARAMETER;
    *out = 0;
    /* a number below the addresses is a mode of opening, and one that is no mode is refused. */
    if ((ULONG_PTR)persist < 0x10000 && ((ULONG_PTR)persist & ~(ULONG_PTR)MSIDBOPEN_PATCHFILE) > 4)
        return ERROR_INVALID_PARAMETER;
    BOOL output = (ULONG_PTR)persist >= 0x10000;
    ULONG mode = output ? 1 : (ULONG)(ULONG_PTR)persist;
    /* DIRECT/CREATE and patch databases need separate semantics; do not pretend they are transactions. */
    if (mode > 1)
        return ERROR_CALL_NOT_IMPLEMENTED;
    PWSTR output_path = nullptr;
    HANDLE write_lock = nullptr;
    UINT error = ERROR_SUCCESS;
    if (mode == 1) {
        PCWSTR target = output ? persist : path;
        DWORD length = GetFullPathNameW(target, 0, nullptr, nullptr);
        output_path = length ? MimeMsiAllocate((SIZE_T)length * sizeof(WCHAR)) : nullptr;
        if (!output_path || !GetFullPathNameW(target, length, output_path, nullptr))
            error = ERROR_INVALID_PARAMETER;
        else {
            DWORD attributes = GetFileAttributesW(output_path);
            if (attributes != INVALID_FILE_ATTRIBUTES) {
                write_lock = CreateFileW(output_path, GENERIC_READ | GENERIC_WRITE,
                                         FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (write_lock == INVALID_HANDLE_VALUE) {
                    error = GetLastError();
                    write_lock = nullptr;
                }
            } else if (!output)
                error = GetLastError();
        }
    }
    /* For an in-place transaction, acquire writer exclusivity before reading the snapshot. Otherwise a
     * competing writer can commit between the read and the lock, and this transaction would overwrite it. */
    MIME_MSI_DATABASE *database = nullptr;
    if (!error)
        error = MimeMsiOpenDatabaseFile(path, FALSE, &database);
    if (error) {
        if (write_lock)
            CloseHandle(write_lock);
        MimeMsiFree(output_path);
        return error;
    }
    database->ReadOnly = mode == 0;
    database->Writable = mode == 1;
    database->OutputPending = output;
    database->OutputPath = output_path;
    database->WriteLock = write_lock;
    AcquireSRWLockExclusive(&MimeMsiLock);
    *out = MimeMsiAddHandle(&database->Object);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    if (!*out) {
        destroy_database(&database->Object);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    return ERROR_SUCCESS;
}

static UINT db_intern_string(
  MIME_MSI_DATABASE *database,
  PCWSTR text,
  ULONG *out
)
{
  if (!text || !*text) {
    *out = 0;
    return ERROR_SUCCESS;
  }

  for (ULONG i = 1; i < database->StringCount; i++) {
    if (database->Strings[i] && !wcscmp(database->Strings[i], text)) {
      *out = i;
      return ERROR_SUCCESS;
    }
  }

  ULONG base = database->StringCount ? database->StringCount : 1;
  ULONG next = base + 1;
  if (database->StringWidth == 2 && base > 0xFFFF) {
    return ERROR_FUNCTION_FAILED;
  }

  PWSTR *strings = MimeMsiAllocate((SIZE_T)next * sizeof(PWSTR));
  if (!strings) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (database->Strings && database->StringCount) {
    memcpy(
      strings,
      database->Strings,
      (SIZE_T)database->StringCount * sizeof(PWSTR)
    );
  }

  PWSTR copy = MimeMsiDuplicate(text);
  if (!copy) {
    MimeMsiFree(strings);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  MimeMsiFree(database->Strings);
  database->Strings = strings;
  database->Strings[base] = copy;
  database->StringCount = next;
  *out = base;
  return ERROR_SUCCESS;
}

static void db_write_cell(
  MIME_MSI_TABLE *table,
  ULONG row,
  ULONG column,
  ULONG value
)
{
  const MIME_MSI_COLUMN *col = &table->Columns[column];
  BYTE *dst = table->Data + col->Offset + (SIZE_T)row * col->Width;

  for (ULONG i = 0; i < col->Width; i++) {
    dst[i] = (BYTE)(value >> (8 * i));
  }
}

static UINT db_append_row(MIME_MSI_TABLE *table, const ULONG *values)
{
  ULONG next_rows = table->Rows + 1;
  SIZE_T total = 0;

  for (ULONG c = 0; c < table->Count; c++) {
    total += (SIZE_T)next_rows * table->Columns[c].Width;
  }

  BYTE *data = MimeMsiAllocate(total ? total : 1);
  if (!data) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  SIZE_T offset = 0;
  for (ULONG c = 0; c < table->Count; c++) {
    ULONG width = table->Columns[c].Width;
    SIZE_T old_bytes = (SIZE_T)table->Rows * width;

    if (old_bytes && table->Data) {
      memcpy(data + offset, table->Data + table->Columns[c].Offset, old_bytes);
    }

    BYTE *dst = data + offset + old_bytes;
    for (ULONG i = 0; i < width; i++) {
      dst[i] = (BYTE)(values[c] >> (8 * i));
    }

    table->Columns[c].Offset = offset;
    offset += (SIZE_T)next_rows * width;
  }

  MimeMsiFree(table->Data);
  table->Data = data;
  table->Rows = next_rows;
  return ERROR_SUCCESS;
}

static UINT db_store_stream(
  MIME_MSI_DATABASE *database,
  PCWSTR name,
  const BYTE *bytes,
  SIZE_T size
)
{
  WCHAR encoded[32];
  if (!MimeMsiEncodeName(name, FALSE, encoded)) {
    return ERROR_INVALID_PARAMETER;
  }

  for (MIME_MSI_STREAM *s = database->Streams; s; s = s->Next) {
    if (!wcscmp(s->Name, encoded)) {
      BYTE *copy = MimeMsiAllocate(size ? size : 1);
      if (!copy) {
        return ERROR_NOT_ENOUGH_MEMORY;
      }

      if (size) {
        memcpy(copy, bytes, size);
      }

      MimeMsiFree(s->Data);
      s->Data = copy;
      s->Size = size;
      return ERROR_SUCCESS;
    }
  }

  MIME_MSI_STREAM *stream = MimeMsiAllocate(sizeof(*stream));
  BYTE *copy = MimeMsiAllocate(size ? size : 1);
  if (!stream || !copy) {
    MimeMsiFree(stream);
    MimeMsiFree(copy);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (size) {
    memcpy(copy, bytes, size);
  }

  wcscpy(stream->Name, encoded);
  stream->Data = copy;
  stream->Size = size;
  stream->Next = database->Streams;
  database->Streams = stream;
  return ERROR_SUCCESS;
}

void MimeMsiInvalidateTableViews(const MIME_MSI_TABLE *table);

static UINT db_register_table(
  MIME_MSI_DATABASE *database,
  MIME_MSI_TABLE *table
)
{
  MIME_MSI_TABLE *tables = nullptr;
  MIME_MSI_TABLE *columns = nullptr;
  UINT error = MimeMsiLoadTable(database, L"_Tables", &tables);

  if (!error) {
    error = MimeMsiLoadTable(database, L"_Columns", &columns);
  }

  if (error) {
    return error;
  }

  ULONG table_id = 0;
  error = db_intern_string(database, table->Name, &table_id);
  if (error) {
    return error;
  }

  BOOL listed = FALSE;
  for (ULONG row = 0; row < tables->Rows; row++) {
    PCWSTR name = MimeMsiText(database, tables, row, 0);
    if (name && !wcscmp(name, table->Name)) {
      listed = TRUE;
      break;
    }
  }

  if (!listed) {
    ULONG row_vals[1] = {table_id};
    error = db_append_row(tables, row_vals);
    if (error) {
      return error;
    }
  }

  BOOL has_cols = FALSE;
  for (ULONG row = 0; row < columns->Rows; row++) {
    PCWSTR name = MimeMsiText(database, columns, row, 0);
    if (name && !wcscmp(name, table->Name)) {
      has_cols = TRUE;
      break;
    }
  }

  if (!has_cols) {
    for (ULONG c = 0; c < table->Count; c++) {
      ULONG col_id = 0;
      error = db_intern_string(database, table->Columns[c].Name, &col_id);
      if (error) {
        return error;
      }

      table->Columns[c].Name = database->Strings[col_id];
      ULONG row_vals[4] = {
        table_id,
        0x8000u | (c + 1),
        col_id,
        0x8000u | (ULONG)table->Columns[c].Type
      };
      error = db_append_row(columns, row_vals);
      if (error) {
        return error;
      }
    }
  }

  MIME_MSI_TABLE **link = &database->Tables;
  while (*link) {
    if (!wcscmp((*link)->Name, table->Name)) {
      MIME_MSI_TABLE *old = *link;
      table->Next = old->Next;
      MimeMsiInvalidateTableViews(old);
      *link = table;
      MimeMsiFree(old->Data);
      MimeMsiFree(old);
      return ERROR_SUCCESS;
    }

    link = &(*link)->Next;
  }

  table->Next = database->Tables;
  database->Tables = table;
  return ERROR_SUCCESS;
}

static UINT idt_write_all(HANDLE file, const void *data, SIZE_T size)
{
  const BYTE *ptr = data;
  SIZE_T remaining = size;

  while (remaining) {
    DWORD chunk = remaining > 0x100000 ? 0x100000 : (DWORD)remaining;
    DWORD written = 0;
    if (!WriteFile(file, ptr, chunk, &written, nullptr) || written != chunk) {
      return GetLastError();
    }

    ptr += chunk;
    remaining -= chunk;
  }

  return ERROR_SUCCESS;
}

static UINT idt_write_text(HANDLE file, UINT codepage, PCWSTR text)
{
  if (!text || !*text) {
    return ERROR_SUCCESS;
  }

  int bytes = WideCharToMultiByte(
    codepage,
    0,
    text,
    -1,
    nullptr,
    0,
    nullptr,
    nullptr
  );
  if (bytes <= 1) {
    return ERROR_SUCCESS;
  }

  char *buf = MimeMsiAllocate((SIZE_T)bytes);
  if (!buf) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WideCharToMultiByte(codepage, 0, text, -1, buf, bytes, nullptr, nullptr);
  UINT error = idt_write_all(file, buf, (SIZE_T)(bytes - 1));
  MimeMsiFree(buf);
  return error;
}

static void idt_format_type(const MIME_MSI_COLUMN *col, WCHAR out[16])
{
  BOOL nullable = (col->Type & 0x1000) != 0;
  WCHAR kind;
  ULONG width = 0;

  if ((col->Type & 0x0fff) == 0x0900) {
    kind = L'v';
  }
  else if ((col->Type & 0x0c00) == 0x0c00) {
    kind = (col->Type & 0x0200) ? L'l' : L's';
    width = col->Type & 0xff;
  }
  else {
    kind = L'i';
    width = col->Width;
  }

  if (nullable) {
    kind = (WCHAR)(kind - (L'a' - L'A'));
  }

  _snwprintf(out, 16, L"%c%u", kind, width);
}

static BOOL idt_parse_type(
  PCWSTR spec,
  ULONG string_width,
  MIME_MSI_COLUMN *col
)
{
  if (!spec || !*spec) {
    return FALSE;
  }

  WCHAR ch = spec[0];
  BOOL nullable = ch >= L'A' && ch <= L'Z';
  WCHAR lower = nullable ? (WCHAR)(ch + (L'a' - L'A')) : ch;

  ULONG num = 0;
  for (PCWSTR p = spec + 1; *p; p++) {
    if (*p < L'0' || *p > L'9') {
      return FALSE;
    }

    num = num * 10 + (ULONG)(*p - L'0');
  }

  USHORT type = nullable ? 0x1000 : 0;

  if (lower == L's') {
    if (num > 255) {
      return FALSE;
    }

    type |= (USHORT)(0x0d00 | num);
    col->Width = string_width ? string_width : 2;
  }
  else if (lower == L'l' || lower == L'g') {
    if (num > 255) {
      return FALSE;
    }

    type |= (USHORT)(0x0f00 | num);
    col->Width = string_width ? string_width : 2;
  }
  else if (lower == L'i' || lower == L'j') {
    ULONG w = num == 4 ? 4 : 2;
    type |= (USHORT)(0x0500 | w);
    col->Width = w;
  }
  else if (lower == L'v' || lower == L'o') {
    type |= 0x0900;
    col->Width = 2;
  }
  else {
    return FALSE;
  }

  col->Type = type;
  return TRUE;
}

static void db_binary_key(
  const MIME_MSI_DATABASE *database,
  const MIME_MSI_TABLE *table,
  ULONG row,
  WCHAR out[128]
)
{
  SIZE_T at = (SIZE_T)_snwprintf(out, 128, L"%s", table->Name);

  for (ULONG c = 0; c < table->Count && at + 2 < 128; c++) {
    if (!(table->Columns[c].Type & 0x2000)) {
      continue;
    }

    if ((table->Columns[c].Type & 0x0c00) == 0x0c00) {
      PCWSTR text = MimeMsiText(database, table, row, c);
      at += (SIZE_T)_snwprintf(out + at, 128 - at, L".%s", text ? text : L"");
    }
    else {
      int val = MimeMsiInteger(table, row, c);
      at += (SIZE_T)_snwprintf(out + at, 128 - at, L".%d", val);
    }
  }
}

static UINT idt_write_escaped(HANDLE file, UINT codepage, PCWSTR text)
{
  if (!text || !*text) {
    return ERROR_SUCCESS;
  }

  SIZE_T len = wcslen(text);
  PWSTR escaped = MimeMsiAllocate((len + 1) * sizeof(WCHAR));
  if (!escaped) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  for (SIZE_T i = 0; i < len; i++) {
    WCHAR ch = text[i];
    if (ch == L'\t') {
      escaped[i] = 0x10;
    }
    else if (ch == L'\r') {
      escaped[i] = 0x11;
    }
    else if (ch == L'\n') {
      escaped[i] = 0x19;
    }
    else {
      escaped[i] = ch;
    }
  }

  UINT error = idt_write_text(file, codepage, escaped);
  MimeMsiFree(escaped);
  return error;
}

UINT WINAPI MsiDatabaseExportW(
  MSIHANDLE handle,
  LPCWSTR table_name,
  LPCWSTR folder,
  LPCWSTR file_name
)
{
  if (!table_name || !*table_name || !folder || !*folder ||
      !file_name || !*file_name) {
    return ERROR_INVALID_PARAMETER;
  }

  AcquireSRWLockShared(&MimeMsiLock);
  MIME_MSI_DATABASE *database =
    (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_DATABASE);

  if (!database) {
    ReleaseSRWLockShared(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  PWSTR full = MimeMsiJoinPath(folder, file_name);
  if (!full) {
    ReleaseSRWLockShared(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  UINT cp = database->CodePage;

  if (!_wcsicmp(table_name, L"_ForceCodepage")) {
    HANDLE file = CreateFileW(
      full,
      GENERIC_WRITE,
      0,
      nullptr,
      CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL,
      nullptr
    );
    MimeMsiFree(full);

    if (file == INVALID_HANDLE_VALUE) {
      UINT err = GetLastError();
      ReleaseSRWLockShared(&MimeMsiLock);
      return err;
    }

    WCHAR line[64];
    _snwprintf(
      line,
      RTL_NUMBER_OF(line),
      L"\r\n\r\n%u\t_ForceCodepage\r\n",
      cp
    );
    UINT error = idt_write_text(file, cp, line);
    CloseHandle(file);
    ReleaseSRWLockShared(&MimeMsiLock);
    return error;
  }

  MIME_MSI_TABLE *table = nullptr;
  UINT error = MimeMsiLoadTable(database, table_name, &table);
  if (error) {
    MimeMsiFree(full);
    ReleaseSRWLockShared(&MimeMsiLock);
    return error == ERROR_BAD_QUERY_SYNTAX ? ERROR_INVALID_TABLE : error;
  }

  HANDLE file = CreateFileW(
    full,
    GENERIC_WRITE,
    0,
    nullptr,
    CREATE_ALWAYS,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  );
  MimeMsiFree(full);

  if (file == INVALID_HANDLE_VALUE) {
    error = GetLastError();
    ReleaseSRWLockShared(&MimeMsiLock);
    return error;
  }

  for (ULONG c = 0; !error && c < table->Count; c++) {
    if (c) {
      error = idt_write_all(file, "\t", 1);
    }

    if (!error) {
      error = idt_write_text(file, cp, table->Columns[c].Name);
    }
  }

  if (!error) {
    error = idt_write_all(file, "\r\n", 2);
  }

  for (ULONG c = 0; !error && c < table->Count; c++) {
    WCHAR spec[16];
    idt_format_type(&table->Columns[c], spec);
    if (c) {
      error = idt_write_all(file, "\t", 1);
    }

    if (!error) {
      error = idt_write_text(file, cp, spec);
    }
  }

  if (!error) {
    error = idt_write_all(file, "\r\n", 2);
  }

  if (!error) {
    error = idt_write_text(file, cp, table->Name);
  }

  for (ULONG c = 0; !error && c < table->Count; c++) {
    if (!(table->Columns[c].Type & 0x2000)) {
      continue;
    }

    error = idt_write_all(file, "\t", 1);
    if (!error) {
      error = idt_write_text(file, cp, table->Columns[c].Name);
    }
  }

  if (!error) {
    error = idt_write_all(file, "\r\n", 2);
  }

  for (ULONG row = 0; !error && row < table->Rows; row++) {
    for (ULONG c = 0; !error && c < table->Count; c++) {
      if (c) {
        error = idt_write_all(file, "\t", 1);
      }

      if (error) {
        break;
      }

      const MIME_MSI_COLUMN *col = &table->Columns[c];
      if ((col->Type & 0x0fff) == 0x0900) {
        ULONG cell = MimeMsiCell(table, row, c);
        if (cell) {
          WCHAR key[128];
          db_binary_key(database, table, row, key);
          BYTE *stream_data = nullptr;
          SIZE_T stream_size = 0;
          if (!MimeMsiReadBinary(database, key, &stream_data, &stream_size)) {
            PWSTR sub = MimeMsiJoinPath(folder, table->Name);
            WCHAR ibd[140];
            _snwprintf(ibd, RTL_NUMBER_OF(ibd), L"%s.ibd", key);
            if (sub) {
              CreateDirectoryW(sub, nullptr);
              PWSTR bin_path = MimeMsiJoinPath(sub, ibd);
              if (bin_path) {
                HANDLE bf = CreateFileW(
                  bin_path,
                  GENERIC_WRITE,
                  0,
                  nullptr,
                  CREATE_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL,
                  nullptr
                );
                if (bf != INVALID_HANDLE_VALUE) {
                  idt_write_all(bf, stream_data, stream_size);
                  CloseHandle(bf);
                }

                MimeMsiFree(bin_path);
              }

              MimeMsiFree(sub);
            }

            MimeMsiFree(stream_data);
            error = idt_write_text(file, cp, ibd);
          }
        }
      }
      else if ((col->Type & 0x0c00) == 0x0c00) {
        PCWSTR text = MimeMsiText(database, table, row, c);
        if (text && *text) {
          error = idt_write_escaped(file, cp, text);
        }
      }
      else {
        int val = MimeMsiInteger(table, row, c);
        if (val != MSI_NULL_INTEGER) {
          WCHAR num[32];
          _snwprintf(num, RTL_NUMBER_OF(num), L"%d", val);
          error = idt_write_text(file, cp, num);
        }
      }
    }

    if (!error) {
      error = idt_write_all(file, "\r\n", 2);
    }
  }

  CloseHandle(file);
  ReleaseSRWLockShared(&MimeMsiLock);
  return error;
}

static PWSTR idt_next_line(PWSTR *cursor)
{
  PWSTR start = *cursor;
  if (!start || !*start) {
    return nullptr;
  }

  PWSTR p = start;
  while (*p && *p != L'\r' && *p != L'\n') {
    p++;
  }

  if (*p == L'\r') {
    *p++ = 0;
    if (*p == L'\n') {
      p++;
    }
  }
  else if (*p == L'\n') {
    *p++ = 0;
  }

  *cursor = p;
  return start;
}

static ULONG idt_split_tabs(PWSTR line, PWSTR fields[64])
{
  ULONG count = 0;
  PWSTR p = line;

  for (;;) {
    if (count < 64) {
      fields[count++] = p;
    }

    PWSTR tab = wcschr(p, L'\t');
    if (!tab) {
      break;
    }

    *tab = 0;
    p = tab + 1;
  }

  return count;
}

static void idt_unescape(PWSTR text)
{
  for (PWSTR p = text; *p; p++) {
    if (*p == 0x10) {
      *p = L'\t';
    }
    else if (*p == 0x11) {
      *p = L'\r';
    }
    else if (*p == 0x19) {
      *p = L'\n';
    }
  }
}

static UINT read_file_bytes(PCWSTR path, BYTE **out, SIZE_T *size)
{
  *out = nullptr;
  *size = 0;

  HANDLE file = CreateFileW(
    path,
    GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_DELETE,
    nullptr,
    OPEN_EXISTING,
    0,
    nullptr
  );
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }

  LARGE_INTEGER length;
  if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
      (ULONGLONG)length.QuadPart > 64 * 1024 * 1024) {
    CloseHandle(file);
    return ERROR_INVALID_DATA;
  }

  SIZE_T total = (SIZE_T)length.QuadPart;
  BYTE *buf = MimeMsiAllocate(total + 2);
  if (!buf) {
    CloseHandle(file);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  SIZE_T at = 0;
  UINT error = ERROR_SUCCESS;
  while (at < total) {
    DWORD chunk = total - at > 0x100000 ? 0x100000 : (DWORD)(total - at);
    DWORD got = 0;
    if (!ReadFile(file, buf + at, chunk, &got, nullptr) || !got) {
      error = GetLastError();
      break;
    }

    at += got;
  }

  CloseHandle(file);
  if (error) {
    MimeMsiFree(buf);
    return error;
  }

  *out = buf;
  *size = total;
  return ERROR_SUCCESS;
}

UINT WINAPI MsiDatabaseImportW(
  MSIHANDLE handle,
  LPCWSTR folder,
  LPCWSTR file_name
)
{
  if (!folder || !*folder || !file_name || !*file_name) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR full = MimeMsiJoinPath(folder, file_name);
  if (!full) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  BYTE *raw = nullptr;
  SIZE_T raw_size = 0;
  UINT error = read_file_bytes(full, &raw, &raw_size);
  MimeMsiFree(full);
  if (error) {
    return error;
  }

  AcquireSRWLockExclusive(&MimeMsiLock);
  MIME_MSI_DATABASE *database =
    (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_DATABASE);

  if (!database) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    MimeMsiFree(raw);
    return ERROR_INVALID_HANDLE;
  }

  UINT cp = database->CodePage;
  int wlen = MultiByteToWideChar(
    cp,
    0,
    (PCSTR)raw,
    (int)raw_size,
    nullptr,
    0
  );
  PWSTR text = wlen >= 0 ?
    MimeMsiAllocate(((SIZE_T)wlen + 1) * sizeof(WCHAR)) : nullptr;

  if (!text) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    MimeMsiFree(raw);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (wlen > 0) {
    MultiByteToWideChar(cp, 0, (PCSTR)raw, (int)raw_size, text, wlen);
  }

  MimeMsiFree(raw);

  PWSTR cursor = text;
  PWSTR line1 = idt_next_line(&cursor);
  PWSTR line2 = idt_next_line(&cursor);
  PWSTR line3 = idt_next_line(&cursor);

  if (!line1 || !line2 || !line3) {
    MimeMsiFree(text);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_FUNCTION_FAILED;
  }

  PWSTR meta[64];
  ULONG meta_count = idt_split_tabs(line3, meta);

  if (meta_count >= 2 && !_wcsicmp(meta[1], L"_ForceCodepage")) {
    ULONG next_cp = 0;
    for (PCWSTR p = meta[0]; *p >= L'0' && *p <= L'9'; p++) {
      next_cp = next_cp * 10 + (ULONG)(*p - L'0');
    }

    database->CodePage = next_cp;
    database->Changes++;
    database->Revision++;
    MimeMsiFree(text);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_SUCCESS;
  }

  PWSTR names[64], types[64];
  ULONG name_count = idt_split_tabs(line1, names);
  ULONG type_count = idt_split_tabs(line2, types);

  ULONG table_idx = 0;
  if (meta_count >= 2 && meta[0][0] >= L'0' && meta[0][0] <= L'9') {
    table_idx = 1;
  }

  if (!name_count || name_count != type_count || name_count > 64 ||
      meta_count <= table_idx + 1 ||
      wcslen(meta[table_idx]) >= RTL_NUMBER_OF(((MIME_MSI_TABLE *)0)->Name)) {
    MimeMsiFree(text);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_FUNCTION_FAILED;
  }

  MIME_MSI_TABLE *table = MimeMsiAllocate(sizeof(*table));
  if (!table) {
    MimeMsiFree(text);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  wcscpy(table->Name, meta[table_idx]);
  table->Count = name_count;

  for (ULONG c = 0; c < name_count; c++) {
    if (!idt_parse_type(types[c], database->StringWidth, &table->Columns[c])) {
      error = ERROR_FUNCTION_FAILED;
      break;
    }

    ULONG col_id = 0;
    error = db_intern_string(database, names[c], &col_id);
    if (error) {
      break;
    }

    table->Columns[c].Name = database->Strings[col_id];
  }

  if (!error) {
    ULONG pk_count = 0;
    for (ULONG k = table_idx + 1; k < meta_count; k++) {
      for (ULONG c = 0; c < table->Count; c++) {
        if (!wcscmp(table->Columns[c].Name, meta[k])) {
          table->Columns[c].Type |= 0x2000;
          table->Columns[c].Type &= (USHORT)~0x1000;
          pk_count++;
          break;
        }
      }
    }

    if (!pk_count) {
      error = ERROR_FUNCTION_FAILED;
    }
  }

  PWSTR row_line;
  while (!error && (row_line = idt_next_line(&cursor)) != nullptr) {
    if (!*row_line) {
      continue;
    }

    PWSTR fields[64] = {};
    ULONG fcount = idt_split_tabs(row_line, fields);
    ULONG values[64] = {};

    for (ULONG c = 0; !error && c < table->Count; c++) {
      PWSTR val = c < fcount ? fields[c] : L"";
      const MIME_MSI_COLUMN *col = &table->Columns[c];

      if ((col->Type & 0x0fff) == 0x0900) {
        if (*val) {
          values[c] = 1;
        }
      }
      else if ((col->Type & 0x0c00) == 0x0c00) {
        if (*val) {
          idt_unescape(val);
          error = db_intern_string(database, val, &values[c]);
        }
        else if (!(col->Type & 0x1000)) {
          error = ERROR_FUNCTION_FAILED;
        }
      }
      else if (*val) {
        BOOL neg = val[0] == L'-';
        PCWSTR p = neg ? val + 1 : val;
        ULONG mag = 0;
        if (!*p) {
          error = ERROR_FUNCTION_FAILED;
        }

        while (!error && *p) {
          if (*p < L'0' || *p > L'9') {
            error = ERROR_FUNCTION_FAILED;
            break;
          }

          mag = mag * 10 + (ULONG)(*p++ - L'0');
        }

        if (!error) {
          int signed_val = neg ? -(int)mag : (int)mag;
          values[c] = col->Width == 2 ?
            (ULONG)((signed_val + 0x8000) & 0xFFFF) :
            ((ULONG)signed_val ^ 0x80000000u);
        }
      }
      else if (!(col->Type & 0x1000)) {
        error = ERROR_FUNCTION_FAILED;
      }
    }

    if (!error) {
      error = db_append_row(table, values);
    }

    if (!error) {
      ULONG row_idx = table->Rows - 1;
      for (ULONG c = 0; !error && c < table->Count; c++) {
        const MIME_MSI_COLUMN *col = &table->Columns[c];
        if ((col->Type & 0x0fff) != 0x0900 || c >= fcount || !*fields[c]) {
          continue;
        }

        PWSTR sub = MimeMsiJoinPath(folder, table->Name);
        PWSTR bin_path = sub ? MimeMsiJoinPath(sub, fields[c]) : nullptr;
        BYTE *bin_data = nullptr;
        SIZE_T bin_size = 0;

        if (bin_path && !read_file_bytes(bin_path, &bin_data, &bin_size)) {
          WCHAR key[128];
          db_binary_key(database, table, row_idx, key);
          error = db_store_stream(database, key, bin_data, bin_size);
          MimeMsiFree(bin_data);
        }

        MimeMsiFree(bin_path);
        MimeMsiFree(sub);
      }
    }
  }

  if (!error) {
    error = db_register_table(database, table);
  }

  if (error) {
    MimeMsiFree(table->Data);
    MimeMsiFree(table);
  }
  else {
    database->Changes++;
    database->Revision++;
  }

  MimeMsiFree(text);
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return error;
}

static BOOL db_same_cell(
  const MIME_MSI_DATABASE *left_db,
  const MIME_MSI_TABLE *left,
  ULONG left_row,
  const MIME_MSI_DATABASE *right_db,
  const MIME_MSI_TABLE *right,
  ULONG right_row,
  ULONG column
)
{
  const MIME_MSI_COLUMN *col = &left->Columns[column];
  if ((col->Type & 0x0c00) == 0x0c00) {
    PCWSTR a = MimeMsiText(left_db, left, left_row, column);
    PCWSTR b = MimeMsiText(right_db, right, right_row, column);
    if (!a || !*a) {
      return !b || !*b;
    }

    return b && !wcscmp(a, b);
  }

  if ((col->Type & 0x0fff) == 0x0900) {
    return MimeMsiCell(left, left_row, column) ==
      MimeMsiCell(right, right_row, column);
  }

  return MimeMsiInteger(left, left_row, column) ==
    MimeMsiInteger(right, right_row, column);
}

static UINT db_copy_row(
  MIME_MSI_DATABASE *dst_db,
  MIME_MSI_TABLE *dst,
  MIME_MSI_DATABASE *src_db,
  const MIME_MSI_TABLE *src,
  ULONG src_row
)
{
  ULONG values[64] = {};

  for (ULONG c = 0; c < src->Count; c++) {
    const MIME_MSI_COLUMN *col = &src->Columns[c];
    if ((col->Type & 0x0c00) == 0x0c00) {
      PCWSTR text = MimeMsiText(src_db, src, src_row, c);
      UINT error = db_intern_string(dst_db, text, &values[c]);
      if (error) {
        return error;
      }
    }
    else {
      values[c] = MimeMsiCell(src, src_row, c);
    }
  }

  UINT error = db_append_row(dst, values);
  if (error) {
    return error;
  }

  for (ULONG c = 0; c < src->Count; c++) {
    if ((src->Columns[c].Type & 0x0fff) == 0x0900 && values[c]) {
      WCHAR key[128];
      db_binary_key(src_db, src, src_row, key);
      BYTE *bytes = nullptr;
      SIZE_T size = 0;
      if (!MimeMsiReadBinary(src_db, key, &bytes, &size)) {
        error = db_store_stream(dst_db, key, bytes, size);
        MimeMsiFree(bytes);
        if (error) {
          return error;
        }
      }
    }
  }

  return ERROR_SUCCESS;
}

static BOOL is_system_table(PCWSTR name)
{
  return !wcscmp(name, L"_Tables") || !wcscmp(name, L"_Columns") ||
    !wcscmp(name, L"_Streams") || !wcscmp(name, L"_Storages") ||
    !wcscmp(name, L"_StringPool") || !wcscmp(name, L"_StringData");
}

static UINT record_merge_conflict(
  MIME_MSI_DATABASE *database,
  PCWSTR error_table,
  PCWSTR table_name,
  ULONG conflicts
)
{
  MIME_MSI_TABLE *err_tbl = nullptr;
  UINT error = MimeMsiLoadTable(database, error_table, &err_tbl);

  if (error == ERROR_BAD_QUERY_SYNTAX) {
    err_tbl = MimeMsiAllocate(sizeof(*err_tbl));
    if (!err_tbl) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    lstrcpynW(err_tbl->Name, error_table, RTL_NUMBER_OF(err_tbl->Name));
    err_tbl->Count = 2;

    ULONG c0 = 0, c1 = 0;
    error = db_intern_string(database, L"Table", &c0);
    if (!error) {
      error = db_intern_string(database, L"NumRowMergeConflicts", &c1);
    }

    if (error) {
      MimeMsiFree(err_tbl);
      return error;
    }

    ULONG sw = database->StringWidth ? database->StringWidth : 2;
    err_tbl->Columns[0] = (MIME_MSI_COLUMN){
      database->Strings[c0], 0x2dff, sw, 0
    };
    err_tbl->Columns[1] = (MIME_MSI_COLUMN){
      database->Strings[c1], 0x0502, 2, 0
    };
    error = db_register_table(database, err_tbl);
    if (error) {
      MimeMsiFree(err_tbl);
      return error;
    }
  }
  else if (error) {
    return error;
  }

  ULONG name_id = 0;
  error = db_intern_string(database, table_name, &name_id);
  if (error) {
    return error;
  }

  for (ULONG row = 0; row < err_tbl->Rows; row++) {
    PCWSTR existing = MimeMsiText(database, err_tbl, row, 0);
    if (existing && !wcscmp(existing, table_name)) {
      int cur = MimeMsiInteger(err_tbl, row, 1);
      int next = (cur == MSI_NULL_INTEGER ? 0 : cur) + (int)conflicts;
      db_write_cell(err_tbl, row, 1, (ULONG)((next + 0x8000) & 0xFFFF));
      return ERROR_SUCCESS;
    }
  }

  ULONG vals[2] = {name_id, (ULONG)(((int)conflicts + 0x8000) & 0xFFFF)};
  return db_append_row(err_tbl, vals);
}

UINT WINAPI MsiDatabaseMergeW(
  MSIHANDLE dst_handle,
  MSIHANDLE src_handle,
  LPCWSTR error_table
)
{
  AcquireSRWLockExclusive(&MimeMsiLock);
  MIME_MSI_DATABASE *dst_db =
    (void *)MimeMsiGetHandle(dst_handle, MIME_MSI_KIND_DATABASE);
  MIME_MSI_DATABASE *src_db =
    (void *)MimeMsiGetHandle(src_handle, MIME_MSI_KIND_DATABASE);

  if (!dst_db || !src_db) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  MIME_MSI_TABLE *src_tables = nullptr;
  UINT error = MimeMsiLoadTable(src_db, L"_Tables", &src_tables);
  ULONG total_conflicts = 0;

  for (ULONG t = 0; !error && t < src_tables->Rows; t++) {
    PCWSTR name = MimeMsiText(src_db, src_tables, t, 0);
    if (!name || !*name || is_system_table(name)) {
      continue;
    }

    MIME_MSI_TABLE *src = nullptr;
    error = MimeMsiLoadTable(src_db, name, &src);
    if (error) {
      break;
    }

    MIME_MSI_TABLE *dst = nullptr;
    UINT load_err = MimeMsiLoadTable(dst_db, name, &dst);

    if (load_err == ERROR_BAD_QUERY_SYNTAX) {
      dst = MimeMsiAllocate(sizeof(*dst));
      if (!dst) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        break;
      }

      wcscpy(dst->Name, src->Name);
      dst->Count = src->Count;

      for (ULONG c = 0; c < src->Count; c++) {
        ULONG col_id = 0;
        error = db_intern_string(dst_db, src->Columns[c].Name, &col_id);
        if (error) {
          break;
        }

        dst->Columns[c].Name = dst_db->Strings[col_id];
        dst->Columns[c].Type = src->Columns[c].Type;
        dst->Columns[c].Width = (src->Columns[c].Type & 0x0c00) == 0x0c00 ?
          (dst_db->StringWidth ? dst_db->StringWidth : 2) :
          src->Columns[c].Width;
      }

      if (!error) {
        error = db_register_table(dst_db, dst);
      }

      if (error) {
        MimeMsiFree(dst);
        break;
      }

      for (ULONG r = 0; !error && r < src->Rows; r++) {
        error = db_copy_row(dst_db, dst, src_db, src, r);
      }

      continue;
    }
    else if (load_err) {
      error = load_err;
      break;
    }

    if (dst->Count != src->Count) {
      error = ERROR_DATATYPE_MISMATCH;
      break;
    }

    for (ULONG c = 0; c < src->Count; c++) {
      if ((dst->Columns[c].Type & 0x2c00) != (src->Columns[c].Type & 0x2c00)) {
        error = ERROR_DATATYPE_MISMATCH;
        break;
      }
    }

    if (error) {
      break;
    }

    ULONG table_conflicts = 0;
    for (ULONG sr = 0; !error && sr < src->Rows; sr++) {
      ULONG match = dst->Rows;
      for (ULONG dr = 0; dr < dst->Rows; dr++) {
        BOOL key_same = TRUE;
        for (ULONG c = 0; c < src->Count; c++) {
          if ((src->Columns[c].Type & 0x2000) &&
              !db_same_cell(dst_db, dst, dr, src_db, src, sr, c)) {
            key_same = FALSE;
            break;
          }
        }

        if (key_same) {
          match = dr;
          break;
        }
      }

      if (match == dst->Rows) {
        error = db_copy_row(dst_db, dst, src_db, src, sr);
      }
      else {
        BOOL row_same = TRUE;
        for (ULONG c = 0; c < src->Count; c++) {
          if (!db_same_cell(dst_db, dst, match, src_db, src, sr, c)) {
            row_same = FALSE;
            break;
          }
        }

        if (!row_same) {
          table_conflicts++;
        }
      }
    }

    if (!error && table_conflicts) {
      total_conflicts += table_conflicts;
      if (error_table && *error_table) {
        error = record_merge_conflict(
          dst_db,
          error_table,
          name,
          table_conflicts
        );
      }
    }
  }

  if (!error) {
    dst_db->Changes++;
    dst_db->Revision++;
    if (total_conflicts) {
      error = ERROR_FUNCTION_FAILED;
    }
  }

  ReleaseSRWLockExclusive(&MimeMsiLock);
  return error;
}

UINT WINAPI MsiVerifyPackageW(LPCWSTR path)
{
  if (!path || !*path) {
    return ERROR_INVALID_PARAMETER;
  }

  MIME_MSI_DATABASE *database = nullptr;
  UINT error = MimeMsiOpenDatabaseFile(path, FALSE, &database);
  if (error) {
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
        error == ERROR_NOT_ENOUGH_MEMORY ||
        error == ERROR_INSTALL_PACKAGE_INVALID) {
      return error;
    }

    return ERROR_INSTALL_PACKAGE_OPEN_FAILED;
  }

  MIME_MSI_TABLE *tables = nullptr;
  MIME_MSI_TABLE *columns = nullptr;
  error = MimeMsiLoadTable(database, L"_Tables", &tables);
  if (!error) {
    error = MimeMsiLoadTable(database, L"_Columns", &columns);
  }

  database->Object.Destroy(&database->Object);
  return error ? ERROR_INSTALL_PACKAGE_INVALID : ERROR_SUCCESS;
}
