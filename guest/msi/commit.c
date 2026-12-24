#include "msi_private.h"

/* Serialize and flush a sibling file before replacing the destination. The open writable handle follows the
 * replacement, so another writer cannot open the new image between replacement and our next transaction. */
UINT MimeMsiCommitDatabase(MIME_MSI_DATABASE *database)
{
    /* Read-only and package-session databases have no backing transaction to flush; Windows Installer
     * treats MsiDatabaseCommit on them as a no-op returning ERROR_SUCCESS. */
    if (!database->Writable)
        return ERROR_SUCCESS;
    if (!database->OutputPending && database->SavedRevision == database->Revision)
        return ERROR_SUCCESS;
    BYTE *image = nullptr;
    SIZE_T size = 0;
    MIME_MSI_IMAGE_EDIT edit = {.Regenerate = TRUE, .WordCount = -1};
    UINT error = MimeMsiBuildImage(database, &edit, &image, &size);
    if (error)
        return error;
    PWSTR directory = MimeMsiDuplicate(database->OutputPath);
    WCHAR temporary[MAX_PATH] = {};
    HANDLE file = INVALID_HANDLE_VALUE;
    if (!directory)
        error = ERROR_NOT_ENOUGH_MEMORY;
    else {
        PWSTR last = wcsrchr(directory, L'\\');
        if (!last)
            error = ERROR_INVALID_PARAMETER;
        else {
            last[1] = 0;
            if (!GetTempFileNameW(directory, L"msi", 0, temporary))
                error = GetLastError();
        }
    }
    if (!error) {
        file = CreateFileW(temporary, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            error = GetLastError();
    }
    SIZE_T at = 0;
    while (!error && at < size) {
        DWORD written = 0, count = size - at > 0x100000 ? 0x100000 : (DWORD)(size - at);
        if (!WriteFile(file, image + at, count, &written, nullptr))
            error = GetLastError();
        else if (!written)
            error = ERROR_WRITE_FAULT;
        at += written;
    }
    if (!error && !FlushFileBuffers(file))
        error = GetLastError();
    if (!error) {
        DWORD attributes = GetFileAttributesW(database->OutputPath);
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY))
            error = ERROR_ACCESS_DENIED;
    }
    /* FileRenameInformation cannot replace a destination with open handles, even our transaction handle.
     * The replacement stays open and locked across the rename. */
    if (!error && database->WriteLock) {
        CloseHandle(database->WriteLock);
        database->WriteLock = nullptr;
    }
    if (!error && !MoveFileExW(temporary, database->OutputPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = GetLastError();
        HANDLE lock = CreateFileW(database->OutputPath, GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (lock != INVALID_HANDLE_VALUE)
            database->WriteLock = lock;
    }
    if (!error) {
        if (database->WriteLock)
            CloseHandle(database->WriteLock);
        database->WriteLock = file;
        file = INVALID_HANDLE_VALUE;
        database->SavedRevision = database->Revision;
        database->OutputPending = FALSE;
    }
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    if (error && temporary[0])
        DeleteFileW(temporary);
    MimeMsiFree(directory);
    MimeMsiFree(image);
    return error;
}

typedef struct MIME_MSI_TRANSACTION {
  MIME_MSI_OBJECT Object;
  PWSTR Name;
  DWORD Attributes;
  DWORD OwnerThread;
  HANDLE OwnerEvent;
  BOOL Active;
  BOOL Committed;
  BOOL RolledBack;
} MIME_MSI_TRANSACTION;

static MIME_MSI_TRANSACTION *active_transaction;

static void destroy_transaction(MIME_MSI_OBJECT *object)
{
  MIME_MSI_TRANSACTION *tx = (void *)object;

  if (active_transaction == tx) {
    active_transaction = nullptr;
  }

  if (tx->OwnerEvent) {
    SetEvent(tx->OwnerEvent);
    CloseHandle(tx->OwnerEvent);
  }

  MimeMsiFree(tx->Name);
  MimeMsiFree(tx);
}

static UINT create_owner_event(HANDLE *internal, HANDLE *external)
{
  *internal = nullptr;
  *external = nullptr;

  HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!event) {
    return GetLastError();
  }

  HANDLE process = GetCurrentProcess();
  if (!DuplicateHandle(
        process,
        event,
        process,
        external,
        0,
        FALSE,
        DUPLICATE_SAME_ACCESS
      )) {
    DWORD error = GetLastError();
    CloseHandle(event);
    return error;
  }

  *internal = event;
  return ERROR_SUCCESS;
}

