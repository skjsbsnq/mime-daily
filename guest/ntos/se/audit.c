#include "se.h"
#include <mime/ntaudit.h>
#include <mime/ntrtlsec.h>

enum {
    AdtNone = 0, AdtString, AdtFileSpec, AdtUlong, AdtSid, AdtLogonId, AdtNoLogonId, AdtAccessMask, AdtPrivs,
    AdtObjectTypes, AdtHexUlong, AdtPtr, AdtTime, AdtGuid, AdtLuid, AdtHexInt64, AdtStringList, AdtSidList,
    AdtDuration, AdtUserAccountControl, AdtNoUac, AdtMessage, AdtDateTime, AdtSockAddr, AdtSD, AdtLogonHours,
    AdtLogonIdNoSid, AdtUlongNoConv, AdtSockAddrNoPort, AdtAccessReason, AdtStagingReason, AdtResourceAttribute,
    AdtClaims, AdtLogonIdAsSid, AdtMultiSzString, AdtLogonIdEx,
};

/* SeSetAuditParameter: the entry of the index takes the value, or the address of it, and its length. */
NTSTATUS NTAPI SeSetAuditParameter(PSE_ADT_PARAMETER_ARRAY parameters, ULONG type, ULONG index, PVOID data)
{
    if (!parameters || index >= SE_MAX_AUDIT_PARAMETERS ||
        (!data && type != AdtNone && type != AdtNoLogonId && type != AdtPtr && type != AdtPrivs))
        return STATUS_INVALID_PARAMETER;
    SE_ADT_PARAMETER_ARRAY_ENTRY entry = {};
    SE_ADT_PARAMETER_ARRAY_ENTRY *e = &entry;
    ULONG length = 0;
    switch (type) {
    case AdtNone:
    case AdtNoLogonId:
        break;
    case AdtString:
    case AdtFileSpec:
    case AdtMultiSzString:
        if (((PUNICODE_STRING)data)->Length > ((PUNICODE_STRING)data)->MaximumLength ||
            (((PUNICODE_STRING)data)->Length & 1) || (((PUNICODE_STRING)data)->Length && !((PUNICODE_STRING)data)->Buffer))
            return STATUS_INVALID_PARAMETER;
        length = *(PUSHORT)data + sizeof(UNICODE_STRING);
        e->Address = data;
        break;
    case AdtUlong:
    case AdtHexUlong:
    case AdtUlongNoConv:
    case AdtMessage:
        e->Data[0] = *(PULONG)data;
        length = 4;
        break;
    case AdtSid:
        if (!RtlValidSid(data))
            return STATUS_INVALID_PARAMETER;
        length = RtlLengthSid(data);
        e->Address = data;
        break;
    case AdtLogonId:
    case AdtTime:
    case AdtLuid:
    case AdtHexInt64:
    case AdtDuration:
    case AdtDateTime:
    case AdtLogonIdEx:
    case AdtLogonIdNoSid:
        e->Data[0] = *(PULONG64)data;
        length = 8;
        break;
    case AdtAccessMask:
    case AdtObjectTypes:
    case AdtStringList:
    case AdtSidList:
    case AdtUserAccountControl:
    case AdtNoUac:
        return STATUS_NOT_SUPPORTED;
    case AdtPrivs:
        if (data && *(PULONG)data > (0xffffffffu - 8) / 12)
            return STATUS_INVALID_PARAMETER;
        length = data ? 8 + 12 * *(PULONG)data : 0;
        e->Address = data;
        break;
    case AdtPtr:
        e->Data[0] = (ULONG_PTR)data;
        length = 8;
        break;
    case AdtGuid:
        length = 16;
        e->Address = data;
        break;
    case AdtSockAddr:
    case AdtSockAddrNoPort:
        length = *(PUSHORT)data == 23 ? 28 : *(PUSHORT)data == 33 ? 14 : 16;
        e->Address = data;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    e->Type = type;
    e->Length = length;
    parameters->Parameters[index] = entry;
    return STATUS_SUCCESS;
}

/* the checks windows makes before it hands the record to the local security authority. */
NTSTATUS NTAPI SeReportSecurityEventWithSubCategory(ULONG flags, PUNICODE_STRING source, PSID user,
                                                    PSE_ADT_PARAMETER_ARRAY parameters, ULONG subcategory)
{
    if (flags || !source || !source->Buffer || !source->Length || !parameters || subcategory - 100 > 0x3B ||
        parameters->ParameterCount > 0x1C || !(parameters->Type & 0x18))
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS NTAPI SeReportSecurityEvent(ULONG flags, PUNICODE_STRING source, PSID user, PSE_ADT_PARAMETER_ARRAY parameters)
{
    if (flags || !source || !source->Buffer || !source->Length || !parameters || parameters->ParameterCount > 0x1C)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}
