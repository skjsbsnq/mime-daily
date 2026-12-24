#define NETBIOSAPI DECLSPEC_EXPORT
#include <mime/win32/nb30.h>

UCHAR WINAPI Netbios(PNCB ncb)
{
    if (!ncb)
        return NRC_INVADDRESS;
    UCHAR status;
    switch (ncb->ncb_command) {
    case NCBENUM:
        if (!ncb->ncb_buffer)
            status = NRC_BADDR;
        else if (ncb->ncb_length < sizeof(LANA_ENUM))
            status = NRC_BUFLEN;
        else {
            memset(ncb->ncb_buffer, 0, sizeof(LANA_ENUM));
            status = NRC_GOODRET;
        }
        break;
    case NCBRESET:
        status = (ncb->ncb_lana_num == 0) ? NRC_GOODRET : NRC_BRIDGE;
        break;
    case NCBASTAT:
        status = NRC_BRIDGE;
        break;
    default:
        status = NRC_ILLCMD;
        break;
    }
  ncb->ncb_retcode = status;
  ncb->ncb_cmd_cplt = status;
  return status;
}

#define NRC_NORES_   0x09
#define NRC_DUPNAME_ 0x0d
#define NRC_NAMTFUL_ 0x0e
#define NRC_ACTSES_  0x0f
#define NRC_NOCALL_  0x12
#define NRC_NOWILD_  0x14
#define NRC_INUSE_   0x15
#define NRC_NAMERR_  0x16
#define NRC_NAMCONF_ 0x19

NETBIOSAPI DWORD WINAPI NetpNetBiosStatusToApiStatus(UCHAR netbios_status)
{
  switch (netbios_status) {
  case NRC_GOODRET:
    return 0;
  case NRC_NORES_:
    return 2105;
  case NRC_DUPNAME_:
    return 2276;
  case NRC_NAMTFUL_:
    return 2277;
  case NRC_ACTSES_:
    return 2298;
  case NRC_NOCALL_:
    return ERROR_REM_NOT_LIST;
  case NRC_NOWILD_:
    return 2273;
  case NRC_INUSE_:
  case 0x17:
    return ERROR_INVALID_PARAMETER;
  case NRC_NAMERR_:
  case NRC_NAMCONF_:
    return 2297;
  default:
    return 2136;
  }
}

NETBIOSAPI DWORD WINAPI NetpNetBiosReset(UCHAR lana_num)
{
  NCB ncb;
  memset(&ncb, 0, sizeof(ncb));
  ncb.ncb_command = NCBRESET;
  ncb.ncb_lana_num = lana_num;
  ncb.ncb_callname[0] = 24;
  ncb.ncb_callname[2] = 16;

  UCHAR ret = Netbios(&ncb);
  return NetpNetBiosStatusToApiStatus(ret);
}
