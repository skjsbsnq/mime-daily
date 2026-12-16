#include "passport_rpc.h"
#include <mime/win32/bcrypt.h>
#include "../lib/localrpc/client.h"
#define NGCKSP_CLIENT_ONLY
#include "ngcsvc/ngcsvc.h"

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

typedef struct passport_object {
    struct passport_object *next;
    ULONG_PTR id;
    BOOL key;
    void *context;
} passport_object;

static SRWLOCK lock = SRWLOCK_INIT;
static passport_object *objects;
static ULONG_PTR next_id = 1;

/* Hold the registry lock across a call so closing an object cannot race its marshalling. */
static passport_object *lookup(ULONG_PTR id)
{
    for (passport_object *p = objects; p; p = p->next)
        if (p->id == id)
            return p;
    return nullptr;
}

static LONG publish(passport_object *obj, NCRYPT_HANDLE *out)
{
    obj->id = next_id;
    next_id += 4;
    obj->next = objects;
    objects = obj;
    *out = obj->id;
    return 0;
}

static LONG fault(ULONG code)
{
    return (LONG)code < 0 ? (LONG)code : (LONG)(0x80070000 | (code & 0xffff));
}

#define PASSPORT_CALL(expr) do { \
    __try { status = (expr); } \
    __except (EXCEPTION_EXECUTE_HANDLER) { status = fault(__exception_code()); } \
} while (0)

LONG PassportOpen(NCRYPT_PROV_HANDLE *out, DWORD flags)
{
    *out = 0;
    if (flags & ~NCRYPT_SILENT_FLAG)
        return NTE_BAD_FLAGS;
    handle_t binding;
    DWORD error = local_rpc_bind(NgcKsp_c_ifspec, L"NgcSvc", L"NgcKsp", &binding);
    if (error)
        return fault(error);
    passport_object *obj = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*obj));
    LONG status = NTE_NO_MEMORY;
    if (obj) {
        AcquireSRWLockExclusive(&lock);
        PASSPORT_CALL(NgcKsp_OpenStorageProvider(binding, &obj->context));
        if (!status && obj->context)
            publish(obj, out);
        else {
            if (obj->context)
                RpcSsDestroyClientContext(&obj->context);
            LocalFree(obj);
            if (!status)
                status = NTE_INVALID_HANDLE;
        }
        ReleaseSRWLockExclusive(&lock);
    }
    RpcBindingFree(&binding);
    return status;
}

