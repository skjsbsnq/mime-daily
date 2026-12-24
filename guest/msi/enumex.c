/*
 * Windows Installer 3.0 and later calls that take a context: enumerating the products and patches of the machine or
 * a user, file versions, whether a product was installed elevated. mime keeps one product catalog per user and one
 * for the machine, see catalog.c.
 */
#include "msi_private.h"
#include <mime/win32/winver.h>
#include <mime/win32/wintrust.h>

static constexpr WCHAR g_catalog[] = L"Software\\Classes\\Installer\\Products";
static constexpr WCHAR g_everyone[] = L"S-1-1-0";

/* whether the sid covers this process's user: no sid, everyone, or the user itself. */
static BOOL sid_takes_user(PCWSTR sid, PCWSTR user)
{
    return !sid || !wcscmp(sid, g_everyone) || !_wcsicmp(sid, user);
}

static UINT copy_sid(PCWSTR text, LPWSTR out, LPDWORD size)
{
    if (!out && !size)
        return ERROR_SUCCESS;
    if (!size)
        return ERROR_INVALID_PARAMETER;
    DWORD needed = (DWORD)wcslen(text);
    if (!out || *size <= needed) {
        *size = needed;
        return out ? ERROR_MORE_DATA : ERROR_SUCCESS;
    }
    memcpy(out, text, ((SIZE_T)needed + 1) * sizeof(WCHAR));
    *size = needed;
    return ERROR_SUCCESS;
}

/* machine products first, then the user's, one per catalog key. the index skips filtered out products. */
UINT WINAPI MsiEnumProductsExW(LPCWSTR product, LPCWSTR sid, DWORD contexts, DWORD index, WCHAR installed[39],
                               MSIINSTALLCONTEXT *context, LPWSTR user_sid, LPDWORD sid_size)
{
    WCHAR wanted[33], user[256];
    if ((product && !MimeMsiPackGuid(product, wanted)) || !contexts || (contexts & ~(DWORD)MSIINSTALLCONTEXT_ALL) ||
        (sid && !*sid))
        return ERROR_INVALID_PARAMETER;
    UINT error = MimeMsiCurrentSid(user);
    if (error)
        return error;
    static const struct {
        HKEY Root;
        MSIINSTALLCONTEXT Context;
    } roots[] = {{HKEY_LOCAL_MACHINE, MSIINSTALLCONTEXT_MACHINE}, {HKEY_CURRENT_USER, MSIINSTALLCONTEXT_USERUNMANAGED}};
    for (ULONG i = 0; i < RTL_NUMBER_OF(roots); i++) {
        if (!(contexts & roots[i].Context))
            continue;
        if (roots[i].Context != MSIINSTALLCONTEXT_MACHINE && !sid_takes_user(sid, user))
            continue;
        HKEY catalog;
        error = RegOpenKeyExW(roots[i].Root, g_catalog, 0, KEY_READ, &catalog);
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            continue;
        if (error)
            return error;
        for (DWORD entry = 0;; entry++) {
            WCHAR packed[33], code[39];
            DWORD length = RTL_NUMBER_OF(packed);
            LSTATUS status = RegEnumKeyExW(catalog, entry, packed, &length, nullptr, nullptr, nullptr, nullptr);
            if (status == ERROR_NO_MORE_ITEMS)
                break;
            if (status || !MimeMsiUnpackGuid(packed, code)) {
                RegCloseKey(catalog);
                return ERROR_BAD_CONFIGURATION;
            }
            if (product && _wcsicmp(packed, wanted))
                continue;
            if (index) {
                index--;
                continue;
            }
            RegCloseKey(catalog);
            if (installed)
                memcpy(installed, code, sizeof(code));
            if (context)
                *context = roots[i].Context;
            return copy_sid(roots[i].Context == MSIINSTALLCONTEXT_MACHINE ? L"" : user, user_sid, sid_size);
        }
        RegCloseKey(catalog);
    }
    return ERROR_NO_MORE_ITEMS;
}

