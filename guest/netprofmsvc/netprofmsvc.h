#ifndef MIME_NETPROFMSVC_H
#define MIME_NETPROFMSVC_H

#include <mime/win32/winsock2.h>
#include <mime/win32/ws2tcpip.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/iphlpapi.h>
#include <mime/nlm_wire.h>

MIME_DEFINE_GUID(CLSID_NetworkListManagerService, 0xA47979D2, 0xC419, 0x11D9, 0xA5, 0xB4, 0x00, 0x11, 0x85, 0xAD, 0x2B,
                 0x89);
MIME_DEFINE_GUID(IID_INetworkListManagerPrivate, 0xD0074FFD, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_IEnumNetworkInterfacePrivate, 0xBCD1DE7E, 0x2DB1, 0x418B, 0xB0, 0x47, 0x4A, 0x74, 0xE1, 0x01, 0xF8,
                 0xC1);
MIME_DEFINE_GUID(IID_INetworkInterfacePrivate, 0x2A1C9EB2, 0xDF62, 0x4154, 0xB8, 0x00, 0x63, 0x27, 0x8F, 0xCB, 0x80,
                 0x37);
MIME_DEFINE_GUID(IID_INotifyNetworkListManagerEventsPrivate, 0x1299CF18, 0xC4F5,
                 0x4B6A, 0xBB, 0x0F, 0x22, 0x99, 0xF0, 0x39, 0x8E, 0x27);
MIME_DEFINE_GUID(IID_INotifyNetworkEventsPrivate, 0x22D2E146, 0x1A68, 0x40B8,
                 0x94, 0x9C, 0x8F, 0xD8, 0x48, 0xB4, 0x15, 0xE6);
MIME_DEFINE_GUID(IID_INotifyNetworkSignatureEventsPrivate, 0x7D38BA91, 0x7859,
                 0x41D1, 0x98, 0x4C, 0x83, 0x5A, 0x42, 0xD7, 0xD3, 0x8C);
MIME_DEFINE_GUID(IID_INotifyNetworkInterfaceEventsPrivate, 0x2ABC0864, 0x9677,
                 0x42E5, 0x88, 0x2A, 0xD4, 0x15, 0xC5, 0x56, 0xC2, 0x84);
MIME_DEFINE_GUID(IID_INotifyNetworkGlobalCostEventsPrivate, 0x733B7764, 0x5C0C,
                 0x4AD6, 0xBB, 0x4B, 0xD0, 0x58, 0x5E, 0x99, 0x3E, 0x0E);
MIME_DEFINE_GUID(IID_INotifyNetworkGlobalStateEventsPrivate, 0x733B7764, 0x5C0C,
                 0x4AD6, 0xBB, 0x4B, 0xD0, 0x58, 0x5E, 0x99, 0x3E, 0x0F);

#ifndef CONNECT_E_NOCONNECTION
#define CONNECT_E_NOCONNECTION ((HRESULT)0x80040200L)
#define CONNECT_E_CANNOTCONNECT ((HRESULT)0x80040202L)
#endif

/* The bits of a connectivity state, the ones of WNF_NLM_GLOBAL_CONNECTIVITY_STATE. */
#define NP_STATE_CONNECTED     MIME_NP_STATE_CONNECTED
#define NP_STATE_IPV4_LOCAL    MIME_NP_STATE_IPV4_LOCAL
#define NP_STATE_IPV4_INTERNET MIME_NP_STATE_IPV4_INTERNET
#define NP_STATE_IPV6_LOCAL    MIME_NP_STATE_IPV6_LOCAL
#define NP_STATE_IPV6_INTERNET MIME_NP_STATE_IPV6_INTERNET
#define NP_COST_UNRESTRICTED   MIME_NLM_COST_UNRESTRICTED

HRESULT NpManagerCreate(REFIID iid, void **out);
void NpDisconnectObjects(void);

/* Service lifecycle and IPC entry points. */
void NpStateInit(HANDLE stop_event);
void NpStateShutdown(void);
void NpStateNotifyChange(BOOL force_probe);
BOOL NpBuildSnapshot(MIME_NLM_RESP *resp, BOOL force_probe);
HRESULT NpSetProfileProperty(HANDLE pipe, uint32_t op, const MIME_NLM_GUID *network_id, uint32_t param,
                             const uint16_t *text);
BOOL NpWaitForChange(uint64_t since_gen, uint32_t timeout_ms, MIME_NLM_RESP *resp);

#endif
