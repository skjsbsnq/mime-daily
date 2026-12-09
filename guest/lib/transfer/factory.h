#ifndef MIME_TRANSFER_FACTORY_H
#define MIME_TRANSFER_FACTORY_H

#include <mime/win32/objidl.h>
#include <mime/transfer_factory_wire.h>

typedef struct XFER_FACTORY {
    IStream *reference;
    HANDLE pipe;
    HANDLE stop;
    HANDLE event;
    HANDLE thread;
    XFER_FACTORY_PACKET packet;
} XFER_FACTORY;

/* Call start/stop on the same COM-initialized service thread. */
HRESULT XferFactoryStart(XFER_FACTORY *state, LPCWSTR name, IClassFactory *factory);
void XferFactoryStop(XFER_FACTORY *state);

#endif
