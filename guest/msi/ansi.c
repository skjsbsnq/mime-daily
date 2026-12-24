#include "msi_private.h"
#include "automation.h"

/*
 * the ANSI installer functions, which convert their text with the system code page and call the wide ones, and the
 * session functions custom actions call: run mode, component state, language, record streams.
 */

static PWSTR to_wide(PCSTR text)
{
    if (!text)
        return nullptr;
    int count = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    PWSTR wide = count ? MimeMsiAllocate((SIZE_T)count * sizeof(WCHAR)) : nullptr;
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, count);
    return wide;
}

/* the size is in bytes without the terminator, and a short buffer gets a truncated copy. */
static UINT copy_ansi(PCWSTR text, LPSTR out, LPDWORD size)
{
    if (!size)
        return ERROR_INVALID_PARAMETER;
    int length = WideCharToMultiByte(CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length)
        length--;
    DWORD capacity = *size;
    *size = (DWORD)length;
    if (!out)
        return capacity ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    if (!capacity)
        return ERROR_MORE_DATA;
    char *copy = MimeMsiAllocate((SIZE_T)length + 1);
    if (!copy)
        return ERROR_NOT_ENOUGH_MEMORY;
    WideCharToMultiByte(CP_ACP, 0, text, -1, copy, length + 1, nullptr, nullptr);
    DWORD copied = (DWORD)length < capacity ? (DWORD)length : capacity - 1;
    memcpy(out, copy, copied);
    out[copied] = 0;
    MimeMsiFree(copy);
    return (DWORD)length >= capacity ? ERROR_MORE_DATA : ERROR_SUCCESS;
}

#define WITH_WIDE(a, name_a) PWSTR name_a = to_wide(a)

UINT WINAPI MsiGetPropertyA(MSIHANDLE handle, LPCSTR name, LPSTR out, LPDWORD size)
{
    if (!name || !size)
        return ERROR_INVALID_PARAMETER;
    PWSTR wide = to_wide(name);
    if (!wide)
        return ERROR_NOT_ENOUGH_MEMORY;
    DWORD needed = 0;
    WCHAR probe[1];
    UINT error = MsiGetPropertyW(handle, wide, probe, &needed);
    if (error && error != ERROR_MORE_DATA) {
        MimeMsiFree(wide);
        return error;
    }
    PWSTR text = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
    DWORD capacity = needed + 1;
    error = text ? MsiGetPropertyW(handle, wide, text, &capacity) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error)
        error = copy_ansi(text, out, size);
    MimeMsiFree(text);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSetPropertyA(MSIHANDLE handle, LPCSTR name, LPCSTR value)
{
    PWSTR wide_name = to_wide(name), wide_value = to_wide(value);
    UINT error = (name && !wide_name) || (value && !wide_value) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiSetPropertyW(handle, wide_name, wide_value);
    MimeMsiFree(wide_name);
    MimeMsiFree(wide_value);
    return error;
}

UINT WINAPI MsiRecordSetStringA(MSIHANDLE record, UINT field, LPCSTR value)
{
    PWSTR wide = to_wide(value);
    UINT error = value && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiRecordSetStringW(record, field, wide);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiRecordGetStringA(MSIHANDLE record, UINT field, LPSTR out, LPDWORD size)
{
    if (!size)
        return ERROR_INVALID_PARAMETER;
    DWORD needed = 0;
    WCHAR probe[1];
    UINT error = MsiRecordGetStringW(record, field, probe, &needed);
    if (error && error != ERROR_MORE_DATA)
        return error;
    PWSTR text = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
    DWORD capacity = needed + 1;
    error = text ? MsiRecordGetStringW(record, field, text, &capacity) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error)
        error = copy_ansi(text, out, size);
    MimeMsiFree(text);
    return error;
}

UINT WINAPI MsiOpenDatabaseA(LPCSTR path, LPCSTR persist, MSIHANDLE *out)
{
    PWSTR wide = to_wide(path);
    BOOL output = (ULONG_PTR)persist >= 0x10000;
    PWSTR target = output ? to_wide(persist) : nullptr;
    UINT error = (path && !wide) || (output && !target) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiOpenDatabaseW(wide, output ? target : (LPCWSTR)persist, out);
    MimeMsiFree(target);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiDatabaseOpenViewA(MSIHANDLE database, LPCSTR query, MSIHANDLE *view)
{
    PWSTR wide = to_wide(query);
    UINT error = query && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseOpenViewW(database, wide, view);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiOpenPackageExA(LPCSTR path, DWORD options, MSIHANDLE *out)
{
    PWSTR wide = to_wide(path);
    UINT error = path && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiOpenPackageExW(wide, options, out);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiOpenPackageA(LPCSTR path, MSIHANDLE *out)
{
    return MsiOpenPackageExA(path, 0, out);
}

UINT WINAPI MsiInstallProductA(LPCSTR path, LPCSTR command)
{
    PWSTR wide_path = to_wide(path), wide_command = to_wide(command);
    UINT error = (path && !wide_path) || (command && !wide_command) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiInstallProductW(wide_path, wide_command);
    MimeMsiFree(wide_path);
    MimeMsiFree(wide_command);
    return error;
}

MSICONDITION WINAPI MsiEvaluateConditionA(MSIHANDLE handle, LPCSTR condition)
{
    PWSTR wide = to_wide(condition);
    MSICONDITION result = condition && !wide ? MSICONDITION_ERROR : MsiEvaluateConditionW(handle, wide);
    MimeMsiFree(wide);
    return result;
}

UINT WINAPI MsiDoActionA(MSIHANDLE handle, LPCSTR action)
{
    PWSTR wide = to_wide(action);
    UINT error = action && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiDoActionW(handle, wide);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSequenceA(MSIHANDLE handle, LPCSTR table, int mode)
{
    PWSTR wide = to_wide(table);
    UINT error = table && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiSequenceW(handle, wide, mode);
    MimeMsiFree(wide);
    return error;
}

static UINT path_a(MSIHANDLE handle, LPCSTR folder, LPSTR out, LPDWORD size, BOOL source)
{
    PWSTR wide = to_wide(folder);
    if (!wide)
        return folder ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_PARAMETER;
    DWORD needed = 0;
    WCHAR probe[1];
    UINT error = source ? MsiGetSourcePathW(handle, wide, probe, &needed) : MsiGetTargetPathW(handle, wide, probe, &needed);
    if (!error || error == ERROR_MORE_DATA) {
        PWSTR text = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
        DWORD capacity = needed + 1;
        error = !text ? ERROR_NOT_ENOUGH_MEMORY : source ? MsiGetSourcePathW(handle, wide, text, &capacity) :
                                                             MsiGetTargetPathW(handle, wide, text, &capacity);
        if (!error)
            error = copy_ansi(text, out, size);
        MimeMsiFree(text);
    }
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiGetTargetPathA(MSIHANDLE handle, LPCSTR folder, LPSTR out, LPDWORD size)
{
    return path_a(handle, folder, out, size, FALSE);
}

UINT WINAPI MsiGetSourcePathA(MSIHANDLE handle, LPCSTR folder, LPSTR out, LPDWORD size)
{
    return path_a(handle, folder, out, size, TRUE);
}

UINT WINAPI MsiSetTargetPathA(MSIHANDLE handle, LPCSTR folder, LPCSTR path)
{
    PWSTR wide_folder = to_wide(folder), wide_path = to_wide(path);
    UINT error = (folder && !wide_folder) || (path && !wide_path) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiSetTargetPathW(handle, wide_folder, wide_path);
    MimeMsiFree(wide_folder);
    MimeMsiFree(wide_path);
    return error;
}

UINT WINAPI MsiFormatRecordA(MSIHANDLE install, MSIHANDLE record, LPSTR out, LPDWORD size)
{
    if (!size)
        return ERROR_INVALID_PARAMETER;
    DWORD needed = 0;
    WCHAR probe[1];
    UINT error = MsiFormatRecordW(install, record, probe, &needed);
    if (error && error != ERROR_MORE_DATA)
        return error;
    PWSTR text = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
    DWORD capacity = needed + 1;
    error = text ? MsiFormatRecordW(install, record, text, &capacity) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error)
        error = copy_ansi(text, out, size);
    MimeMsiFree(text);
    return error;
}

UINT WINAPI MsiGetProductInfoA(LPCSTR product, LPCSTR attribute, LPSTR out, LPDWORD size)
{
    PWSTR wide_product = to_wide(product), wide_attribute = to_wide(attribute);
    UINT error = (product && !wide_product) || (attribute && !wide_attribute) ? ERROR_NOT_ENOUGH_MEMORY : ERROR_SUCCESS;
    if (!error && !size)
        error = out ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    if (!error && size) {
        DWORD needed = 0;
        WCHAR probe[1];
        error = MsiGetProductInfoW(wide_product, wide_attribute, probe, &needed);
        if (!error || error == ERROR_MORE_DATA) {
            PWSTR text = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
            DWORD capacity = needed + 1;
            error = text ? MsiGetProductInfoW(wide_product, wide_attribute, text, &capacity) : ERROR_NOT_ENOUGH_MEMORY;
            if (!error)
                error = copy_ansi(text, out, size);
            MimeMsiFree(text);
        }
    }
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_attribute);
    return error;
}

INSTALLSTATE WINAPI MsiQueryProductStateA(LPCSTR product)
{
    PWSTR wide = to_wide(product);
    INSTALLSTATE state = product && !wide ? INSTALLSTATE_INVALIDARG : MsiQueryProductStateW(wide);
    MimeMsiFree(wide);
    return state;
}

UINT WINAPI MsiEnumRelatedProductsA(LPCSTR upgrade, DWORD reserved, DWORD index, LPSTR product)
{
    PWSTR wide = to_wide(upgrade);
    WCHAR code[39];
    UINT error = upgrade && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiEnumRelatedProductsW(wide, reserved, index, code);
    if (!error && product)
        WideCharToMultiByte(CP_ACP, 0, code, -1, product, 39, nullptr, nullptr);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiEnumProductsA(DWORD index, LPSTR product)
{
    WCHAR code[39];
    UINT error = product ? MsiEnumProductsW(index, code) : ERROR_INVALID_PARAMETER;
    if (!error)
        WideCharToMultiByte(CP_ACP, 0, code, -1, product, 39, nullptr, nullptr);
    return error;
}

UINT WINAPI MsiRemovePatchesA(LPCSTR patches, LPCSTR product, INSTALLTYPE type, LPCSTR command)
{
    PWSTR wide_patches = to_wide(patches), wide_product = to_wide(product), wide_command = to_wide(command);
    UINT error = (patches && !wide_patches) || (product && !wide_product) || (command && !wide_command) ?
                 ERROR_NOT_ENOUGH_MEMORY : MsiRemovePatchesW(wide_patches, wide_product, type, wide_command);
    MimeMsiFree(wide_patches);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_command);
    return error;
}

INSTALLSTATE WINAPI MsiLocateComponentA(LPCSTR component, LPSTR out, LPDWORD size)
{
    PWSTR wide = to_wide(component);
    WCHAR path[MAX_PATH];
    DWORD length = MAX_PATH;
    INSTALLSTATE state = component && !wide ? INSTALLSTATE_INVALIDARG : MsiLocateComponentW(wide, out ? path : nullptr, &length);
    if (out && size && (state == INSTALLSTATE_LOCAL || state == INSTALLSTATE_SOURCE || state == INSTALLSTATE_ABSENT)) {
        int needed = WideCharToMultiByte(CP_ACP, 0, path, -1, nullptr, 0, nullptr, nullptr);
        if (needed > 0 && (DWORD)needed <= *size) {
            WideCharToMultiByte(CP_ACP, 0, path, -1, out, needed, nullptr, nullptr);
            *size = (DWORD)needed - 1;
        } else {
            *size = needed > 0 ? (DWORD)needed - 1 : 0;
            state = INSTALLSTATE_MOREDATA;
        }
    } else if (!out && size && state != INSTALLSTATE_INVALIDARG) {
        *size = length;
    }
    MimeMsiFree(wide);
    return state;
}

UINT WINAPI MsiSourceListAddSourceExA(LPCSTR product, LPCSTR sid, MSIINSTALLCONTEXT context, DWORD options,
                                      LPCSTR source, DWORD index)
{
    PWSTR wide_product = to_wide(product), wide_sid = to_wide(sid), wide_source = to_wide(source);
    UINT error = (product && !wide_product) || (sid && !wide_sid) || (source && !wide_source) ?
                 ERROR_NOT_ENOUGH_MEMORY :
                 MsiSourceListAddSourceExW(wide_product, wide_sid, context, options, wide_source, index);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_sid);
    MimeMsiFree(wide_source);
    return error;
}

UINT WINAPI MsiConfigureProductExA(LPCSTR product, int level, INSTALLSTATE state, LPCSTR command)
{
    PWSTR wide_product = to_wide(product), wide_command = to_wide(command);
    UINT error = (product && !wide_product) || (command && !wide_command) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiConfigureProductExW(wide_product, level, state, wide_command);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_command);
    return error;
}

UINT WINAPI MsiConfigureProductW(LPCWSTR product, int level, INSTALLSTATE state)
{
    return MsiConfigureProductExW(product, level, state, nullptr);
}

UINT WINAPI MsiConfigureProductA(LPCSTR product, int level, INSTALLSTATE state)
{
    return MsiConfigureProductExA(product, level, state, nullptr);
}

UINT WINAPI MsiReinstallProductA(LPCSTR product, DWORD mode)
{
    PWSTR wide = to_wide(product);
    UINT error = product && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiReinstallProductW(wide, mode);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiReinstallFeatureA(LPCSTR product, LPCSTR feature, DWORD mode)
{
    PWSTR wide_product = to_wide(product), wide_feature = to_wide(feature);
    UINT error = (product && !wide_product) || (feature && !wide_feature) ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiReinstallFeatureW(wide_product, wide_feature, mode);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_feature);
    return error;
}

/* ------------------------------------------------------------------ streams */

UINT WINAPI MsiRecordReadStream(MSIHANDLE handle, UINT field, char *buffer, LPDWORD size)
{
    MIME_REMOTE(PROXY_RecordReadStream, UINT, MIME_ARG(handle), MIME_ARG(field), MIME_ARG(buffer), MIME_ARG(size));
    if (!size)
        return ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_RECORD *record = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_RECORD);
    UINT error = !record ? ERROR_INVALID_HANDLE : field > record->Count ? ERROR_INVALID_PARAMETER :
                 record->Fields[field].Kind != FIELD_STREAM ? ERROR_INVALID_DATATYPE : ERROR_SUCCESS;
    if (!error) {
        MIME_MSI_FIELD *stream = &record->Fields[field];
        SIZE_T remaining = stream->Stream->Size - stream->Position;
        if (!buffer) {
            *size = (DWORD)remaining;
        } else {
            SIZE_T count = *size < remaining ? *size : remaining;
            memcpy(buffer, stream->Stream->Data + stream->Position, count);
            stream->Position += count;
            *size = (DWORD)count;
        }
    }
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return error;
}