UINT WINAPI MsiBeginTransactionW(
  LPCWSTR name,
  DWORD attributes,
  MSIHANDLE *handle,
  HANDLE *change_event
)
{
  if (!name || !*name || !handle || (attributes & ~3u)) {
    return ERROR_INVALID_PARAMETER;
  }

  *handle = 0;
  if (change_event) {
    *change_event = nullptr;
  }

  AcquireSRWLockExclusive(&MimeMsiLock);

  if (active_transaction && active_transaction->Active) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INSTALL_ALREADY_RUNNING;
  }

  MIME_MSI_TRANSACTION *tx = MimeMsiAllocate(sizeof(*tx));
  if (!tx) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  tx->Object.Kind = MIME_MSI_KIND_TRANSACTION;
  tx->Object.Destroy = destroy_transaction;
  tx->Name = MimeMsiDuplicate(name);
  tx->Attributes = attributes;
  tx->OwnerThread = GetCurrentThreadId();
  tx->Active = TRUE;

  UINT error = tx->Name ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;

  if (!error && change_event) {
    error = create_owner_event(&tx->OwnerEvent, change_event);
  }

  if (!error) {
    *handle = MimeMsiAddHandle(&tx->Object);
    if (!*handle) {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
  }

  if (error) {
    if (change_event && *change_event) {
      CloseHandle(*change_event);
      *change_event = nullptr;
    }

    destroy_transaction(&tx->Object);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return error;
  }

  tx->Object.References++;
  active_transaction = tx;
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}

UINT WINAPI MsiJoinTransaction(
  MSIHANDLE handle,
  DWORD attributes,
  HANDLE *change_event
)
{
  if (attributes & ~3u) {
    return ERROR_INVALID_PARAMETER;
  }

  if (change_event) {
    *change_event = nullptr;
  }

  AcquireSRWLockExclusive(&MimeMsiLock);

  MIME_MSI_TRANSACTION *tx =
    (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_TRANSACTION);

  if (!tx) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE;
  }

  if (!tx->Active || active_transaction != tx) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE_STATE;
  }

  HANDLE next_event = nullptr;
  if (change_event) {
    UINT error = create_owner_event(&next_event, change_event);
    if (error) {
      ReleaseSRWLockExclusive(&MimeMsiLock);
      return error;
    }
  }

  if (tx->OwnerEvent) {
    SetEvent(tx->OwnerEvent);
    CloseHandle(tx->OwnerEvent);
  }

  tx->OwnerEvent = next_event;
  tx->OwnerThread = GetCurrentThreadId();
  tx->Attributes = attributes;
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}

UINT WINAPI MsiEndTransaction(DWORD state)
{
  if (state != MSITRANSACTIONSTATE_ROLLBACK &&
      state != MSITRANSACTIONSTATE_COMMIT) {
    return ERROR_INVALID_PARAMETER;
  }

  AcquireSRWLockExclusive(&MimeMsiLock);

  MIME_MSI_TRANSACTION *tx = active_transaction;
  if (!tx || !tx->Active) {
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return ERROR_INVALID_HANDLE_STATE;
  }

  tx->Active = FALSE;
  tx->Committed = state == MSITRANSACTIONSTATE_COMMIT;
  tx->RolledBack = state == MSITRANSACTIONSTATE_ROLLBACK;

  if (tx->OwnerEvent) {
    SetEvent(tx->OwnerEvent);
  }

  active_transaction = nullptr;
  MimeMsiRelease(&tx->Object);
  ReleaseSRWLockExclusive(&MimeMsiLock);
  return ERROR_SUCCESS;
}
