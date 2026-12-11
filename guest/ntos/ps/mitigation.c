/*
 * process mitigation policies. kernelbase repacks the two creation flag words of CreateProcess as the mitigation
 * options attribute, and the flag word of each PROCESS_MITIGATION_POLICY class is derived here. a policy can be
 * turned on but never off.
 *
 * Enforced policies here include the dynamic code and child process bans and
 * runtime MicrosoftSignedOnly for user-mode image views.
 */
#include "../ntos.h"

#define STATUS_DYNAMIC_CODE_BLOCKED ((NTSTATUS)0xC0000604L)

static const MIME_MITIGATION_FIELD g_fields[] = {MIME_MITIGATION_FIELDS};

/* converts the kernel's option layout back to the program's two flag words. */
void PspUnpackMitigationOptions(const ULONG64 map[3], ULONG64 flags[2])
{
    flags[0] = flags[1] = 0;
    ULONG dep = map[0] & 3;
    if (dep == 1)
        flags[0] |= 1;
    else if (dep == 3)
        flags[0] |= 3;
    if (((map[0] >> 4) & 3) == 1)
        flags[0] |= 4;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_fields); i++) {
        const MIME_MITIGATION_FIELD *f = &g_fields[i];
        flags[f->Word] |= ((map[f->KernelWord] >> f->KernelShift) & 3) << f->Shift;
    }
}

static ULONG field(const ULONG64 *flags, ULONG word, ULONG shift)
{
    return (ULONG)(flags[word] >> shift) & 3;
}

/* fills the flag word of every policy class from the creation flags. */
static void derive(PEPROCESS process)
{
    const ULONG64 *w = process->MitigationFlags;
    ULONG *p = process->MitigationPolicy;
    ULONG relocate = field(w, 0, 8), code = field(w, 0, 36);
    p[MIME_POLICY_ASLR] = (field(w, 0, 16) == 1 ? MIME_ASLR_BOTTOM_UP : 0) |
                          (relocate == 1 || relocate == 3 ? MIME_ASLR_FORCE_RELOCATE : 0) |
                          (field(w, 0, 20) == 1 ? MIME_ASLR_HIGH_ENTROPY : 0) |
                          (relocate == 3 ? MIME_ASLR_DISALLOW_STRIPPED : 0);
    p[MIME_POLICY_DYNAMIC_CODE] = (code == 1 || code == 3 ? MIME_DYNAMIC_CODE_PROHIBIT : 0) |
                                  (code == 3 ? MIME_DYNAMIC_CODE_THREAD_OPT_OUT : 0) |
                                  (field(w, 1, 20) == 1 ? MIME_DYNAMIC_CODE_REMOTE_DOWNGRADE : 0);
    p[MIME_POLICY_STRICT_HANDLE_CHECK] =
        field(w, 0, 24) == 1 ? MIME_STRICT_HANDLE_RAISE | MIME_STRICT_HANDLE_PERMANENT : 0;
    p[MIME_POLICY_SYSTEM_CALL_DISABLE] = field(w, 0, 28) == 1 ? MIME_SYSTEM_CALL_DISABLE_WIN32K : 0;
    p[MIME_POLICY_EXTENSION_POINT_DISABLE] = field(w, 0, 32) == 1 ? MIME_EXTENSION_POINT_DISABLE : 0;
    /* Only installed enforcement can contribute to these public policy words. */
    p[MIME_POLICY_CONTROL_FLOW_GUARD] = 0;
    p[MIME_POLICY_SIGNATURE] = 0;
    p[MIME_POLICY_FONT_DISABLE] = field(w, 0, 48) == 1 ? MIME_FONT_DISABLE_NONSYSTEM : 0;
    p[MIME_POLICY_IMAGE_LOAD] = (field(w, 0, 52) == 1 ? MIME_IMAGE_LOAD_NO_REMOTE : 0) |
                                (field(w, 0, 56) == 1 ? MIME_IMAGE_LOAD_NO_LOW_LABEL : 0) |
                                (field(w, 0, 60) == 1 ? MIME_IMAGE_LOAD_PREFER_SYSTEM32 : 0);
    p[MIME_POLICY_SIDE_CHANNEL_ISOLATION] = (field(w, 1, 16) == 1 ? MIME_SIDE_CHANNEL_SMT_BRANCH : 0) |
                                            (field(w, 1, 24) == 1 ? MIME_SIDE_CHANNEL_SPECULATIVE_STORE : 0);
}