UINT WINAPI MsiRecordSetStreamW(MSIHANDLE handle, UINT field, LPCWSTR path)
{
    MIME_REMOTE(PROXY_RecordSetStreamW, UINT, MIME_ARG(handle), MIME_ARG(field), MIME_ARG(path));
    HANDLE file = INVALID_HANDLE_VALUE;
    MIME_MSI_BLOB *blob = nullptr;
    UINT error = ERROR_SUCCESS;
    if (path) {
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        LARGE_INTEGER size;
        if (file == INVALID_HANDLE_VALUE)
            return ERROR_OPEN_FAILED;
        if (!GetFileSizeEx(file, &size) || size.QuadPart > INT32_MAX) {
            CloseHandle(file);
            return ERROR_FUNCTION_FAILED;
        }
        blob = MimeMsiBlobCreate(nullptr, (SIZE_T)size.QuadPart);
        DWORD read;
        if (!blob || (size.QuadPart && (!ReadFile(file, blob->Data, (DWORD)size.QuadPart, &read, nullptr) || read != size.QuadPart)))
            error = blob ? ERROR_FUNCTION_FAILED : ERROR_NOT_ENOUGH_MEMORY;
        CloseHandle(file);
    }
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_RECORD *record = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_RECORD);
    if (!error && !record)
        error = ERROR_INVALID_HANDLE;
    else if (!error && field == 0)
        error = ERROR_INVALID_PARAMETER;
    else if (!error && field > record->Count)
        error = ERROR_INVALID_PARAMETER;
    if (!error) {
        if (blob)
            error = MimeMsiFieldStream(&record->Fields[field], blob);
        else
            MimeMsiFieldInteger(&record->Fields[field], MSI_NULL_INTEGER);
    }
    ReleaseSRWLockExclusive(&MimeMsiLock);
    MimeMsiBlobRelease(blob);
    return error;
}

UINT WINAPI MsiRecordSetStreamA(MSIHANDLE handle, UINT field, LPCSTR path)
{
    PWSTR wide = to_wide(path);
    UINT error = path && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiRecordSetStreamW(handle, field, wide);
    MimeMsiFree(wide);
    return error;
}

/* ------------------------------------------------------------------ session */

#define MSIRUNMODE_ADMIN 0
#define MSIRUNMODE_ADVERTISE 1
#define MSIRUNMODE_MAINTENANCE 2
#define MSIRUNMODE_ROLLBACKENABLED 3
#define MSIRUNMODE_LOGENABLED 4
#define MSIRUNMODE_OPERATIONS 5
#define MSIRUNMODE_REBOOTATEND 6
#define MSIRUNMODE_REBOOTNOW 7
#define MSIRUNMODE_CABINET 8
#define MSIRUNMODE_SOURCESHORTNAMES 9
#define MSIRUNMODE_TARGETSHORTNAMES 10
#define MSIRUNMODE_RESERVED11 11
#define MSIRUNMODE_WINDOWS9X 12
#define MSIRUNMODE_ZAWENABLED 13
#define MSIRUNMODE_RESERVED14 14
#define MSIRUNMODE_RESERVED15 15
#define MSIRUNMODE_SCHEDULED 16
#define MSIRUNMODE_ROLLBACK 17
#define MSIRUNMODE_COMMIT 18

BOOL WINAPI MsiGetMode(MSIHANDLE handle, UINT mode)
{
    MIME_REMOTE(PROXY_GetMode, BOOL, MIME_ARG(handle), MIME_ARG(mode));
    AcquireSRWLockShared(&MimeMsiLock);
    MIME_MSI_PACKAGE *package = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PACKAGE);
    BOOL result = FALSE;
    if (package) {
        switch (mode) {
        case MSIRUNMODE_ADMIN: result = package->Admin; break;
        case MSIRUNMODE_ADVERTISE: result = package->Advertise; break;
        case MSIRUNMODE_MAINTENANCE: result = package->Maintenance; break;
        case MSIRUNMODE_ROLLBACKENABLED: result = !package->NoRollback; break;
        case MSIRUNMODE_LOGENABLED: result = MimeMsiLogEnabled(); break;
        case MSIRUNMODE_OPERATIONS: result = package->TransactionActive; break;
        case MSIRUNMODE_REBOOTATEND: result = package->RebootAtEnd; break;
        case MSIRUNMODE_REBOOTNOW: result = package->RebootNow; break;
        case MSIRUNMODE_CABINET: {
            MIME_MSI_TABLE *media;
            result = !MimeMsiLoadTable(package->Database, L"Media", &media) && media->Rows;
            break;
        }
        case MSIRUNMODE_SCHEDULED: result = package->SessionKind >= 2; break;
        case MSIRUNMODE_ROLLBACK: result = package->SessionKind == 3; break;
        case MSIRUNMODE_COMMIT: result = package->SessionKind == 4; break;
        default: break;
        }
    }
    ReleaseSRWLockShared(&MimeMsiLock);
    return result;
}

UINT WINAPI MsiSetMode(MSIHANDLE handle, UINT mode, BOOL state)
{
    MIME_REMOTE(PROXY_SetMode, UINT, MIME_ARG(handle), MIME_ARG(mode), MIME_ARG(state));
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_PACKAGE *package = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PACKAGE);
    UINT error = package ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
    if (!error) {
        if (mode == MSIRUNMODE_REBOOTATEND)
            package->RebootAtEnd = !!state;
        else if (mode == MSIRUNMODE_REBOOTNOW)
            package->RebootNow = !!state;
        else
            error = ERROR_ACCESS_DENIED;
    }
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return error;
}

LANGID WINAPI MsiGetLanguage(MSIHANDLE handle)
{
    MIME_REMOTE(PROXY_GetLanguage, LANGID, MIME_ARG(handle));
    AcquireSRWLockShared(&MimeMsiLock);
    MIME_MSI_PACKAGE *package = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PACKAGE);
    LANGID language = 0;
    if (package) {
        PCWSTR text = MimeMsiGetProperty(package, L"ProductLanguage");
        while (*text >= L'0' && *text <= L'9')
            language = (LANGID)(language * 10 + (*text++ - L'0'));
    }
    ReleaseSRWLockShared(&MimeMsiLock);
    return language;
}

