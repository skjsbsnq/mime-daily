#pragma once
#include "../ntos.h"

#define STATUS_BUFFER_ALL_ZEROS_ ((NTSTATUS)0x00000117L)
#define STATUS_BAD_COMPRESSION_BUFFER_ ((NTSTATUS)0xC0000242L)
#define STATUS_UNSUPPORTED_COMPRESSION_ ((NTSTATUS)0xC000025FL)
#define STATUS_WORKSPACE_MISALIGNED_ ((NTSTATUS)0xC0000474L)

#define COMPRESSION_ENGINE_MAXIMUM_ 0x0100

typedef NTSTATUS (*RTLP_COMPRESS)(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size,
                                  ULONG *final, PVOID workspace);
typedef NTSTATUS (*RTLP_DECOMPRESS)(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                                    PVOID workspace);

NTSTATUS RtlpCompressLznt1(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size, ULONG *final,
                           PVOID workspace);
NTSTATUS RtlpDecompressLznt1(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                             PVOID workspace);
NTSTATUS RtlpCompressXpress(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size, ULONG *final,
                            PVOID workspace);
NTSTATUS RtlpDecompressXpress(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                              PVOID workspace);
NTSTATUS RtlpCompressXpressHuff(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size,
                                ULONG *final, PVOID workspace);
NTSTATUS RtlpDecompressXpressHuff(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                                  PVOID workspace);
