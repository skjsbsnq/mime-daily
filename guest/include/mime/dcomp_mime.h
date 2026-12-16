/*
 * private dcomp.dll extension: reads back the frame last composed into a target's window, which the host shows but
 * a program cannot read from the window itself.
 */
#ifndef MIME_DCOMP_MIME_H
#define MIME_DCOMP_MIME_H

#include <mime/win32/d3d11.h>
#include <mime/win32/dcomp.h>

typedef struct IMimeDCompositionDevice IMimeDCompositionDevice;
#define IMimeDCompositionDevice_METHODS(T)                                                                             \
    MIME_IUNKNOWN_METHODS(T)                                                                                           \
    /* BGRA bytes of a rectangle of the target's last frame; S_FALSE when nothing was composed yet. */               \
    HRESULT(STDMETHODCALLTYPE *ReadTarget)(T * This, IDCompositionTarget * target, const RECT *rect, void *pixels,     \
                                           UINT pitch);
MIME_COM_INTERFACE(IMimeDCompositionDevice)
MIME_DEFINE_GUID(IID_IMimeDCompositionDevice, 0x5A0E2C8B, 0x91D3, 0x4C6E, 0xA4, 0x17, 0x6B, 0xD2, 0xF3, 0x08, 0x7E, 0x51);

typedef struct IMimeCompositionVisualCapture IMimeCompositionVisualCapture;
#define IMimeCompositionVisualCapture_METHODS(T)                                                                       \
    MIME_IUNKNOWN_METHODS(T)                                                                                           \
    HRESULT(STDMETHODCALLTYPE *GetSize)(T * This, INT32 * width, INT32 * height);                                      \
    HRESULT(STDMETHODCALLTYPE *IsClosed)(T * This, BOOL * closed);                                                     \
    HRESULT(STDMETHODCALLTYPE *Render)(T * This, ID3D11Texture2D * target, UINT64 * serial, INT32 * width,             \
                                       INT32 * height);
MIME_COM_INTERFACE(IMimeCompositionVisualCapture)
MIME_DEFINE_GUID(IID_IMimeCompositionVisualCapture, 0x7E4A1C32, 0x8B15, 0x4E91, 0x9F, 0x24, 0xC6, 0x3D, 0xA8, 0x10,
                 0x5B, 0x73);

#endif
