#ifndef MIME_BATCH19_PROTECTED_ROOT_CATALOG_H
#define MIME_BATCH19_PROTECTED_ROOT_CATALOG_H

#include <mime/win32/wincrypt.h>

#define B19_ROOT_HASH_SIZE 20u
#define B19_ROOT_HEADER_SIZE 24u
#define B19_ROOTS_MAX 4096u

/*
 * store must be the physical current-user registry ROOT store captured
 * under authorized impersonation and stabilized for this enumeration.
 * A logical or machine collection includes roots from other sources.
 * On success catalog belongs to the caller (HeapFree(GetProcessHeap(), ...)).
 */
DWORD b19_roots_build_catalog(HCERTSTORE store, BYTE **catalog, DWORD *size);
DWORD b19_roots_catalog_contains(const BYTE *catalog, DWORD size, const BYTE hash[B19_ROOT_HASH_SIZE],
                                 BOOL *present);

#endif