UINT WINAPI MsiGetComponentStateW(MSIHANDLE handle, LPCWSTR name, INSTALLSTATE *installed, INSTALLSTATE *action)
{
    MIME_REMOTE(PROXY_GetComponentStateW, UINT, MIME_ARG(handle), MIME_ARG(name), MIME_ARG(installed), MIME_ARG(action));
    if (!name || !installed || !action)
        return ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_PACKAGE *package = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_PACKAGE);
    UINT error = !package ? ERROR_INVALID_HANDLE :
                 package->SessionKind >= 2 || package->CostStage < 3 ? ERROR_FUNCTION_NOT_CALLED :
                 MimeMsiComponentState(package, name, installed, action);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return error;
}

UINT WINAPI MsiGetComponentStateA(MSIHANDLE handle, LPCSTR name, INSTALLSTATE *installed, INSTALLSTATE *action)
{
    PWSTR wide = to_wide(name);
    UINT error = name && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiGetComponentStateW(handle, wide, installed, action);
    MimeMsiFree(wide);
    return error;
}

/* ------------------------------------------------------------------ descriptors and qualified components */

#define PATH_CHARS 32768

/* the size is in bytes; without a buffer the caller only learns the size. */
static UINT path_to_ansi(UINT error, PCWSTR path, LPSTR out, LPDWORD size)
{
    if (error || !size)
        return error;
    if (!out) {
        int length = WideCharToMultiByte(CP_ACP, 0, path, -1, nullptr, 0, nullptr, nullptr);
        *size = length ? (DWORD)length - 1 : 0;
        return ERROR_SUCCESS;
    }
    return copy_ansi(path, out, size);
}

static void to_ansi(PCWSTR text, LPSTR out, int capacity)
{
    if (out)
        WideCharToMultiByte(CP_ACP, 0, text, -1, out, capacity, nullptr, nullptr);
}

UINT WINAPI MsiDecomposeDescriptorA(LPCSTR descriptor, LPSTR product, LPSTR feature, LPSTR component, LPDWORD used)
{
    PWSTR wide = to_wide(descriptor);
    if (descriptor && !wide)
        return ERROR_NOT_ENOUGH_MEMORY;
    WCHAR wide_product[39], wide_feature[MAX_FEATURE_CHARS + 1], wide_component[39];
    DWORD length;
    UINT error = MsiDecomposeDescriptorW(wide, wide_product, wide_feature, wide_component, &length);
    if (!error) {
        to_ansi(wide_product, product, 39);
        to_ansi(wide_feature, feature, MAX_FEATURE_CHARS + 1);
        to_ansi(wide_component, component, 39);
        if (used)
            *used = (DWORD)WideCharToMultiByte(CP_ACP, 0, wide, (int)length, nullptr, 0, nullptr, nullptr);
    }
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiConfigureFeatureA(LPCSTR product, LPCSTR feature, INSTALLSTATE state)
{
    PWSTR wide_product = to_wide(product), wide_feature = to_wide(feature);
    UINT error = (product && !wide_product) || (feature && !wide_feature)
                     ? ERROR_NOT_ENOUGH_MEMORY
                     : MsiConfigureFeatureW(wide_product, wide_feature, state);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_feature);
    return error;
}

UINT WINAPI MsiGetShortcutTargetA(LPCSTR shortcut, LPSTR product, LPSTR feature, LPSTR component)
{
    PWSTR wide = to_wide(shortcut);
    if (shortcut && !wide)
        return ERROR_NOT_ENOUGH_MEMORY;
    WCHAR wide_product[39], wide_feature[MAX_FEATURE_CHARS + 1], wide_component[39];
    UINT error = MsiGetShortcutTargetW(wide, product ? wide_product : nullptr, feature ? wide_feature : nullptr,
                                       component ? wide_component : nullptr);
    if (!error) {
        to_ansi(wide_product, product, 39);
        to_ansi(wide_feature, feature, MAX_FEATURE_CHARS + 1);
        to_ansi(wide_component, component, 39);
    }
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiProvideComponentA(LPCSTR product, LPCSTR feature, LPCSTR component, DWORD mode, LPSTR path,
                                 LPDWORD size)
{
    PWSTR wide_product = to_wide(product), wide_feature = to_wide(feature), wide_component = to_wide(component);
    PWSTR buffer = MimeMsiAllocate(PATH_CHARS * sizeof(WCHAR));
    DWORD length = PATH_CHARS;
    UINT error = !buffer || (product && !wide_product) || (feature && !wide_feature) || (component && !wide_component)
                     ? ERROR_NOT_ENOUGH_MEMORY
                     : MsiProvideComponentW(wide_product, wide_feature, wide_component, mode, buffer, &length);
    error = path_to_ansi(error, buffer, path, size);
    MimeMsiFree(buffer);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_feature);
    MimeMsiFree(wide_component);
    return error;
}

UINT WINAPI MsiProvideComponentFromDescriptorA(LPCSTR descriptor, LPSTR path, LPDWORD size, LPDWORD args)
{
    PWSTR wide = to_wide(descriptor);
    PWSTR buffer = MimeMsiAllocate(PATH_CHARS * sizeof(WCHAR));
    DWORD length = PATH_CHARS, offset = 0;
    UINT error = !buffer || (descriptor && !wide) ? ERROR_NOT_ENOUGH_MEMORY
                                                  : MsiProvideComponentFromDescriptorW(wide, buffer, &length, &offset);
    error = path_to_ansi(error, buffer, path, size);
    if (!error && args)
        *args = (DWORD)WideCharToMultiByte(CP_ACP, 0, wide, (int)offset, nullptr, 0, nullptr, nullptr);
    MimeMsiFree(buffer);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiProvideQualifiedComponentExA(LPCSTR category, LPCSTR qualifier, DWORD mode, LPCSTR product,
                                            DWORD unused1, DWORD unused2, LPSTR path, LPDWORD size)
{
    PWSTR wide_category = to_wide(category), wide_qualifier = to_wide(qualifier), wide_product = to_wide(product);
    PWSTR buffer = MimeMsiAllocate(PATH_CHARS * sizeof(WCHAR));
    DWORD length = PATH_CHARS;
    UINT error = !buffer || (category && !wide_category) || (qualifier && !wide_qualifier) || (product && !wide_product)
                     ? ERROR_NOT_ENOUGH_MEMORY
                     : MsiProvideQualifiedComponentExW(wide_category, wide_qualifier, mode, wide_product, unused1,
                                                       unused2, buffer, &length);
    error = path_to_ansi(error, buffer, path, size);
    MimeMsiFree(buffer);
    MimeMsiFree(wide_category);
    MimeMsiFree(wide_qualifier);
    MimeMsiFree(wide_product);
    return error;
}

UINT WINAPI MsiProvideQualifiedComponentA(LPCSTR category, LPCSTR qualifier, DWORD mode, LPSTR path, LPDWORD size)
{
    return MsiProvideQualifiedComponentExA(category, qualifier, mode, nullptr, 0, 0, path, size);
}

UINT WINAPI MsiEnumComponentQualifiersA(LPCSTR category, DWORD index, LPSTR qualifier, LPDWORD qualifier_size,
                                        LPSTR data, LPDWORD data_size)
{
    if (!qualifier || !qualifier_size || (data && !data_size))
        return ERROR_INVALID_PARAMETER;
    PWSTR wide = to_wide(category);
    PWSTR name = MimeMsiAllocate(PATH_CHARS * sizeof(WCHAR)), text = MimeMsiAllocate(PATH_CHARS * sizeof(WCHAR));
    DWORD name_length = PATH_CHARS, text_length = PATH_CHARS;
    UINT error = !name || !text || (category && !wide)
                     ? ERROR_NOT_ENOUGH_MEMORY
                     : MsiEnumComponentQualifiersW(wide, index, name, &name_length, text, &text_length);
    if (!error) {
        error = copy_ansi(name, qualifier, qualifier_size);
        UINT data_error = path_to_ansi(ERROR_SUCCESS, text, data, data_size);
        if (!error)
            error = data_error;
    }
    MimeMsiFree(name);
    MimeMsiFree(text);
    MimeMsiFree(wide);
    return error;
}

INSTALLSTATE WINAPI MsiGetComponentPathA(LPCSTR product, LPCSTR component, LPSTR out, LPDWORD size)
{
    if (out && !size)
        return INSTALLSTATE_INVALIDARG;
    PWSTR wide_product = to_wide(product), wide_component = to_wide(component);
    WCHAR buffer[1024];
    DWORD length = RTL_NUMBER_OF(buffer);
    INSTALLSTATE state = (product && !wide_product) || (component && !wide_component)
                             ? INSTALLSTATE_INVALIDARG
                             : MsiGetComponentPathW(wide_product, wide_component, buffer, &length);
    if ((state == INSTALLSTATE_LOCAL || state == INSTALLSTATE_SOURCE || state == INSTALLSTATE_ABSENT) && size &&
        path_to_ansi(ERROR_SUCCESS, buffer, out, size) == ERROR_MORE_DATA)
        state = INSTALLSTATE_MOREDATA;
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_component);
    return state;
}

UINT WINAPI MsiGetProductCodeA(LPCSTR component, LPSTR product)
{
    if (!product || !component)
        return ERROR_INVALID_PARAMETER;
    PWSTR wide = to_wide(component);
    WCHAR code[39];
    UINT error = wide ? MsiGetProductCodeW(wide, code) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error)
        WideCharToMultiByte(CP_ACP, 0, code, -1, product, 39, nullptr, nullptr);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiGetSummaryInformationA(MSIHANDLE database, LPCSTR path, UINT updates, MSIHANDLE *summary)
{
    PWSTR wide = to_wide(path);
    UINT error = path && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiGetSummaryInformationW(database, wide, updates, summary);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSummaryInfoGetPropertyA(MSIHANDLE summary, UINT id, PUINT type, int *number, FILETIME *time, LPSTR text,
                                       LPDWORD size)
{
    if (text && !size)
        return ERROR_INVALID_PARAMETER;
    DWORD needed = 0;
    WCHAR probe[1];
    UINT error = MsiSummaryInfoGetPropertyW(summary, id, type, number, time, text ? probe : nullptr, text ? &needed : nullptr);
    if (error != ERROR_SUCCESS && error != ERROR_MORE_DATA)
        return error;
    if (!text)
        return ERROR_SUCCESS;
    PWSTR wide = MimeMsiAllocate(((SIZE_T)needed + 1) * sizeof(WCHAR));
    DWORD capacity = needed + 1;
    error = wide ? MsiSummaryInfoGetPropertyW(summary, id, type, number, time, wide, &capacity) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error)
        error = copy_ansi(wide, text, size);
    MimeMsiFree(wide);
    return error;
}