/*
 * a field the creator left alone is inherited from the parent. the rest is the creator's, unless the parent marked
 * its own field with the third bit.
 */
NTSTATUS PspResolveMitigationOptions(PEPROCESS parent, const ULONG64 requested[3], ULONG64 result[3])
{
    memset(result, 0, 3 * sizeof(*result));
    for (ULONG i = 0; i < 40; i++) {
        ULONG shift = (4 * i) & 63, word = (4 * i) >> 6;
        ULONG inherited = parent ? (ULONG)(parent->MitigationMap[word] >> shift) & 0xF : 0;
        ULONG own = (ULONG)(requested[word] >> shift) & 0xF;
        ULONG field = (inherited & 4) || !(own & 3) ? inherited : own;
        result[word] |= (ULONG64)field << shift;
    }
    /* Values 1 and 3 request enforcement, including CFG export suppression
     * and the Store exception to the Microsoft-only signature policy. */
    const ULONG64 cfg_and_signature = (1ull << 40) | (1ull << 44);
    const ULONG64 strict_cfg = 1ull << 8;
    if (((result[0] | requested[0]) & cfg_and_signature) || ((result[1] | requested[1]) & strict_cfg))
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

void PspApplyMitigationOptions(PEPROCESS process, const ULONG64 effective[3])
{
    memcpy(process->MitigationMap, effective, sizeof(process->MitigationMap));
    PspUnpackMitigationOptions(effective, process->MitigationFlags);
    derive(process);
}

void PspApplyChildProcessPolicy(PEPROCESS process, ULONG policy)
{
    process->ChildProcessPolicy = policy;
    process->MitigationPolicy[MIME_POLICY_CHILD_PROCESS] =
        (policy & MIME_CHILD_PROCESS_RESTRICTED ? MIME_CHILD_PROCESS_NO_CREATION : 0) |
        (policy & MIME_CHILD_PROCESS_RESTRICTED_UNLESS_SECURE ? MIME_CHILD_PROCESS_ALLOW_SECURE : 0);
}

static BOOLEAN valid_flags(ULONG policy, ULONG flags)
{
    static const ULONG masks[MIME_POLICY_COUNT] = {
        [MIME_POLICY_ASLR] = 0xF,
        [MIME_POLICY_DYNAMIC_CODE] = 0xF,
        [MIME_POLICY_STRICT_HANDLE_CHECK] = 0x3,
        [MIME_POLICY_SYSTEM_CALL_DISABLE] = 0x3,
        [MIME_POLICY_EXTENSION_POINT_DISABLE] = 0x3,
        [MIME_POLICY_CONTROL_FLOW_GUARD] = 0x7,
        [MIME_POLICY_SIGNATURE] = 0x1F,
        [MIME_POLICY_FONT_DISABLE] = 0x3,
        [MIME_POLICY_IMAGE_LOAD] = 0x1F,
        [MIME_POLICY_CHILD_PROCESS] = 0x7,
        [MIME_POLICY_SIDE_CHANNEL_ISOLATION] = 0x1F,
        [MIME_POLICY_USER_SHADOW_STACK] = 0x3FF,
        [MIME_POLICY_REDIRECTION_TRUST] = 0x3,
    };
    return policy < MIME_POLICY_COUNT && !(flags & ~masks[policy]);
}

/*
 * NtSetInformationProcess(ProcessMitigationPolicy). only policies a program may set after start are taken, and only
 * for itself, except that a thread may change the dynamic code policy of another process that allows a downgrade.
 */
NTSTATUS PspSetMitigationPolicy(HANDLE handle, PVOID info, ULONG length)
{
    if (length != 8)
        return STATUS_INFO_LENGTH_MISMATCH;
    ULONG request[2];
    NTSTATUS status = KiCopyFromUser(request, info, sizeof(request));
    if (!NT_SUCCESS(status))
        return status;
    ULONG policy = request[0], flags = request[1];
    if (handle != NtCurrentProcess() && policy != MIME_POLICY_DYNAMIC_CODE)
        return STATUS_INVALID_PARAMETER;
    switch (policy) {
    case MIME_POLICY_ASLR:
    case MIME_POLICY_DYNAMIC_CODE:
    case MIME_POLICY_STRICT_HANDLE_CHECK:
    case MIME_POLICY_SYSTEM_CALL_DISABLE:
    case MIME_POLICY_EXTENSION_POINT_DISABLE:
    case MIME_POLICY_CONTROL_FLOW_GUARD:
    case MIME_POLICY_SIGNATURE:
    case MIME_POLICY_FONT_DISABLE:
    case MIME_POLICY_IMAGE_LOAD:
    case MIME_POLICY_CHILD_PROCESS:
    case MIME_POLICY_SIDE_CHANNEL_ISOLATION:
    case MIME_POLICY_USER_SHADOW_STACK:
    case MIME_POLICY_REDIRECTION_TRUST:
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    if (!valid_flags(policy, flags))
        return STATUS_INVALID_PARAMETER;
    /* opting out and downgrading only make sense together with the ban. */
    if (policy == MIME_POLICY_DYNAMIC_CODE) {
        if (!(flags & MIME_DYNAMIC_CODE_PROHIBIT) && (flags & (MIME_DYNAMIC_CODE_THREAD_OPT_OUT | MIME_DYNAMIC_CODE_REMOTE_DOWNGRADE)))
            return STATUS_INVALID_PARAMETER;
    }
    PEPROCESS process;
    status = PsReferenceProcessHandle(handle, PROCESS_SET_INFORMATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    BOOLEAN signature = policy == MIME_POLICY_SIGNATURE;
    /* Serialize activation with image admission and publication. Always take
     * the address space lock before the dispatcher lock. */
    if (signature)
        MiLockAddressSpace(&process->AddressSpace);
    /* Serialize the decision and its update so a concurrent setter cannot
     * discard protections enabled since it read the policy. */
    ULONG64 lock = KiAcquireDispatcherLock();
    ULONG *word = &process->MitigationPolicy[policy];
    ULONG current = __atomic_load_n(word, __ATOMIC_RELAXED);
    if ((policy == MIME_POLICY_CONTROL_FLOW_GUARD && flags) || (signature && (flags & ~MIME_SIGNATURE_MICROSOFT_ONLY))) {
        status = STATUS_NOT_SUPPORTED;
    } else if (policy == MIME_POLICY_DYNAMIC_CODE && process != PsCurrentProcess()) {
        /* another process may only have its ban lifted, and only if it allows that. */
        if ((current & MIME_DYNAMIC_CODE_REMOTE_DOWNGRADE) && !(flags & MIME_DYNAMIC_CODE_PROHIBIT))
            __atomic_store_n(word, current & MIME_DYNAMIC_CODE_REMOTE_DOWNGRADE, __ATOMIC_RELEASE);
        else
            status = STATUS_ACCESS_DENIED;
    } else if (current & ~flags) {
        /* a policy that is on cannot be turned off. */
        status = STATUS_ACCESS_DENIED;
    } else {
        if (policy == MIME_POLICY_CHILD_PROCESS && (flags & MIME_CHILD_PROCESS_NO_CREATION))
            process->ChildProcessPolicy |= MIME_CHILD_PROCESS_RESTRICTED;
        __atomic_store_n(word, current | flags, __ATOMIC_RELEASE);
    }
    KiReleaseDispatcherLock(lock);
    if (signature)
        MiUnlockAddressSpace(&process->AddressSpace);
    ObDereferenceObject(process);
    return status;
}

/* NtQueryInformationProcess: the class comes in, its flag word goes out. */
NTSTATUS PspQueryMitigationPolicy(PEPROCESS process, PVOID info, ULONG length, PULONG returned)
{
    if (length != 8)
        return STATUS_INFO_LENGTH_MISMATCH;
    ULONG request[2];
    NTSTATUS status = KiCopyFromUser(request, info, sizeof(request));
    if (!NT_SUCCESS(status))
        return status;
    ULONG policy = request[0];
    switch (policy) {
    case MIME_POLICY_ASLR:
    case MIME_POLICY_DYNAMIC_CODE:
    case MIME_POLICY_STRICT_HANDLE_CHECK:
    case MIME_POLICY_SYSTEM_CALL_DISABLE:
    case MIME_POLICY_EXTENSION_POINT_DISABLE:
    case MIME_POLICY_CONTROL_FLOW_GUARD:
    case MIME_POLICY_SIGNATURE:
    case MIME_POLICY_FONT_DISABLE:
    case MIME_POLICY_IMAGE_LOAD:
    case MIME_POLICY_SYSTEM_CALL_FILTER:
    case MIME_POLICY_PAYLOAD_RESTRICTION:
    case MIME_POLICY_CHILD_PROCESS:
    case MIME_POLICY_SIDE_CHANNEL_ISOLATION:
    case MIME_POLICY_USER_SHADOW_STACK:
    case MIME_POLICY_REDIRECTION_TRUST:
    case MIME_POLICY_USER_POINTER_AUTH:
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    request[1] = __atomic_load_n(&process->MitigationPolicy[policy], __ATOMIC_ACQUIRE);
    status = KiCopyToUser(info, request, sizeof(request));
    if (NT_SUCCESS(status) && returned) {
        ULONG size = sizeof(request);
        status = KiCopyToUser(returned, &size, sizeof(size));
    }
    return status;
}

/* NtSetInformationThread(ThreadDynamicCodePolicyInfo). */
NTSTATUS PspSetThreadDynamicCodePolicy(PETHREAD thread, PVOID info, ULONG length)
{
    ULONG value;
    if (length != sizeof(ULONG))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = KiCopyFromUser(&value, info, sizeof(value));
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS process = (PEPROCESS)thread->Tcb.Process;
    if (value > MIME_THREAD_DYNAMIC_CODE_ALLOW)
        return STATUS_INVALID_PARAMETER;
    /* a thread may only opt itself out, and only of a ban that allows it. */
    if (thread != PsCurrentThread())
        return STATUS_INVALID_PARAMETER;
    ULONG policy = __atomic_load_n(&process->MitigationPolicy[MIME_POLICY_DYNAMIC_CODE], __ATOMIC_ACQUIRE);
    if (value && !(policy & MIME_DYNAMIC_CODE_THREAD_OPT_OUT))
        return STATUS_ACCESS_DENIED;
    thread->DynamicCodeAllowed = value != 0;
    return STATUS_SUCCESS;
}

/* TRUE when the calling thread may not make memory of target executable that was not code. */
BOOLEAN PsDynamicCodeBlocked(PEPROCESS target)
{
    ULONG policy = __atomic_load_n(&target->MitigationPolicy[MIME_POLICY_DYNAMIC_CODE], __ATOMIC_ACQUIRE);
    if (!(policy & MIME_DYNAMIC_CODE_PROHIBIT))
        return FALSE;
    return !((policy & MIME_DYNAMIC_CODE_THREAD_OPT_OUT) && PsCurrentThread()->DynamicCodeAllowed);
}