UINT WINAPI MsiEnumProductsW(DWORD index, LPWSTR product)
{
    if (!product)
        return ERROR_INVALID_PARAMETER;
    WCHAR code[39];
    UINT error = MsiEnumProductsExW(nullptr, g_everyone, MSIINSTALLCONTEXT_ALL, index, code, nullptr, nullptr, nullptr);
    if (!error)
        memcpy(product, code, sizeof(code));
    return error;
}

/* patches of the products that pass the filters, in product order. */
UINT WINAPI MsiEnumPatchesExW(LPCWSTR product, LPCWSTR sid, DWORD contexts, DWORD filter, DWORD index, WCHAR patch[39],
                              WCHAR target[39], MSIINSTALLCONTEXT *context, LPWSTR user_sid, LPDWORD sid_size)
{
    if (!filter || (filter & ~(DWORD)MSIPATCHSTATE_ALL))
        return ERROR_INVALID_PARAMETER;
    if (!(filter & MSIPATCHSTATE_APPLIED))
        return ERROR_NO_MORE_ITEMS;
    for (DWORD at = 0;; at++) {
        WCHAR owner[39], user[256];
        MSIINSTALLCONTEXT owner_context;
        DWORD user_size = RTL_NUMBER_OF(user);
        UINT error = MsiEnumProductsExW(product, sid, contexts, at, owner, &owner_context, user, &user_size);
        if (error)
            return error;
        for (DWORD which = 0;; which++) {
            WCHAR code[39], transforms[256];
            DWORD size = RTL_NUMBER_OF(transforms);
            error = MsiEnumPatchesW(owner, which, code, transforms, &size);
            if (error == ERROR_NO_MORE_ITEMS || error == ERROR_UNKNOWN_PRODUCT)
                break;
            if (error)
                return error;
            if (index) {
                index--;
                continue;
            }
            if (patch)
                memcpy(patch, code, sizeof(code));
            if (target)
                memcpy(target, owner, sizeof(owner));
            if (context)
                *context = owner_context;
            return copy_sid(user, user_sid, sid_size);
        }
    }
}

UINT WINAPI MsiGetPatchInfoExW(LPCWSTR patch, LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context, LPCWSTR property,
                               LPWSTR value, LPDWORD size)
{
    WCHAR packed[33];
    if (!patch || !product || !property || !MimeMsiPackGuid(patch, packed) || !MimeMsiPackGuid(product, packed) ||
        !context || (context & ~(DWORD)MSIINSTALLCONTEXT_ALL) || (value && !size))
        return ERROR_INVALID_PARAMETER;
    WCHAR owner[39];
    MSIINSTALLCONTEXT found;
    UINT error = MsiEnumProductsExW(product, sid, context, 0, owner, &found, nullptr, nullptr);
    if (error == ERROR_NO_MORE_ITEMS)
        return ERROR_UNKNOWN_PRODUCT;
    if (error)
        return error;
    return MsiGetPatchInfoW(patch, property, value, size);
}

/* patches apply in the order given, the catalog records nothing more. */
UINT WINAPI MsiDeterminePatchSequenceW(LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context, DWORD count,
                                       MSIPATCHSEQUENCEINFOW *patches)
{
    if (!product || !count || !patches)
        return ERROR_INVALID_PARAMETER;
    WCHAR owner[39];
    MSIINSTALLCONTEXT found;
    UINT error = MsiEnumProductsExW(product, sid, context, 0, owner, &found, nullptr, nullptr);
    if (error == ERROR_NO_MORE_ITEMS)
        return ERROR_UNKNOWN_PRODUCT;
    if (error)
        return error;
    for (DWORD i = 0; i < count; i++) {
        patches[i].dwOrder = i;
        patches[i].uStatus = ERROR_SUCCESS;
    }
    return ERROR_SUCCESS;
}