/* the summary of a package of this installer is read: it is not opened for changes, and a call that changes it fails. */
UINT WINAPI MsiSummaryInfoSetPropertyW(MSIHANDLE summary, UINT id, UINT type, int number, FILETIME *time, LPCWSTR text)
{
    MIME_REMOTE(PROXY_SummaryInfoSetPropertyW, UINT, MIME_ARG(summary), MIME_ARG(id), MIME_ARG(type), MIME_ARG(number), MIME_ARG(time), MIME_ARG(text));
    AcquireSRWLockShared(&MimeMsiLock);
    BOOL valid = MimeMsiGetHandle(summary, MIME_MSI_KIND_SUMMARY) != nullptr;
    ReleaseSRWLockShared(&MimeMsiLock);
    if (!valid)
        return ERROR_INVALID_HANDLE;
    return !id || id == 17 || id >= 20 ? ERROR_UNKNOWN_PROPERTY : ERROR_FUNCTION_FAILED;
}

UINT WINAPI MsiSummaryInfoSetPropertyA(MSIHANDLE summary, UINT id, UINT type, int number, FILETIME *time, LPCSTR text)
{
    PWSTR wide = to_wide(text);
    UINT error = text && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiSummaryInfoSetPropertyW(summary, id, type, number, time, wide);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSummaryInfoPersist(MSIHANDLE summary)
{
    MIME_REMOTE(PROXY_SummaryInfoPersist, UINT, MIME_ARG(summary));
    AcquireSRWLockShared(&MimeMsiLock);
    BOOL valid = MimeMsiGetHandle(summary, MIME_MSI_KIND_SUMMARY) != nullptr;
    ReleaseSRWLockShared(&MimeMsiLock);
    return valid ? ERROR_FUNCTION_FAILED : ERROR_INVALID_HANDLE;
}

UINT WINAPI MsiDatabaseCommit(MSIHANDLE handle)
{
    MIME_REMOTE(PROXY_DatabaseCommit, UINT, MIME_ARG(handle));
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_DATABASE *database = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_DATABASE);
    UINT error = database ? MimeMsiCommitDatabase(database) : ERROR_INVALID_HANDLE;
    ReleaseSRWLockExclusive(&MimeMsiLock);
    return error;
}

UINT WINAPI MsiDatabaseApplyTransformA(MSIHANDLE database, LPCSTR file, int flags)
{
    PWSTR wide = to_wide(file);
    UINT error = file && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseApplyTransformW(database, wide, flags);
    MimeMsiFree(wide);
    return error;
}

static BOOL databases_valid(MSIHANDLE database, MSIHANDLE reference)
{
    AcquireSRWLockShared(&MimeMsiLock);
    BOOL valid = MimeMsiGetHandle(database, MIME_MSI_KIND_DATABASE) && (!reference || MimeMsiGetHandle(reference, MIME_MSI_KIND_DATABASE));
    ReleaseSRWLockShared(&MimeMsiLock);
    return valid;
}

/* a transform is the difference of two databases, which the installer does not compute. */
UINT WINAPI MsiDatabaseGenerateTransformW(MSIHANDLE database, MSIHANDLE reference, LPCWSTR file, int reserved1,
                                          int reserved2)
{
    if (!reference || !databases_valid(database, reference))
        return ERROR_INVALID_HANDLE;
    if (reserved1 || reserved2)
        return ERROR_INVALID_PARAMETER;
    return AutoApiDatabaseGenerateTransform(database, reference, file);
}

