/* what guest/lib/crypto takes from the library it is linked into: memory and random bytes. */
#include "advapi32_private.h"
#include <crypto/crypto.h>







static void des_expand_7(const BYTE key7[7], BYTE key8[8])
{
  key8[0] = (BYTE)(key7[0] & 0xFE);
  key8[1] = (BYTE)(((key7[0] << 7) | (key7[1] >> 1)) & 0xFE);
  key8[2] = (BYTE)(((key7[1] << 6) | (key7[2] >> 2)) & 0xFE);
  key8[3] = (BYTE)(((key7[2] << 5) | (key7[3] >> 3)) & 0xFE);
  key8[4] = (BYTE)(((key7[3] << 4) | (key7[4] >> 4)) & 0xFE);
  key8[5] = (BYTE)(((key7[4] << 3) | (key7[5] >> 5)) & 0xFE);
  key8[6] = (BYTE)(((key7[5] << 2) | (key7[6] >> 6)) & 0xFE);
  key8[7] = (BYTE)((key7[6] << 1) & 0xFE);
}

ADVAPI NTSTATUS WINAPI SystemFunction017(
  const BYTE *data, const BYTE *key, BYTE *output)
{
  if (!data || !key || !output) {
    return STATUS_INVALID_PARAMETER;
  }
  BYTE k1[8], k2[8], key7_2[7];
  des_expand_7(key, k1);
  for (int i = 0; i < 7; i++) {
    key7_2[i] = key[(7 + i) % 16];
  }
  des_expand_7(key7_2, k2);

  MimeDes des1, des2;
  mime_des_init(&des1, k1);
  mime_des_init(&des2, k2);
  mime_des_decrypt(&des1, data, output);
  mime_des_decrypt(&des2, data + 8, output + 8);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI SystemFunction019(
  const BYTE *data, const BYTE *key, BYTE *output)
{
  return SystemFunction017(data, key, output);
}