UINT WINAPI MsiExtractPatchXMLDataW(
  LPCWSTR patch_path,
  DWORD reserved,
  LPWSTR xml,
  LPDWORD size
)
{
  if (!patch_path || !*patch_path || reserved || (xml && !size)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (GetFileAttributesW(patch_path) == INVALID_FILE_ATTRIBUTES) {
    return ERROR_FILE_NOT_FOUND;
  }

  MIME_MSI_DATABASE *patch = nullptr;
  UINT error = MimeMsiOpenStorageFile(patch_path, 0x86, &patch);
  if (error) {
    return error == ERROR_NOT_ENOUGH_MEMORY ? error :
      ERROR_PATCH_PACKAGE_INVALID;
  }

  MIME_MSI_SUMMARY_VALUE targets = {};
  MIME_MSI_SUMMARY_VALUE revision = {};
  error = MimeMsiSummaryProperty(patch, 7, &targets);
  if (!error) {
    MimeMsiSummaryProperty(patch, 9, &revision);
  }

  patch->Object.Destroy(&patch->Object);

  if (error || targets.Type != 30 || !targets.Text || !*targets.Text) {
    MimeMsiFree(targets.Text);
    MimeMsiFree(revision.Text);
    return ERROR_PATCH_PACKAGE_INVALID;
  }

  PCWSTR guid = (revision.Type == 30 && revision.Text &&
                 wcslen(revision.Text) >= 38) ? revision.Text : L"";
  WCHAR patch_guid[39] = {};
  if (guid[0]) {
    memcpy(patch_guid, guid, 38 * sizeof(WCHAR));
  }

  SIZE_T cap = wcslen(targets.Text) * 2 + 512;
  PWSTR buf = MimeMsiAllocate(cap * sizeof(WCHAR));
  if (!buf) {
    MimeMsiFree(targets.Text);
    MimeMsiFree(revision.Text);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  SIZE_T at = (SIZE_T)_snwprintf(
    buf,
    cap,
    L"<MsiPatch xmlns=\"http://www.microsoft.com/msi/patch_applicability.xsd\""
    L" SchemaVersion=\"1.0.0.0\" PatchGUID=\"%s\">",
    patch_guid
  );

  for (PCWSTR p = targets.Text; *p;) {
    PCWSTR sep = wcschr(p, L';');
    SIZE_T len = sep ? (SIZE_T)(sep - p) : wcslen(p);
    if (len == 38 && at + 100 < cap) {
      WCHAR code[39];
      memcpy(code, p, 38 * sizeof(WCHAR));
      code[38] = 0;
      at += (SIZE_T)_snwprintf(
        buf + at,
        cap - at,
        L"<TargetProduct><TargetProductCode>%s</TargetProductCode>"
        L"</TargetProduct>",
        code
      );
    }

    p = sep ? sep + 1 : p + len;
  }

  if (at + 16 < cap) {
    wcscpy(buf + at, L"</MsiPatch>");
  }

  if (xml) {
    error = MimeMsiCopyString(buf, xml, size);
  }
  else if (size) {
    *size = (DWORD)wcslen(buf);
    error = ERROR_SUCCESS;
  }
  else {
    error = ERROR_SUCCESS;
  }

  MimeMsiFree(buf);
  MimeMsiFree(targets.Text);
  MimeMsiFree(revision.Text);
  return error;
}

/* the strings are empty when the file has no version or language. */
UINT WINAPI MsiGetFileVersionW(LPCWSTR path, LPWSTR version, LPDWORD version_size, LPWSTR language,
                               LPDWORD language_size)
{
    if (!path || (version && !version_size) || (language && !language_size))
        return ERROR_INVALID_PARAMETER;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_PATH_NOT_FOUND ? ERROR_PATH_NOT_FOUND : ERROR_FILE_NOT_FOUND;
    WCHAR text[32] = L"", lang[16] = L"";
    DWORD handle, bytes = GetFileVersionInfoSizeW(path, &handle);
    BYTE *block = bytes ? MimeMsiAllocate(bytes) : nullptr;
    if (block && GetFileVersionInfoW(path, 0, bytes, block)) {
        VS_FIXEDFILEINFO *fixed;
        UINT length;
        if (VerQueryValueW(block, L"\\", (void **)&fixed, &length) && length >= sizeof(*fixed))
            _snwprintf(text, RTL_NUMBER_OF(text), L"%u.%u.%u.%u", fixed->dwFileVersionMS >> 16,
                       fixed->dwFileVersionMS & 0xFFFF, fixed->dwFileVersionLS >> 16, fixed->dwFileVersionLS & 0xFFFF);
        WORD *translation;
        if (VerQueryValueW(block, L"\\VarFileInfo\\Translation", (void **)&translation, &length) && length >= 4)
            _snwprintf(lang, RTL_NUMBER_OF(lang), L"%u", translation[0]);
    }
    MimeMsiFree(block);
    if (!text[0] && !lang[0] && !bytes)
        return ERROR_FILE_INVALID;
    UINT error = ERROR_SUCCESS;
    if (version) {
        UINT copied = MimeMsiCopyString(text, version, version_size);
        if (copied)
            error = copied;
    } else if (version_size) {
        *version_size = (DWORD)wcslen(text);
    }
    if (language) {
        UINT copied = MimeMsiCopyString(lang, language, language_size);
        if (copied)
            error = copied;
    } else if (language_size) {
        *language_size = (DWORD)wcslen(lang);
    }
    return error;
}

/* a per-machine product was installed by someone with the rights to do it. */
UINT WINAPI MsiIsProductElevatedW(LPCWSTR product, BOOL *elevated)
{
    WCHAR packed[33];
    if (!product || !elevated || !MimeMsiPackGuid(product, packed))
        return ERROR_INVALID_PARAMETER;
    WCHAR owner[39];
    MSIINSTALLCONTEXT context;
    UINT error = MsiEnumProductsExW(product, g_everyone, MSIINSTALLCONTEXT_ALL, 0, owner, &context, nullptr, nullptr);
    if (error == ERROR_NO_MORE_ITEMS)
        return ERROR_UNKNOWN_PRODUCT;
    if (error)
        return error;
    *elevated = context == MSIINSTALLCONTEXT_MACHINE;
    return ERROR_SUCCESS;
}

typedef LONG (WINAPI *PFN_WIN_VERIFY_TRUST)(HWND, GUID *, PVOID);
typedef BOOL (WINAPI *PFN_CRYPT_QUERY_OBJECT)(
  DWORD,
  const void *,
  DWORD,
  DWORD,
  DWORD,
  DWORD *,
  DWORD *,
  DWORD *,
  HCERTSTORE *,
  HCRYPTMSG *,
  const void **
);
typedef BOOL (WINAPI *PFN_CRYPT_MSG_GET_PARAM)(
  HCRYPTMSG,
  DWORD,
  DWORD,
  void *,
  DWORD *
);
typedef PCCERT_CONTEXT (WINAPI *PFN_CERT_FIND_IN_STORE)(
  HCERTSTORE,
  DWORD,
  DWORD,
  DWORD,
  const void *,
  PCCERT_CONTEXT
);
typedef BOOL (WINAPI *PFN_CERT_GET_PROP)(
  PCCERT_CONTEXT,
  DWORD,
  void *,
  DWORD *
);
typedef BOOL (WINAPI *PFN_CERT_CLOSE_STORE)(HCERTSTORE, DWORD);
typedef BOOL (WINAPI *PFN_CRYPT_MSG_CLOSE)(HCRYPTMSG);
typedef BOOL (WINAPI *PFN_CERT_FREE_CTX)(PCCERT_CONTEXT);

HRESULT WINAPI MsiGetFileSignatureInformationW(
  LPCWSTR path,
  DWORD flags,
  const void **cert_context,
  BYTE *hash_data,
  LPDWORD hash_size
)
{
  if (!path || !*path || !cert_context || (hash_data && !hash_size) ||
      (flags & ~MSI_INVALID_HASH_IS_FATAL)) {
    return E_INVALIDARG;
  }

  *cert_context = nullptr;

  if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  HMODULE wt_mod = LoadLibraryW(L"wintrust.dll");
  HMODULE cr_mod = LoadLibraryW(L"crypt32.dll");
  if (!wt_mod || !cr_mod) {
    DWORD err = GetLastError();
    if (wt_mod) {
      FreeLibrary(wt_mod);
    }

    if (cr_mod) {
      FreeLibrary(cr_mod);
    }

    return HRESULT_FROM_WIN32(err);
  }

  PFN_WIN_VERIFY_TRUST fn_verify =
    (void *)GetProcAddress(wt_mod, "WinVerifyTrust");
  PFN_CRYPT_QUERY_OBJECT fn_query =
    (void *)GetProcAddress(cr_mod, "CryptQueryObject");
  PFN_CRYPT_MSG_GET_PARAM fn_msg_param =
    (void *)GetProcAddress(cr_mod, "CryptMsgGetParam");
  PFN_CERT_FIND_IN_STORE fn_find_cert =
    (void *)GetProcAddress(cr_mod, "CertFindCertificateInStore");
  PFN_CERT_GET_PROP fn_get_prop =
    (void *)GetProcAddress(cr_mod, "CertGetCertificateContextProperty");
  PFN_CERT_CLOSE_STORE fn_close_store =
    (void *)GetProcAddress(cr_mod, "CertCloseStore");
  PFN_CRYPT_MSG_CLOSE fn_close_msg =
    (void *)GetProcAddress(cr_mod, "CryptMsgClose");
  PFN_CERT_FREE_CTX fn_free_cert =
    (void *)GetProcAddress(cr_mod, "CertFreeCertificateContext");

  HRESULT hr = TRUST_E_PROVIDER_UNKNOWN;
  if (fn_verify && fn_query && fn_msg_param && fn_find_cert &&
      fn_close_store && fn_close_msg && fn_free_cert) {
    WINTRUST_FILE_INFO file_info = {};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = path;

    WINTRUST_DATA wt_data = {};
    wt_data.cbStruct = sizeof(wt_data);
    wt_data.dwUIChoice = WTD_UI_NONE;
    wt_data.fdwRevocationChecks = WTD_REVOKE_NONE;
    wt_data.dwUnionChoice = WTD_CHOICE_FILE;
    wt_data.pFile = &file_info;
    wt_data.dwStateAction = WTD_STATEACTION_IGNORE;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    hr = (HRESULT)fn_verify(nullptr, &action, &wt_data);

    if (SUCCEEDED(hr) ||
        (hr == (HRESULT)TRUST_E_BAD_DIGEST &&
         !(flags & MSI_INVALID_HASH_IS_FATAL))) {
      DWORD enc = 0, ctype = 0, ftype = 0;
      HCERTSTORE store = nullptr;
      HCRYPTMSG msg = nullptr;

      BOOL queried = fn_query(
        CERT_QUERY_OBJECT_FILE,
        path,
        CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
        CERT_QUERY_FORMAT_FLAG_BINARY,
        0,
        &enc,
        &ctype,
        &ftype,
        &store,
        &msg,
        nullptr
      );

      if (queried && store && msg) {
        DWORD signer_bytes = 0;
        if (fn_msg_param(
              msg,
              CMSG_SIGNER_INFO_PARAM,
              0,
              nullptr,
              &signer_bytes
            ) &&
            signer_bytes >= sizeof(CMSG_SIGNER_INFO)) {
          CMSG_SIGNER_INFO *signer = MimeMsiAllocate(signer_bytes);
          if (signer && fn_msg_param(
                msg,
                CMSG_SIGNER_INFO_PARAM,
                0,
                signer,
                &signer_bytes
              )) {
            CERT_INFO info = {};
            info.Issuer = signer->Issuer;
            info.SerialNumber = signer->SerialNumber;

            PCCERT_CONTEXT cert = fn_find_cert(
              store,
              X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
              0,
              CERT_FIND_SUBJECT_CERT,
              &info,
              nullptr
            );

            if (cert) {
              if (hash_size && fn_get_prop) {
                if (!fn_get_prop(
                      cert,
                      CERT_HASH_PROP_ID,
                      hash_data,
                      hash_size
                    )) {
                  DWORD err = GetLastError();
                  if (hash_data) {
                    hr = HRESULT_FROM_WIN32(err);
                    fn_free_cert(cert);
                    cert = nullptr;
                  }
                }
              }

              *cert_context = cert;
            }
          }

          MimeMsiFree(signer);
        }
      }

      if (msg) {
        fn_close_msg(msg);
      }

      if (store) {
        fn_close_store(store, 0);
      }

      if (SUCCEEDED(hr) && !*cert_context) {
        hr = TRUST_E_NOSIGNATURE;
      }
    }
  }

  FreeLibrary(cr_mod);
  FreeLibrary(wt_mod);
  return hr;
}
