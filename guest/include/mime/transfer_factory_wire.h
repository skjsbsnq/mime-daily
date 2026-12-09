#ifndef MIME_TRANSFER_FACTORY_WIRE_H
#define MIME_TRANSFER_FACTORY_WIRE_H

#define XFER_BITS_PIPE L"\\\\.\\pipe\\Mime.BITS.Factory.v1"
#define XFER_DO_PIPE L"\\\\.\\pipe\\Mime.DoSvc.Factory.v1"
#define XFER_FACTORY_MARKER 0x31524658u /* XFR1 */
#define XFER_OBJREF_MAX 320
#define XFER_FACTORY_ACCESS (FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE)
#define XFER_FACTORY_TIMEOUT_MS 8000u

typedef struct XFER_FACTORY_PACKET {
    DWORD marker;
    DWORD size;
    BYTE objref[XFER_OBJREF_MAX];
} XFER_FACTORY_PACKET;

static_assert(sizeof(XFER_FACTORY_PACKET) == 328, "fixed x86/x64 factory packet");

#endif