UINT WINAPI MsiDatabaseGenerateTransformA(MSIHANDLE database, MSIHANDLE reference, LPCSTR file, int reserved1,
                                          int reserved2)
{
    PWSTR wide = to_wide(file);
    UINT error = file && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseGenerateTransformW(database, reference, wide, reserved1, reserved2);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiCreateTransformSummaryInfoW(MSIHANDLE database, MSIHANDLE reference, LPCWSTR file, int errors,
                                           int validation)
{
    if (!databases_valid(database, reference))
        return ERROR_INVALID_HANDLE;
    return AutoApiCreateTransformSummaryInfo(database, reference, file, errors, validation);
}

UINT WINAPI MsiCreateTransformSummaryInfoA(MSIHANDLE database, MSIHANDLE reference, LPCSTR file, int errors,
                                           int validation)
{
    PWSTR wide = to_wide(file);
    UINT error = file && !wide ? ERROR_NOT_ENOUGH_MEMORY
                               : MsiCreateTransformSummaryInfoW(database, reference, wide, errors, validation);
    MimeMsiFree(wide);
    return error;
}

/*
 * what is installed is found, and what is not there is not restored: the files would come from the source of the
 * product, which the installer does not resolve.
 */
UINT WINAPI MsiInstallMissingComponentW(LPCWSTR product, LPCWSTR component, INSTALLSTATE state)
{
    if (!product || !component || wcslen(product) != 38 || wcslen(component) != 38)
        return ERROR_INVALID_PARAMETER;
    if (state != INSTALLSTATE_LOCAL && state != INSTALLSTATE_SOURCE && state != INSTALLSTATE_DEFAULT)
        return ERROR_INVALID_PARAMETER;
    if (MsiQueryProductStateW(product) == INSTALLSTATE_UNKNOWN)
        return ERROR_UNKNOWN_PRODUCT;
    WCHAR path[1024];
    DWORD length = RTL_NUMBER_OF(path);
    switch (MsiGetComponentPathW(product, component, path, &length)) {
    case INSTALLSTATE_LOCAL:
    case INSTALLSTATE_SOURCE:
        return ERROR_SUCCESS;
    case INSTALLSTATE_UNKNOWN:
        return ERROR_UNKNOWN_COMPONENT;
    case INSTALLSTATE_INVALIDARG:
        return ERROR_INVALID_PARAMETER;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

UINT WINAPI MsiInstallMissingComponentA(LPCSTR product, LPCSTR component, INSTALLSTATE state)
{
    PWSTR wide_product = to_wide(product), wide_component = to_wide(component);
    UINT error = (product && !wide_product) || (component && !wide_component)
                     ? ERROR_NOT_ENOUGH_MEMORY
                     : MsiInstallMissingComponentW(wide_product, wide_component, state);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_component);
    return error;
}

/* ------------------------------------------------------------------ features, components and views */

UINT WINAPI MsiGetFeatureStateA(MSIHANDLE handle, LPCSTR feature, INSTALLSTATE *installed, INSTALLSTATE *action)
{
    PWSTR wide = to_wide(feature);
    UINT error = feature && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiGetFeatureStateW(handle, wide, installed, action);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSetFeatureStateA(MSIHANDLE handle, LPCSTR feature, INSTALLSTATE state)
{
    PWSTR wide = to_wide(feature);
    UINT error = feature && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiSetFeatureStateW(handle, wide, state);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiGetFeatureCostA(MSIHANDLE handle, LPCSTR feature, MSICOSTTREE tree, INSTALLSTATE state, LPINT cost)
{
    PWSTR wide = to_wide(feature);
    UINT error = feature && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiGetFeatureCostW(handle, wide, tree, state, cost);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSetComponentStateA(MSIHANDLE handle, LPCSTR component, INSTALLSTATE state)
{
    PWSTR wide = to_wide(component);
    UINT error = component && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiSetComponentStateW(handle, wide, state);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiSetFeatureAttributesA(MSIHANDLE handle, LPCSTR feature, DWORD attributes)
{
    PWSTR wide = to_wide(feature);
    UINT error = feature && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiSetFeatureAttributesW(handle, wide, attributes);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiGetFeatureValidStatesA(MSIHANDLE handle, LPCSTR feature, LPDWORD states)
{
    PWSTR wide = to_wide(feature);
    UINT error = feature && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiGetFeatureValidStatesW(handle, wide, states);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiEnumComponentCostsA(MSIHANDLE handle, LPCSTR component, DWORD index, INSTALLSTATE state, LPSTR drive,
                                   LPDWORD drive_size, LPINT cost, LPINT temporary)
{
    if (!drive || !drive_size)
        return ERROR_INVALID_PARAMETER;
    PWSTR wide = to_wide(component);
    WCHAR text[16];
    DWORD length = RTL_NUMBER_OF(text);
    UINT error = component && !wide ? ERROR_NOT_ENOUGH_MEMORY :
                 MsiEnumComponentCostsW(handle, wide, index, state, text, &length, cost, temporary);
    if (!error)
        error = copy_ansi(text, drive, drive_size);
    MimeMsiFree(wide);
    return error;
}

MSICONDITION WINAPI MsiDatabaseIsTablePersistentA(MSIHANDLE database, LPCSTR table)
{
    PWSTR wide = to_wide(table);
    MSICONDITION result = table && !wide ? MSICONDITION_ERROR : MsiDatabaseIsTablePersistentW(database, wide);
    MimeMsiFree(wide);
    return result;
}

UINT WINAPI MsiDatabaseGetPrimaryKeysA(MSIHANDLE database, LPCSTR table, MSIHANDLE *record)
{
    PWSTR wide = to_wide(table);
    UINT error = table && !wide ? ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseGetPrimaryKeysW(database, wide, record);
    MimeMsiFree(wide);
    return error;
}

UINT WINAPI MsiViewGetErrorA(MSIHANDLE view, LPSTR column, LPDWORD size)
{
    WCHAR text[1] = {};
    DWORD length = size && column ? 1 : 0;
    UINT result = MsiViewGetErrorW(view, size && column ? text : nullptr, size ? &length : nullptr);
    if (size) {
        if (column && *size)
            column[0] = 0;
        *size = length;
    }
    return result;
}

UINT WINAPI MsiAdvertiseProductExA(LPCSTR package, LPCSTR script, LPCSTR transforms, LANGID language, DWORD platform, DWORD options)
{
    PWSTR wide_package = to_wide(package), wide_transforms = to_wide(transforms);
    /* a script argument below the addresses says who the product is advertised to. */
    PWSTR wide_script = (UINT_PTR)script > 1 ? to_wide(script) : nullptr;
    UINT error = (package && !wide_package) || (transforms && !wide_transforms) || ((UINT_PTR)script > 1 && !wide_script) ?
                 ERROR_NOT_ENOUGH_MEMORY :
                 MsiAdvertiseProductExW(wide_package, (UINT_PTR)script > 1 ? wide_script : (LPCWSTR)script, wide_transforms,
                                        language, platform, options);
    MimeMsiFree(wide_package);
    MimeMsiFree(wide_script);
    MimeMsiFree(wide_transforms);
    return error;
}

UINT WINAPI MsiAdvertiseProductA(LPCSTR package, LPCSTR script, LPCSTR transforms, LANGID language)
{
    return MsiAdvertiseProductExA(package, script, transforms, language, 0, 0);
}

UINT WINAPI MsiApplyPatchA(LPCSTR patch, LPCSTR package, INSTALLTYPE type, LPCSTR command)
{
    PWSTR wide_patch = to_wide(patch), wide_package = to_wide(package), wide_command = to_wide(command);
    UINT error = (patch && !wide_patch) || (package && !wide_package) || (command && !wide_command) ?
                 ERROR_NOT_ENOUGH_MEMORY : MsiApplyPatchW(wide_patch, wide_package, type, wide_command);
    MimeMsiFree(wide_patch);
    MimeMsiFree(wide_package);
    MimeMsiFree(wide_command);
    return error;
}

UINT WINAPI MsiApplyMultiplePatchesA(LPCSTR patches, LPCSTR product, LPCSTR command)
{
    PWSTR wide_patches = to_wide(patches), wide_product = to_wide(product), wide_command = to_wide(command);
    UINT error = (patches && !wide_patches) || (product && !wide_product) || (command && !wide_command) ?
                 ERROR_NOT_ENOUGH_MEMORY : MsiApplyMultiplePatchesW(wide_patches, wide_product, wide_command);
    MimeMsiFree(wide_patches);
    MimeMsiFree(wide_product);
    MimeMsiFree(wide_command);
    return error;
}

static UINT copy_guid_ansi(PCWSTR wide, LPSTR out)
{
  if (!out) {
    return ERROR_SUCCESS;
  }

  WideCharToMultiByte(CP_ACP, 0, wide, 39, out, 39, nullptr, nullptr);
  return ERROR_SUCCESS;
}

static UINT copy_opt_ansi(PCWSTR text, LPSTR out, LPDWORD size)
{
  if (!out && !size) {
    return ERROR_SUCCESS;
  }

  if (out && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!out) {
    int len = WideCharToMultiByte(
      CP_ACP,
      0,
      text,
      -1,
      nullptr,
      0,
      nullptr,
      nullptr
    );
    *size = len > 0 ? (DWORD)(len - 1) : 0;
    return ERROR_SUCCESS;
  }

  return copy_ansi(text, out, size);
}

UINT WINAPI MsiEnableLogA(DWORD mode, LPCSTR path, DWORD attributes)
{
  PWSTR wide = to_wide(path);
  UINT error = path && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiEnableLogW(mode, wide, attributes);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiEnumClientsA(LPCSTR component, DWORD index, LPSTR product)
{
  if (!product) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wide = to_wide(component);
  WCHAR out[39] = {};
  UINT error = component && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiEnumClientsW(wide, index, out);
  if (!error) {
    copy_guid_ansi(out, product);
  }

  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiEnumComponentsA(DWORD index, LPSTR component)
{
  if (!component) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR out[39] = {};
  UINT error = MsiEnumComponentsW(index, out);
  if (!error) {
    copy_guid_ansi(out, component);
  }

  return error;
}

UINT WINAPI MsiEnumFeaturesA(
  LPCSTR product,
  DWORD index,
  LPSTR feature,
  LPSTR parent
)
{
  if (!feature) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wide = to_wide(product);
  WCHAR wfeat[MAX_FEATURE_CHARS + 1] = {};
  WCHAR wpar[MAX_FEATURE_CHARS + 1] = {};
  UINT error = product && !wide ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiEnumFeaturesW(wide, index, wfeat, parent ? wpar : nullptr);

  if (!error) {
    WideCharToMultiByte(
      CP_ACP,
      0,
      wfeat,
      -1,
      feature,
      MAX_FEATURE_CHARS + 1,
      nullptr,
      nullptr
    );
    if (parent) {
      WideCharToMultiByte(
        CP_ACP,
        0,
        wpar,
        -1,
        parent,
        MAX_FEATURE_CHARS + 1,
        nullptr,
        nullptr
      );
    }
  }

  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiGetFeatureInfoA(
  MSIHANDLE product,
  LPCSTR feature,
  LPDWORD attributes,
  LPSTR title,
  LPDWORD title_size,
  LPSTR help,
  LPDWORD help_size
)
{
  if ((title && !title_size) || (help && !help_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wide = to_wide(feature);
  if (feature && !wide) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD wt_need = 0, wh_need = 0;
  WCHAR probe1[1] = {}, probe2[1] = {};
  UINT error = MsiGetFeatureInfoW(
    product,
    wide,
    attributes,
    title || title_size ? probe1 : nullptr,
    title || title_size ? &wt_need : nullptr,
    help || help_size ? probe2 : nullptr,
    help || help_size ? &wh_need : nullptr
  );

  if (!error || error == ERROR_MORE_DATA) {
    PWSTR wt = title || title_size ?
      MimeMsiAllocate(((SIZE_T)wt_need + 1) * sizeof(WCHAR)) : nullptr;
    PWSTR wh = help || help_size ?
      MimeMsiAllocate(((SIZE_T)wh_need + 1) * sizeof(WCHAR)) : nullptr;

    if (((title || title_size) && !wt) || ((help || help_size) && !wh)) {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
    else {
      DWORD wt_cap = wt_need + 1;
      DWORD wh_cap = wh_need + 1;
      error = MsiGetFeatureInfoW(
        product,
        wide,
        attributes,
        wt,
        wt ? &wt_cap : nullptr,
        wh,
        wh ? &wh_cap : nullptr
      );
      if (!error) {
        UINT e1 = wt ? copy_opt_ansi(wt, title, title_size) : ERROR_SUCCESS;
        UINT e2 = wh ? copy_opt_ansi(wh, help, help_size) : ERROR_SUCCESS;
        error = e1 ? e1 : e2;
      }
    }

    MimeMsiFree(wt);
    MimeMsiFree(wh);
  }

  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiGetProductPropertyA(
  MSIHANDLE product,
  LPCSTR property,
  LPSTR value,
  LPDWORD size
)
{
  if (!property || (value && !size)) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wide = to_wide(property);
  if (!wide) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiGetProductPropertyW(product, wide, probe, &need);
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiGetProductPropertyW(product, wide, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, value, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiOpenProductA(LPCSTR product, MSIHANDLE *out)
{
  PWSTR wide = to_wide(product);
  UINT error = product && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiOpenProductW(wide, out);
  MimeMsiFree(wide);
  return error;
}

INSTALLSTATE WINAPI MsiQueryFeatureStateA(LPCSTR product, LPCSTR feature)
{
  PWSTR wp = to_wide(product), wf = to_wide(feature);
  INSTALLSTATE state = (product && !wp) || (feature && !wf) ?
    INSTALLSTATE_INVALIDARG : MsiQueryFeatureStateW(wp, wf);
  MimeMsiFree(wp);
  MimeMsiFree(wf);
  return state;
}

UINT WINAPI MsiGetPatchInfoA(
  LPCSTR patch,
  LPCSTR attribute,
  LPSTR value,
  LPDWORD size
)
{
  if (value && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(patch), wa = to_wide(attribute);
  if ((patch && !wp) || (attribute && !wa)) {
    MimeMsiFree(wp);
    MimeMsiFree(wa);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiGetPatchInfoW(wp, wa, probe, &need);
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ? MsiGetPatchInfoW(wp, wa, buf, &cap) : ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, value, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wa);
  return error;
}

UINT WINAPI MsiEnumPatchesA(
  LPCSTR product,
  DWORD index,
  LPSTR patch,
  LPSTR transforms,
  LPDWORD size
)
{
  if (!patch || !transforms || !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product);
  if (product && !wp) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wpatch[39] = {};
  DWORD cap = 256;
  PWSTR wtrans = nullptr;
  UINT error = ERROR_SUCCESS;

  for (;;) {
    wtrans = MimeMsiAllocate((SIZE_T)cap * sizeof(WCHAR));
    if (!wtrans) {
      error = ERROR_NOT_ENOUGH_MEMORY;
      break;
    }

    DWORD len = cap;
    error = MsiEnumPatchesW(wp, index, wpatch, wtrans, &len);
    if (error != ERROR_MORE_DATA) {
      break;
    }

    MimeMsiFree(wtrans);
    wtrans = nullptr;
    cap = len + 1;
  }

  if (!error) {
    error = copy_ansi(wtrans, transforms, size);
    if (!error) {
      copy_guid_ansi(wpatch, patch);
    }
  }

  MimeMsiFree(wtrans);
  MimeMsiFree(wp);
  return error;
}

UINT WINAPI MsiGetFileVersionA(
  LPCSTR path,
  LPSTR version,
  LPDWORD version_size,
  LPSTR language,
  LPDWORD language_size
)
{
  if (!path || (version && !version_size) || (language && !language_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(path);
  if (!wp) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wver[64] = {}, wlang[32] = {};
  DWORD vlen = RTL_NUMBER_OF(wver), llen = RTL_NUMBER_OF(wlang);
  UINT error = MsiGetFileVersionW(wp, wver, &vlen, wlang, &llen);
  if (!error) {
    UINT e1 = copy_opt_ansi(wver, version, version_size);
    UINT e2 = copy_opt_ansi(wlang, language, language_size);
    error = e1 ? e1 : e2;
  }

  MimeMsiFree(wp);
  return error;
}

UINT WINAPI MsiIsProductElevatedA(LPCSTR product, BOOL *elevated)
{
  PWSTR wide = to_wide(product);
  UINT error = product && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiIsProductElevatedW(wide, elevated);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiGetFileHashA(
  LPCSTR path,
  DWORD options,
  MSIFILEHASHINFO *hash
)
{
  PWSTR wide = to_wide(path);
  UINT error = path && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiGetFileHashW(wide, options, hash);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiExtractPatchXMLDataA(
  LPCSTR patch,
  DWORD reserved,
  LPSTR xml,
  LPDWORD size
)
{
  if (xml && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(patch);
  if (patch && !wp) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiExtractPatchXMLDataW(wp, reserved, probe, &need);
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiExtractPatchXMLDataW(wp, reserved, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, xml, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wp);
  return error;
}

UINT WINAPI MsiGetPatchInfoExA(
  LPCSTR patch,
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  LPCSTR property,
  LPSTR value,
  LPDWORD size
)
{
  if (value && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wpa = to_wide(patch), wpr = to_wide(product);
  PWSTR wsid = to_wide(sid), wprop = to_wide(property);
  if ((patch && !wpa) || (product && !wpr) || (sid && !wsid) ||
      (property && !wprop)) {
    MimeMsiFree(wpa);
    MimeMsiFree(wpr);
    MimeMsiFree(wsid);
    MimeMsiFree(wprop);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiGetPatchInfoExW(wpa, wpr, wsid, context, wprop, probe, &need);
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiGetPatchInfoExW(wpa, wpr, wsid, context, wprop, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, value, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wpa);
  MimeMsiFree(wpr);
  MimeMsiFree(wsid);
  MimeMsiFree(wprop);
  return error;
}

UINT WINAPI MsiEnumProductsExA(
  LPCSTR product,
  LPCSTR sid,
  DWORD contexts,
  DWORD index,
  CHAR installed[39],
  MSIINSTALLCONTEXT *context,
  LPSTR user_sid,
  LPDWORD sid_size
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  if ((product && !wp) || (sid && !wsid)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wcode[39] = {}, wout_sid[256] = {};
  DWORD slen = RTL_NUMBER_OF(wout_sid);
  UINT error = MsiEnumProductsExW(
    wp,
    wsid,
    contexts,
    index,
    wcode,
    context,
    wout_sid,
    &slen
  );
  if (!error) {
    if (installed) {
      copy_guid_ansi(wcode, installed);
    }

    error = copy_opt_ansi(wout_sid, user_sid, sid_size);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiGetProductInfoExA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  LPCSTR property,
  LPSTR value,
  LPDWORD size
)
{
  if (value && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product), wsid = to_wide(sid), wprop = to_wide(property);
  if ((product && !wp) || (sid && !wsid) || (property && !wprop)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    MimeMsiFree(wprop);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiGetProductInfoExW(wp, wsid, context, wprop, probe, &need);
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiGetProductInfoExW(wp, wsid, context, wprop, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, value, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wprop);
  return error;
}

UINT WINAPI MsiQueryComponentStateA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  LPCSTR component,
  INSTALLSTATE *state
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid), wc = to_wide(component);
  UINT error = (product && !wp) || (sid && !wsid) || (component && !wc) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiQueryComponentStateW(wp, wsid, context, wc, state);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wc);
  return error;
}

UINT WINAPI MsiQueryFeatureStateExA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  LPCSTR feature,
  INSTALLSTATE *state
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid), wf = to_wide(feature);
  UINT error = (product && !wp) || (sid && !wsid) || (feature && !wf) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiQueryFeatureStateExW(wp, wsid, context, wf, state);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wf);
  return error;
}

static UINT convert_patch_seq_to_wide(
  DWORD count,
  const MSIPATCHSEQUENCEINFOA *ansi,
  MSIPATCHSEQUENCEINFOW **out
)
{
  *out = nullptr;
  MSIPATCHSEQUENCEINFOW *wide = MimeMsiAllocate((SIZE_T)count * sizeof(*wide));
  if (!wide) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  for (DWORD i = 0; i < count; i++) {
    wide[i].szPatchData = to_wide(ansi[i].szPatchData);
    wide[i].ePatchDataType = ansi[i].ePatchDataType;
    wide[i].dwOrder = ansi[i].dwOrder;
    wide[i].uStatus = ansi[i].uStatus;

    if (ansi[i].szPatchData && !wide[i].szPatchData) {
      for (DWORD j = 0; j < i; j++) {
        MimeMsiFree((void *)wide[j].szPatchData);
      }

      MimeMsiFree(wide);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
  }

  *out = wide;
  return ERROR_SUCCESS;
}

static void free_patch_seq_wide(
  DWORD count,
  MSIPATCHSEQUENCEINFOW *wide,
  MSIPATCHSEQUENCEINFOA *ansi,
  BOOL copy_back
)
{
  if (!wide) {
    return;
  }

  for (DWORD i = 0; i < count; i++) {
    if (copy_back) {
      ansi[i].dwOrder = wide[i].dwOrder;
      ansi[i].uStatus = wide[i].uStatus;
    }

    MimeMsiFree((void *)wide[i].szPatchData);
  }

  MimeMsiFree(wide);
}

UINT WINAPI MsiDeterminePatchSequenceA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD count,
  MSIPATCHSEQUENCEINFOA *patches
)
{
  if (!product || !count || !patches) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  MSIPATCHSEQUENCEINFOW *wpatches = nullptr;
  UINT error = (product && !wp) || (sid && !wsid) ?
    ERROR_NOT_ENOUGH_MEMORY :
    convert_patch_seq_to_wide(count, patches, &wpatches);

  if (!error) {
    error = MsiDeterminePatchSequenceW(wp, wsid, context, count, wpatches);
  }

  free_patch_seq_wide(count, wpatches, patches, !error);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiSourceListAddSourceA(
  LPCSTR product,
  LPCSTR user,
  DWORD reserved,
  LPCSTR source
)
{
  PWSTR wp = to_wide(product), wu = to_wide(user), ws = to_wide(source);
  UINT error = (product && !wp) || (user && !wu) || (source && !ws) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiSourceListAddSourceW(wp, wu, reserved, ws);
  MimeMsiFree(wp);
  MimeMsiFree(wu);
  MimeMsiFree(ws);
  return error;
}

UINT WINAPI MsiSourceListEnumSourcesA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD index,
  LPSTR out,
  LPDWORD size
)
{
  if (out && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  if ((product && !wp) || (sid && !wsid)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiSourceListEnumSourcesW(
    wp,
    wsid,
    context,
    options,
    index,
    probe,
    &need
  );
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiSourceListEnumSourcesW(wp, wsid, context, options, index, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, out, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiSourceListGetInfoA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  LPCSTR property,
  LPSTR out,
  LPDWORD size
)
{
  if (out && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product), wsid = to_wide(sid), wprop = to_wide(property);
  if ((product && !wp) || (sid && !wsid) || (property && !wprop)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    MimeMsiFree(wprop);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiSourceListGetInfoW(
    wp,
    wsid,
    context,
    options,
    wprop,
    probe,
    &need
  );
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiSourceListGetInfoW(wp, wsid, context, options, wprop, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, out, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wprop);
  return error;
}

UINT WINAPI MsiSourceListSetInfoA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  LPCSTR property,
  LPCSTR value
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  PWSTR wprop = to_wide(property), wval = to_wide(value);
  UINT error = (product && !wp) || (sid && !wsid) || (property && !wprop) ||
    (value && !wval) ? ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListSetInfoW(wp, wsid, context, options, wprop, wval);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wprop);
  MimeMsiFree(wval);
  return error;
}

UINT WINAPI MsiEnumPatchesExA(
  LPCSTR product,
  LPCSTR sid,
  DWORD contexts,
  DWORD filter,
  DWORD index,
  CHAR patch[39],
  CHAR target[39],
  MSIINSTALLCONTEXT *context,
  LPSTR user_sid,
  LPDWORD sid_size
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  if ((product && !wp) || (sid && !wsid)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wpatch[39] = {}, wtarget[39] = {}, wout_sid[256] = {};
  DWORD slen = RTL_NUMBER_OF(wout_sid);
  UINT error = MsiEnumPatchesExW(
    wp,
    wsid,
    contexts,
    filter,
    index,
    wpatch,
    wtarget,
    context,
    wout_sid,
    &slen
  );
  if (!error) {
    if (patch) {
      copy_guid_ansi(wpatch, patch);
    }

    if (target) {
      copy_guid_ansi(wtarget, target);
    }

    error = copy_opt_ansi(wout_sid, user_sid, sid_size);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiEnumComponentsExA(
  LPCSTR sid,
  DWORD contexts,
  DWORD index,
  CHAR component[39],
  MSIINSTALLCONTEXT *context,
  LPSTR out_sid,
  LPDWORD sid_size
)
{
  PWSTR wsid = to_wide(sid);
  if (sid && !wsid) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wcomp[39] = {}, wout_sid[256] = {};
  DWORD slen = RTL_NUMBER_OF(wout_sid);
  UINT error = MsiEnumComponentsExW(
    wsid,
    contexts,
    index,
    wcomp,
    context,
    wout_sid,
    &slen
  );
  if (!error) {
    if (component) {
      copy_guid_ansi(wcomp, component);
    }

    error = copy_opt_ansi(wout_sid, out_sid, sid_size);
  }

  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiEnumClientsExA(
  LPCSTR component,
  LPCSTR sid,
  DWORD contexts,
  DWORD index,
  CHAR product[39],
  MSIINSTALLCONTEXT *context,
  LPSTR out_sid,
  LPDWORD sid_size
)
{
  PWSTR wc = to_wide(component), wsid = to_wide(sid);
  if ((component && !wc) || (sid && !wsid)) {
    MimeMsiFree(wc);
    MimeMsiFree(wsid);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wprod[39] = {}, wout_sid[256] = {};
  DWORD slen = RTL_NUMBER_OF(wout_sid);
  UINT error = MsiEnumClientsExW(
    wc,
    wsid,
    contexts,
    index,
    wprod,
    context,
    wout_sid,
    &slen
  );
  if (!error) {
    if (product) {
      copy_guid_ansi(wprod, product);
    }

    error = copy_opt_ansi(wout_sid, out_sid, sid_size);
  }

  MimeMsiFree(wc);
  MimeMsiFree(wsid);
  return error;
}

INSTALLSTATE WINAPI MsiGetComponentPathExA(
  LPCSTR product,
  LPCSTR component,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  LPSTR path,
  LPDWORD size
)
{
  if (path && !size) {
    return INSTALLSTATE_INVALIDARG;
  }

  PWSTR wp = to_wide(product), wc = to_wide(component), wsid = to_wide(sid);
  if ((product && !wp) || (component && !wc) || (sid && !wsid)) {
    MimeMsiFree(wp);
    MimeMsiFree(wc);
    MimeMsiFree(wsid);
    return INSTALLSTATE_INVALIDARG;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  INSTALLSTATE state = MsiGetComponentPathExW(
    wp,
    wc,
    wsid,
    context,
    probe,
    &need
  );

  if (state == INSTALLSTATE_LOCAL || state == INSTALLSTATE_SOURCE ||
      state == INSTALLSTATE_MOREDATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    if (!buf) {
      state = INSTALLSTATE_INVALIDARG;
    }
    else {
      state = MsiGetComponentPathExW(wp, wc, wsid, context, buf, &cap);
      if (state == INSTALLSTATE_LOCAL || state == INSTALLSTATE_SOURCE) {
        UINT err = copy_opt_ansi(buf, path, size);
        if (err == ERROR_MORE_DATA) {
          state = INSTALLSTATE_MOREDATA;
        }
        else if (err) {
          state = INSTALLSTATE_INVALIDARG;
        }
      }

      MimeMsiFree(buf);
    }
  }

  MimeMsiFree(wp);
  MimeMsiFree(wc);
  MimeMsiFree(wsid);
  return state;
}

UINT WINAPI MsiCollectUserInfoA(LPCSTR product)
{
  PWSTR wide = to_wide(product);
  UINT error = product && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiCollectUserInfoW(wide);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiConfigureFeatureFromDescriptorA(
  LPCSTR descriptor,
  INSTALLSTATE state
)
{
  PWSTR wide = to_wide(descriptor);
  UINT error = descriptor && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiConfigureFeatureFromDescriptorW(wide, state);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiDatabaseExportA(
  MSIHANDLE database,
  LPCSTR table,
  LPCSTR folder,
  LPCSTR file
)
{
  PWSTR wt = to_wide(table), wf = to_wide(folder), wfile = to_wide(file);
  UINT error = (table && !wt) || (folder && !wf) || (file && !wfile) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseExportW(database, wt, wf, wfile);
  MimeMsiFree(wt);
  MimeMsiFree(wf);
  MimeMsiFree(wfile);
  return error;
}

UINT WINAPI MsiDatabaseImportA(
  MSIHANDLE database,
  LPCSTR folder,
  LPCSTR file
)
{
  PWSTR wf = to_wide(folder), wfile = to_wide(file);
  UINT error = (folder && !wf) || (file && !wfile) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseImportW(database, wf, wfile);
  MimeMsiFree(wf);
  MimeMsiFree(wfile);
  return error;
}

UINT WINAPI MsiDatabaseMergeA(
  MSIHANDLE database,
  MSIHANDLE merge,
  LPCSTR table
)
{
  PWSTR wt = to_wide(table);
  UINT error = table && !wt ?
    ERROR_NOT_ENOUGH_MEMORY : MsiDatabaseMergeW(database, merge, wt);
  MimeMsiFree(wt);
  return error;
}

UINT WINAPI MsiGetFeatureUsageA(
  LPCSTR product,
  LPCSTR feature,
  LPDWORD use_count,
  LPWORD date_used
)
{
  PWSTR wp = to_wide(product), wf = to_wide(feature);
  UINT error = (product && !wp) || (feature && !wf) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiGetFeatureUsageW(wp, wf, use_count, date_used);
  MimeMsiFree(wp);
  MimeMsiFree(wf);
  return error;
}

UINT WINAPI MsiGetProductInfoFromScriptA(
  LPCSTR script,
  LPSTR product,
  LANGID *language,
  LPDWORD version,
  LPSTR name,
  LPDWORD name_size,
  LPSTR package,
  LPDWORD package_size
)
{
  if ((name && !name_size) || (package && !package_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR ws = to_wide(script);
  if (script && !ws) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR wprod[39] = {};
  DWORD wn_need = 0, wp_need = 0;
  UINT error = MsiGetProductInfoFromScriptW(
    ws,
    wprod,
    language,
    version,
    nullptr,
    &wn_need,
    nullptr,
    &wp_need
  );
  if (!error) {
    PWSTR wname = MimeMsiAllocate(((SIZE_T)wn_need + 1) * sizeof(WCHAR));
    PWSTR wpkg = MimeMsiAllocate(((SIZE_T)wp_need + 1) * sizeof(WCHAR));
    if (!wname || !wpkg) {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
    else {
      DWORD wn_cap = wn_need + 1, wp_cap = wp_need + 1;
      error = MsiGetProductInfoFromScriptW(
        ws,
        wprod,
        language,
        version,
        wname,
        &wn_cap,
        wpkg,
        &wp_cap
      );
      if (!error) {
        if (product) {
          copy_guid_ansi(wprod, product);
        }

        UINT e1 = copy_opt_ansi(wname, name, name_size);
        UINT e2 = copy_opt_ansi(wpkg, package, package_size);
        error = e1 ? e1 : e2;
      }
    }

    MimeMsiFree(wname);
    MimeMsiFree(wpkg);
  }

  MimeMsiFree(ws);
  return error;
}

USERINFOSTATE WINAPI MsiGetUserInfoA(
  LPCSTR product,
  LPSTR user,
  LPDWORD user_size,
  LPSTR org,
  LPDWORD org_size,
  LPSTR serial,
  LPDWORD serial_size
)
{
  if ((user && !user_size) || (org && !org_size) ||
      (serial && !serial_size)) {
    return USERINFOSTATE_INVALIDARG;
  }

  PWSTR wp = to_wide(product);
  if (product && !wp) {
    return USERINFOSTATE_INVALIDARG;
  }

  DWORD ulen = 0, olen = 0, slen = 0;
  USERINFOSTATE state = MsiGetUserInfoW(
    wp,
    nullptr,
    &ulen,
    nullptr,
    &olen,
    nullptr,
    &slen
  );

  if (state == USERINFOSTATE_PRESENT || state == USERINFOSTATE_ABSENT) {
    PWSTR wu = MimeMsiAllocate(((SIZE_T)ulen + 1) * sizeof(WCHAR));
    PWSTR wo = MimeMsiAllocate(((SIZE_T)olen + 1) * sizeof(WCHAR));
    PWSTR ws = MimeMsiAllocate(((SIZE_T)slen + 1) * sizeof(WCHAR));

    if (!wu || !wo || !ws) {
      state = USERINFOSTATE_UNKNOWN;
    }
    else {
      DWORD uc = ulen + 1, oc = olen + 1, sc = slen + 1;
      state = MsiGetUserInfoW(wp, wu, &uc, wo, &oc, ws, &sc);
      if (state == USERINFOSTATE_PRESENT || state == USERINFOSTATE_ABSENT) {
        UINT e1 = copy_opt_ansi(wu, user, user_size);
        UINT e2 = copy_opt_ansi(wo, org, org_size);
        UINT e3 = copy_opt_ansi(ws, serial, serial_size);
        if (e1 == ERROR_MORE_DATA || e2 == ERROR_MORE_DATA ||
            e3 == ERROR_MORE_DATA) {
          state = USERINFOSTATE_MOREDATA;
        }
        else if (e1 || e2 || e3) {
          state = USERINFOSTATE_INVALIDARG;
        }
      }
    }

    MimeMsiFree(wu);
    MimeMsiFree(wo);
    MimeMsiFree(ws);
  }

  MimeMsiFree(wp);
  return state;
}

UINT WINAPI MsiInstallMissingFileA(LPCSTR product, LPCSTR file)
{
  PWSTR wp = to_wide(product), wf = to_wide(file);
  UINT error = (product && !wp) || (file && !wf) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiInstallMissingFileW(wp, wf);
  MimeMsiFree(wp);
  MimeMsiFree(wf);
  return error;
}

UINT WINAPI MsiPreviewBillboardA(
  MSIHANDLE preview,
  LPCSTR control,
  LPCSTR billboard
)
{
  PWSTR wc = to_wide(control), wb = to_wide(billboard);
  UINT error = (control && !wc) || (billboard && !wb) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiPreviewBillboardW(preview, wc, wb);
  MimeMsiFree(wc);
  MimeMsiFree(wb);
  return error;
}

UINT WINAPI MsiPreviewDialogA(MSIHANDLE preview, LPCSTR dialog)
{
  PWSTR wd = to_wide(dialog);
  UINT error = dialog && !wd ?
    ERROR_NOT_ENOUGH_MEMORY : MsiPreviewDialogW(preview, wd);
  MimeMsiFree(wd);
  return error;
}

UINT WINAPI MsiProcessAdvertiseScriptA(
  LPCSTR script,
  LPCSTR icon_folder,
  HKEY reg_data,
  BOOL shortcuts,
  BOOL remove_items
)
{
  PWSTR ws = to_wide(script), wi = to_wide(icon_folder);
  UINT error = (script && !ws) || (icon_folder && !wi) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiProcessAdvertiseScriptW(ws, wi, reg_data, shortcuts, remove_items);
  MimeMsiFree(ws);
  MimeMsiFree(wi);
  return error;
}

UINT WINAPI MsiReinstallFeatureFromDescriptorA(LPCSTR descriptor, DWORD mode)
{
  PWSTR wide = to_wide(descriptor);
  UINT error = descriptor && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiReinstallFeatureFromDescriptorW(wide, mode);
  MimeMsiFree(wide);
  return error;
}

INSTALLSTATE WINAPI MsiUseFeatureA(LPCSTR product, LPCSTR feature)
{
  return MsiUseFeatureExA(product, feature, INSTALLMODE_DEFAULT, 0);
}

UINT WINAPI MsiVerifyPackageA(LPCSTR path)
{
  PWSTR wide = to_wide(path);
  UINT error = path && !wide ?
    ERROR_NOT_ENOUGH_MEMORY : MsiVerifyPackageW(wide);
  MimeMsiFree(wide);
  return error;
}

UINT WINAPI MsiAdvertiseScriptA(
  LPCSTR script,
  DWORD flags,
  HKEY *reg_data,
  BOOL remove_items
)
{
  PWSTR ws = to_wide(script);
  UINT error = script && !ws ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiAdvertiseScriptW(ws, flags, reg_data, remove_items);
  MimeMsiFree(ws);
  return error;
}

UINT WINAPI MsiGetProductCodeFromPackageCodeA(
  LPCSTR package_code,
  LPSTR product
)
{
  if (!product) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(package_code);
  WCHAR out[39] = {};
  UINT error = package_code && !wp ?
    ERROR_NOT_ENOUGH_MEMORY : MsiGetProductCodeFromPackageCodeW(wp, out);
  if (!error) {
    copy_guid_ansi(out, product);
  }

  MimeMsiFree(wp);
  return error;
}

INSTALLSTATE WINAPI MsiQueryFeatureStateFromDescriptorA(LPCSTR descriptor)
{
  PWSTR wide = to_wide(descriptor);
  INSTALLSTATE state = descriptor && !wide ?
    INSTALLSTATE_INVALIDARG : MsiQueryFeatureStateFromDescriptorW(wide);
  MimeMsiFree(wide);
  return state;
}

INSTALLSTATE WINAPI MsiUseFeatureExA(
  LPCSTR product,
  LPCSTR feature,
  DWORD mode,
  DWORD reserved
)
{
  PWSTR wp = to_wide(product), wf = to_wide(feature);
  INSTALLSTATE state = (product && !wp) || (feature && !wf) ?
    INSTALLSTATE_INVALIDARG : MsiUseFeatureExW(wp, wf, mode, reserved);
  MimeMsiFree(wp);
  MimeMsiFree(wf);
  return state;
}

int WINAPI MsiLoadStringA(
  HINSTANCE instance,
  UINT id,
  LPSTR buffer,
  int max,
  WORD language
)
{
  if (!buffer || max <= 0) {
    return 0;
  }

  PWSTR wide = MimeMsiAllocate((SIZE_T)max * sizeof(WCHAR));
  if (!wide) {
    return 0;
  }

  int wlen = MsiLoadStringW(instance, id, wide, max, language);
  int copied = 0;
  if (wlen > 0) {
    int bytes = WideCharToMultiByte(
      CP_ACP,
      0,
      wide,
      wlen,
      buffer,
      max - 1,
      nullptr,
      nullptr
    );
    copied = bytes > 0 ? bytes : 0;
  }

  buffer[copied] = 0;
  MimeMsiFree(wide);
  return copied;
}

int WINAPI MsiMessageBoxExA(
  HWND hwnd,
  LPCSTR text,
  LPCSTR caption,
  UINT type,
  DWORD reserved,
  WORD language,
  DWORD flags
)
{
  PWSTR wt = to_wide(text), wc = to_wide(caption);
  int res = (text && !wt) || (caption && !wc) ? 0 :
    MsiMessageBoxExW(hwnd, wt, wc, type, reserved, language, flags);
  MimeMsiFree(wt);
  MimeMsiFree(wc);
  return res;
}

int WINAPI MsiMessageBoxA(
  HWND hwnd,
  LPCSTR text,
  LPCSTR caption,
  UINT type,
  DWORD reserved,
  WORD language
)
{
  return MsiMessageBoxExA(hwnd, text, caption, type, reserved, language, 0);
}

UINT WINAPI MsiSourceListClearAllA(
  LPCSTR product,
  LPCSTR user,
  DWORD reserved
)
{
  PWSTR wp = to_wide(product), wu = to_wide(user);
  UINT error = (product && !wp) || (user && !wu) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiSourceListClearAllW(wp, wu, reserved);
  MimeMsiFree(wp);
  MimeMsiFree(wu);
  return error;
}

UINT WINAPI MsiSourceListForceResolutionA(
  LPCSTR product,
  LPCSTR user,
  DWORD reserved
)
{
  PWSTR wp = to_wide(product), wu = to_wide(user);
  UINT error = (product && !wp) || (user && !wu) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiSourceListForceResolutionW(wp, wu, reserved);
  MimeMsiFree(wp);
  MimeMsiFree(wu);
  return error;
}

HRESULT WINAPI MsiGetFileSignatureInformationA(
  LPCSTR path,
  DWORD flags,
  const void **cert_context,
  BYTE *hash_data,
  LPDWORD hash_size
)
{
  PWSTR wp = to_wide(path);
  HRESULT hr = path && !wp ?
    E_OUTOFMEMORY :
    MsiGetFileSignatureInformationW(
      wp,
      flags,
      cert_context,
      hash_data,
      hash_size
    );
  MimeMsiFree(wp);
  return hr;
}

UINT WINAPI MsiProvideAssemblyA(
  LPCSTR assembly_name,
  LPCSTR app_context,
  DWORD install_mode,
  DWORD assembly_info,
  LPSTR path,
  LPDWORD size
)
{
  if (path && !size) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wa = to_wide(assembly_name), wc = to_wide(app_context);
  if ((assembly_name && !wa) || (app_context && !wc)) {
    MimeMsiFree(wa);
    MimeMsiFree(wc);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD need = 0;
  WCHAR probe[1] = {};
  UINT error = MsiProvideAssemblyW(
    wa,
    wc,
    install_mode,
    assembly_info,
    probe,
    &need
  );
  if (!error || error == ERROR_MORE_DATA) {
    PWSTR buf = MimeMsiAllocate(((SIZE_T)need + 1) * sizeof(WCHAR));
    DWORD cap = need + 1;
    error = buf ?
      MsiProvideAssemblyW(wa, wc, install_mode, assembly_info, buf, &cap) :
      ERROR_NOT_ENOUGH_MEMORY;
    if (!error) {
      error = copy_opt_ansi(buf, path, size);
    }

    MimeMsiFree(buf);
  }

  MimeMsiFree(wa);
  MimeMsiFree(wc);
  return error;
}

UINT WINAPI MsiNotifySidChangeA(LPCSTR old_sid, LPCSTR new_sid)
{
  PWSTR wo = to_wide(old_sid), wn = to_wide(new_sid);
  UINT error = (old_sid && !wo) || (new_sid && !wn) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiNotifySidChangeW(wo, wn);
  MimeMsiFree(wo);
  MimeMsiFree(wn);
  return error;
}

UINT WINAPI MsiDeleteUserDataA(
  LPCSTR product,
  LPCSTR sid,
  LPCSTR reserved
)
{
  PWSTR wp = to_wide(product), ws = to_wide(sid), wr = to_wide(reserved);
  UINT error = (product && !wp) || (sid && !ws) || (reserved && !wr) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiDeleteUserDataW(wp, ws, wr);
  MimeMsiFree(wp);
  MimeMsiFree(ws);
  MimeMsiFree(wr);
  return error;
}

UINT WINAPI Migrate10CachedPackagesA(
  LPCSTR product,
  LPCSTR user,
  LPCSTR package,
  DWORD flags
)
{
  PWSTR wp = to_wide(product), wu = to_wide(user), wpkg = to_wide(package);
  UINT error = (product && !wp) || (user && !wu) || (package && !wpkg) ?
    ERROR_NOT_ENOUGH_MEMORY : Migrate10CachedPackagesW(wp, wu, wpkg, flags);
  MimeMsiFree(wp);
  MimeMsiFree(wu);
  MimeMsiFree(wpkg);
  return error;
}

UINT WINAPI MsiSourceListClearSourceA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  LPCSTR source
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid), ws = to_wide(source);
  UINT error = (product && !wp) || (sid && !wsid) || (source && !ws) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListClearSourceW(wp, wsid, context, options, ws);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(ws);
  return error;
}

UINT WINAPI MsiSourceListClearAllExA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  UINT error = (product && !wp) || (sid && !wsid) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListClearAllExW(wp, wsid, context, options);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiSourceListForceResolutionExA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  UINT error = (product && !wp) || (sid && !wsid) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListForceResolutionExW(wp, wsid, context, options);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiSourceListEnumMediaDisksA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD index,
  LPDWORD disk_id,
  LPSTR volume_label,
  LPDWORD volume_size,
  LPSTR disk_prompt,
  LPDWORD prompt_size
)
{
  if ((volume_label && !volume_size) || (disk_prompt && !prompt_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  if ((product && !wp) || (sid && !wsid)) {
    MimeMsiFree(wp);
    MimeMsiFree(wsid);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD vneed = 0, pneed = 0;
  UINT error = MsiSourceListEnumMediaDisksW(
    wp,
    wsid,
    context,
    options,
    index,
    disk_id,
    nullptr,
    &vneed,
    nullptr,
    &pneed
  );
  if (!error) {
    PWSTR wv = MimeMsiAllocate(((SIZE_T)vneed + 1) * sizeof(WCHAR));
    PWSTR wpr = MimeMsiAllocate(((SIZE_T)pneed + 1) * sizeof(WCHAR));
    if (!wv || !wpr) {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
    else {
      DWORD vc = vneed + 1, pc = pneed + 1;
      error = MsiSourceListEnumMediaDisksW(
        wp,
        wsid,
        context,
        options,
        index,
        disk_id,
        wv,
        &vc,
        wpr,
        &pc
      );
      if (!error) {
        UINT e1 = copy_opt_ansi(wv, volume_label, volume_size);
        UINT e2 = copy_opt_ansi(wpr, disk_prompt, prompt_size);
        error = e1 ? e1 : e2;
      }
    }

    MimeMsiFree(wv);
    MimeMsiFree(wpr);
  }

  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiSourceListAddMediaDiskA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD disk_id,
  LPCSTR volume_label,
  LPCSTR disk_prompt
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  PWSTR wv = to_wide(volume_label), wpr = to_wide(disk_prompt);
  UINT error = (product && !wp) || (sid && !wsid) ||
    (volume_label && !wv) || (disk_prompt && !wpr) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListAddMediaDiskW(wp, wsid, context, options, disk_id, wv, wpr);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  MimeMsiFree(wv);
  MimeMsiFree(wpr);
  return error;
}

UINT WINAPI MsiSourceListClearMediaDiskA(
  LPCSTR product,
  LPCSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD disk_id
)
{
  PWSTR wp = to_wide(product), wsid = to_wide(sid);
  UINT error = (product && !wp) || (sid && !wsid) ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiSourceListClearMediaDiskW(wp, wsid, context, options, disk_id);
  MimeMsiFree(wp);
  MimeMsiFree(wsid);
  return error;
}

UINT WINAPI MsiDetermineApplicablePatchesA(
  LPCSTR package_path,
  DWORD count,
  MSIPATCHSEQUENCEINFOA *patches
)
{
  if (!package_path || !count || !patches) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wp = to_wide(package_path);
  MSIPATCHSEQUENCEINFOW *wpatches = nullptr;
  UINT error = !wp ?
    ERROR_NOT_ENOUGH_MEMORY :
    convert_patch_seq_to_wide(count, patches, &wpatches);

  if (!error) {
    error = MsiDetermineApplicablePatchesW(wp, count, wpatches);
  }

  free_patch_seq_wide(count, wpatches, patches, !error);
  MimeMsiFree(wp);
  return error;
}

UINT WINAPI MsiGetPatchFileListA(
  LPCSTR product,
  LPCSTR patch_packages,
  LPDWORD count,
  MSIHANDLE **records
)
{
  PWSTR wp = to_wide(product), wpp = to_wide(patch_packages);
  UINT error = (product && !wp) || (patch_packages && !wpp) ?
    ERROR_NOT_ENOUGH_MEMORY : MsiGetPatchFileListW(wp, wpp, count, records);
  MimeMsiFree(wp);
  MimeMsiFree(wpp);
  return error;
}

UINT WINAPI MsiBeginTransactionA(
  LPCSTR name,
  DWORD attributes,
  MSIHANDLE *handle,
  HANDLE *change_event
)
{
  PWSTR wn = to_wide(name);
  UINT error = name && !wn ?
    ERROR_NOT_ENOUGH_MEMORY :
    MsiBeginTransactionW(wn, attributes, handle, change_event);
  MimeMsiFree(wn);
  return error;
}
