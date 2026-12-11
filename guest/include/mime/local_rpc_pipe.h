#ifndef MIME_LOCAL_RPC_PIPE_H
#define MIME_LOCAL_RPC_PIPE_H

/* NPFS exposes the requested protection only on a process-bound authority pipe. */
#define MIME_PIPE_GET_RPC_PROTECTION 0x00110030u
#define MIME_PIPE_SET_RPC_PROTECTION 0x0011a000u /* NPFS private function, FILE_WRITE_DATA */
#define MIME_PIPE_RPC_PROTECTION_NAME "MimeRpcProtection"

#define MIME_LSA_RPC_ENDPOINT L"LSARPC_ENDPOINT"
#define MIME_SAM_RPC_ENDPOINT L"samss lpc"
#define MIME_SSP_RPC_ENDPOINT L"lsasspirpc"

/* The local RPC protection request uses the RPC authentication level values. */
#define MIME_PIPE_RPC_CONNECT 2u
#define MIME_PIPE_RPC_INTEGRITY 5u
#define MIME_PIPE_RPC_PRIVACY 6u
#define MIME_PIPE_RPC_STATIC_IDENTITY 0x100u

#endif