static LONG make_key(NCRYPT_HANDLE h, NCRYPT_HANDLE *out, LPCWSTR alg, LPCWSTR name, DWORD spec, DWORD flags)
{
    if (!out)
        return NTE_INVALID_PARAMETER;
    *out = 0;
    AcquireSRWLockExclusive(&lock);
    passport_object *provider = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (provider && !provider->key) {
        passport_object *obj = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*obj));
        status = NTE_NO_MEMORY;
        if (obj) {
            handle_t binding = NDRCContextBinding(provider->context);
            if (alg)
                PASSPORT_CALL(NgcKsp_CreatePersistedKey(binding, provider->context, &obj->context,
                                                        (WCHAR *)alg, (WCHAR *)name, spec, flags));
            else
                PASSPORT_CALL(NgcKsp_OpenKey(binding, provider->context, &obj->context, (WCHAR *)name, spec, flags));
            if (!status && obj->context) {
                obj->key = TRUE;
                publish(obj, out);
            } else {
                if (obj->context)
                    RpcSsDestroyClientContext(&obj->context);
                LocalFree(obj);
                if (!status)
                    status = NTE_INVALID_HANDLE;
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return status;
}

LONG PassportCreate(NCRYPT_HANDLE h, NCRYPT_KEY_HANDLE *out, LPCWSTR alg, LPCWSTR name, DWORD spec, DWORD flags)
{
    return alg ? make_key(h, out, alg, name, spec, flags) : NTE_INVALID_PARAMETER;
}

LONG PassportOpenKey(NCRYPT_HANDLE h, NCRYPT_KEY_HANDLE *out, LPCWSTR name, DWORD spec, DWORD flags)
{
    return name ? make_key(h, out, nullptr, name, spec, flags) : NTE_INVALID_PARAMETER;
}

BOOL PassportIsKey(NCRYPT_HANDLE h)
{
    AcquireSRWLockShared(&lock);
    passport_object *obj = lookup(h);
    BOOL key = obj && obj->key;
    ReleaseSRWLockShared(&lock);
    return key;
}

static LONG release_object(NCRYPT_HANDLE h, BOOL deleting, DWORD flags)
{
    AcquireSRWLockExclusive(&lock);
    passport_object **link = &objects;
    while (*link && (*link)->id != h)
        link = &(*link)->next;
    passport_object *obj = *link;
    LONG status = NTE_INVALID_HANDLE;
    if (obj && (!deleting || obj->key)) {
        handle_t binding = NDRCContextBinding(obj->context);
        if (deleting)
            PASSPORT_CALL(NgcKsp_DeleteKey(binding, &obj->context, flags));
        else if (obj->key)
            PASSPORT_CALL(NgcKsp_FreeKey(binding, &obj->context));
        else
            PASSPORT_CALL(NgcKsp_FreeProvider(binding, &obj->context));
        if (!deleting || !status || !obj->context) {
            if (obj->context)
                RpcSsDestroyClientContext(&obj->context);
            *link = obj->next;
            LocalFree(obj);
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return status;
}

LONG PassportClose(NCRYPT_HANDLE h)
{
    return release_object(h, FALSE, 0);
}

LONG PassportDelete(NCRYPT_HANDLE h, DWORD flags)
{
    return release_object(h, TRUE, flags);
}

LONG PassportFinalize(NCRYPT_HANDLE h, DWORD flags)
{
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (obj && obj->key)
        PASSPORT_CALL(NgcKsp_FinalizeKey(NDRCContextBinding(obj->context), obj->context, flags));
    ReleaseSRWLockExclusive(&lock);
    return status;
}

/* NDR unmarshals the full reply array. Expose only the bytes the manager reports. */
static LONG finish_output(LONG status, const BYTE *reply, BYTE *out, DWORD capacity, DWORD result, DWORD *used)
{
    if (!status && out) {
        if (result > capacity)
            return NTE_BAD_DATA;
        if (result) {
            __try {
                memcpy(out, reply, result);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return fault(__exception_code());
            }
        }
    }
    if (!status || status == NTE_BUFFER_TOO_SMALL)
        *used = result;
    return status;
}

LONG PassportGet(NCRYPT_HANDLE h, LPCWSTR property, BYTE *out, DWORD size, DWORD *used, DWORD flags)
{
    if (!property || !used || size > 1048576)
        return NTE_INVALID_PARAMETER;
    *used = 0;
    BYTE *reply = nullptr;
    DWORD result = 0;
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (obj) {
        if (!!out != !!size) {
            status = NTE_INVALID_PARAMETER;
        } else {
            reply = out ? LocalAlloc(LMEM_FIXED, size) : nullptr;
            status = NTE_NO_MEMORY;
            if (!out || reply) {
                handle_t binding = NDRCContextBinding(obj->context);
                if (obj->key)
                    PASSPORT_CALL(NgcKsp_GetKeyProperty(binding, obj->context, (WCHAR *)property, reply, size, &result, flags));
                else
                    PASSPORT_CALL(NgcKsp_GetProviderProperty(binding, obj->context, (WCHAR *)property, reply, size, &result, flags));
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    status = finish_output(status, reply, out, size, result, used);
    LocalFree(reply);
    return status;
}

LONG PassportSet(NCRYPT_HANDLE h, LPCWSTR property, BYTE *input, DWORD size, DWORD flags)
{
    if (!property || !input || size > 1048576)
        return NTE_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (obj) {
        handle_t binding = NDRCContextBinding(obj->context);
        if (obj->key)
            PASSPORT_CALL(NgcKsp_SetKeyProperty(binding, obj->context, (WCHAR *)property, input, size, flags));
        else
            PASSPORT_CALL(NgcKsp_SetProviderProperty(binding, obj->context, (WCHAR *)property, input, size, flags));
    }
    ReleaseSRWLockExclusive(&lock);
    return status;
}

LONG PassportSign(NCRYPT_HANDLE h, void *padding, BYTE *hash, DWORD bytes, BYTE *out, DWORD size, DWORD *used, DWORD flags)
{
    if (!used)
        return NTE_INVALID_PARAMETER;
    *used = 0;
    if ((flags & ~NCRYPT_SILENT_FLAG) != BCRYPT_PAD_PKCS1)
        return NTE_BAD_FLAGS;
    if (!padding || !hash || !bytes || bytes > 64 || (out && !size))
        return NTE_INVALID_PARAMETER;
    const BCRYPT_PKCS1_PADDING_INFO *pkcs1 = padding;
    NGC_RPC_PADDING_INFO info = {.pszAlgId = (WCHAR *)pkcs1->pszAlgId};
    BYTE reply[256];
    DWORD result = 0, capacity = out ? min(size, sizeof(reply)) : 0;
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (obj && obj->key)
        PASSPORT_CALL(NgcKsp_SignHash(NDRCContextBinding(obj->context), obj->context, &info, hash, bytes,
                                      out ? reply : nullptr, capacity, &result, flags));
    ReleaseSRWLockExclusive(&lock);
    return finish_output(status, reply, out, capacity, result, used);
}

LONG PassportExport(NCRYPT_HANDLE h, LPCWSTR type, BYTE *out, DWORD size, DWORD *used, DWORD flags)
{
    if (!type || !used)
        return NTE_INVALID_PARAMETER;
    *used = 0;
    DWORD result = 0, capacity = min(size, 4096u);
    BYTE *reply = nullptr;
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    if (obj && obj->key) {
        if (!!out != !!size) {
            status = NTE_INVALID_PARAMETER;
        } else {
            reply = out ? LocalAlloc(LMEM_FIXED, capacity) : nullptr;
            status = NTE_NO_MEMORY;
            if (!out || reply)
                PASSPORT_CALL(NgcKsp_ExportKey(NDRCContextBinding(obj->context), obj->context, (WCHAR *)type,
                                               reply, capacity, &result, flags));
        }
    }
    ReleaseSRWLockExclusive(&lock);
    status = finish_output(status, reply, out, capacity, result, used);
    LocalFree(reply);
    return status;
}

typedef struct {
    ULONG cbBuffer;
    ULONG BufferType;
    PVOID pvBuffer;
} NCRYPT_BUFFER_;

typedef struct {
    ULONG ulVersion;
    ULONG cBuffers;
    NCRYPT_BUFFER_ *pBuffers;
} NCRYPT_BUFFER_DESC_;

static LONG convert_parameters(const void *params, NGC_RPC_BUFFER_DESC *desc, NGC_RPC_BUFFER **buffers)
{
    *buffers = nullptr;
    *desc = (NGC_RPC_BUFFER_DESC){0};
    const NCRYPT_BUFFER_DESC_ *from = params;
    if (!from)
        return 0;
    if (from->cBuffers > 1024 || (from->cBuffers && !from->pBuffers))
        return NTE_INVALID_PARAMETER;
    if (!from->cBuffers)
        return 0;
    NGC_RPC_BUFFER *copy = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, from->cBuffers * sizeof(*copy));
    if (!copy)
        return NTE_NO_MEMORY;
    for (ULONG i = 0; i < from->cBuffers; i++) {
        if (from->pBuffers[i].cbBuffer && !from->pBuffers[i].pvBuffer) {
            LocalFree(copy);
            return NTE_INVALID_PARAMETER;
        }
        copy[i].cbBuffer = from->pBuffers[i].cbBuffer;
        copy[i].BufferType = from->pBuffers[i].BufferType;
        copy[i].pvBuffer = from->pBuffers[i].pvBuffer;
    }
    desc->ulVersion = from->ulVersion;
    desc->cBuffers = from->cBuffers;
    desc->pBuffers = copy;
    *buffers = copy;
    return 0;
}

LONG PassportImport(NCRYPT_HANDLE h, NCRYPT_KEY_HANDLE unwrap, LPCWSTR type, void *params, NCRYPT_KEY_HANDLE *out,
                    PBYTE data, DWORD size, DWORD flags)
{
    if (!out || !type || !data)
        return NTE_INVALID_PARAMETER;
    *out = 0;
    if (unwrap)
        return NTE_NOT_SUPPORTED;
    NGC_RPC_BUFFER_DESC desc;
    NGC_RPC_BUFFER *buffers = nullptr;
    LONG status = convert_parameters(params, &desc, &buffers);
    if (status)
        return status;
    AcquireSRWLockExclusive(&lock);
    passport_object *provider = lookup(h);
    status = NTE_INVALID_HANDLE;
    if (provider && !provider->key) {
        passport_object *obj = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*obj));
        status = NTE_NO_MEMORY;
        if (obj) {
            PASSPORT_CALL(NgcKsp_ImportKey(NDRCContextBinding(provider->context), provider->context, (WCHAR *)type,
                                           params ? &desc : nullptr, &obj->context, data, size, flags));
            if (!status && obj->context) {
                obj->key = TRUE;
                publish(obj, out);
            } else {
                if (obj->context)
                    RpcSsDestroyClientContext(&obj->context);
                LocalFree(obj);
                if (!status)
                    status = NTE_INVALID_HANDLE;
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    LocalFree(buffers);
    return status;
}

LONG PassportDecrypt(NCRYPT_HANDLE h, PBYTE input, DWORD size, void *padding, PBYTE output, DWORD capacity,
                     DWORD *result, DWORD flags)
{
    if (!result)
        return NTE_INVALID_PARAMETER;
    *result = 0;
    NGC_RPC_PADDING_INFO info = {0};
    BYTE reply[4096];
    DWORD cap = output ? min(capacity, sizeof(reply)) : 0;
    AcquireSRWLockExclusive(&lock);
    passport_object *obj = lookup(h);
    LONG status = NTE_INVALID_HANDLE;
    DWORD res = 0;
    if (obj && obj->key)
        PASSPORT_CALL(NgcKsp_Decrypt(NDRCContextBinding(obj->context), obj->context, input, size,
                                     padding ? &info : nullptr, output ? reply : nullptr, cap, &res, flags));
    ReleaseSRWLockExclusive(&lock);
    return finish_output(status, reply, output, cap, res, result);
}

LONG PassportSecretAgreement(NCRYPT_HANDLE priv, NCRYPT_HANDLE pub, NCRYPT_SECRET_HANDLE *out, DWORD flags)
{
    if (!out)
        return NTE_INVALID_PARAMETER;
    *out = 0;
    AcquireSRWLockExclusive(&lock);
    passport_object *a = lookup(priv), *b = lookup(pub);
    LONG status = NTE_INVALID_HANDLE;
    if (a && b && a->key && b->key) {
        NGC_KSP_SECRET secret = nullptr;
        PASSPORT_CALL(NgcKsp_SecretAgreement(NDRCContextBinding(a->context), a->context, b->context, &secret, flags));
        if (secret)
            LocalFree(secret);
    }
    ReleaseSRWLockExclusive(&lock);
    return status;
}
