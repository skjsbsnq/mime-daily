#ifndef MIME_CRYPTSVC_PRIVATE_H
#define MIME_CRYPTSVC_PRIVATE_H

#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/rpc.h>

extern RPC_IF_HANDLE keysvc_s_ifspec;
extern RPC_IF_HANDLE catdb_s_ifspec;

void *WINAPI MIDL_user_allocate(size_t size);
void WINAPI MIDL_user_free(void *p);
void CatDbCleanup(void);

#endif
