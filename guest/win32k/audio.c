/*
 * audio output streams. a stream is one physically contiguous block of memory
 * mapped in the process and handed to the host, which plays the frames the
 * process writes there, see mime/audio.h. nothing here runs per buffer: the
 * process and the host's output callback only move the header counters.
 * a closed stream's memory stays mapped for the process's next stream, since
 * views are only unmapped with the process.
 */
#include "win32k.h"

#include <mime/audio.h>

NTKERNELAPI PVOID NTAPI PsGetProcessWow64Process(PEPROCESS process);

typedef struct AUDIO_SLOT {
    PVOID Kernel;
    ULONG64 Pa;
    PVOID Section;
    PVOID User;
    PVOID Reservation; /* identity of the pending create call, never dereferenced. */
    ULONG Stream; /* the host stream, 0 while not open. */
    BOOLEAN InUse;
} AUDIO_SLOT;

typedef struct W32AUDIO {
    AUDIO_SLOT Slots[MIME_AUDIO_MAX_STREAMS];
} W32AUDIO;

static void free_slot(AUDIO_SLOT *s)
{
    if (s->Section)
        ObDereferenceObject(s->Section);
    if (s->Kernel)
        MmFreeContiguousPages(s->Kernel, MIME_AUDIO_STREAM_SIZE);
    memset(s, 0, sizeof(*s));
}

static NTSTATUS alloc_slot(AUDIO_SLOT *s)
{
    s->Kernel = MmAllocateContiguousPages(MIME_AUDIO_STREAM_SIZE);
    if (!s->Kernel)
        return STATUS_NO_MEMORY;
    s->Pa = (ULONG64)MmGetPhysicalAddress(s->Kernel).QuadPart;
    NTSTATUS status = MmCreatePhysicalSection(s->Pa, MIME_AUDIO_STREAM_SIZE, &s->Section);
    if (NT_SUCCESS(status))
        status = MmMapSharedSectionUser(s->Section, PsGetCurrentProcess(), &s->User, TRUE);
    if (!NT_SUCCESS(status))
        free_slot(s);
    return status;
}

static void close_stream(AUDIO_SLOT *s)
{
    if (s->Stream)
        HalMimeHypercallUnlocked(MIME_HC_AUDIO_CLOSE, s->Stream, 0, 0, 0, 0, 0, nullptr);
    s->Stream = 0;
}

static NTSTATUS copy_user_ptr(PVOID *dst, PVOID value)
{
    if (PsGetProcessWow64Process(PsGetCurrentProcess())) {
        ULONG v32 = (ULONG)(ULONG_PTR)value;
        return MimeCopyToUser(dst, &v32, sizeof(v32));
    }
    return MimeCopyToUser(dst, &value, sizeof(value));
}

NTSTATUS NTAPI NtGdiMimeAudioCreate(PVOID *base, PULONG index)
{
    NTSTATUS status = STATUS_SUCCESS;
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    if (p && !p->Audio) {
        p->Audio = W32Alloc(sizeof(W32AUDIO));
        if (p->Audio)
            memset(p->Audio, 0, sizeof(W32AUDIO));
    }
    W32AUDIO *a = p ? p->Audio : nullptr;
    ULONG i = 0;
    if (!a)
        status = STATUS_NO_MEMORY;
    else {
        while (i < MIME_AUDIO_MAX_STREAMS && (a->Slots[i].InUse || a->Slots[i].Reservation))
            i++;
        if (i == MIME_AUDIO_MAX_STREAMS)
            status = STATUS_INSUFFICIENT_RESOURCES;
        else if (!a->Slots[i].User)
            status = alloc_slot(&a->Slots[i]);
    }
    PVOID user = nullptr;
    if (NT_SUCCESS(status)) {
        AUDIO_SLOT *s = &a->Slots[i];
        memset(s->Kernel, 0, MIME_AUDIO_HEADER_SIZE);
        /* keep the slot unavailable to controls while copying the two outputs. */
        s->Reservation = &i;
        user = s->User;
    }
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    if (!NT_SUCCESS(copy_user_ptr(base, user)) || !NT_SUCCESS(MimeCopyToUser(index, &i, sizeof(i))))
        status = STATUS_ACCESS_VIOLATION;

    /* only finish this call's reservation. a failed copy leaves the view cached for reuse. */
    UserEnter();
    if (PsGetProcessWin32Process(PsGetCurrentProcess()) == p && p->Audio == a && a->Slots[i].Reservation == &i) {
        AUDIO_SLOT *s = &a->Slots[i];
        s->Reservation = nullptr;
        s->InUse = NT_SUCCESS(status);
    } else if (NT_SUCCESS(status)) {
        status = STATUS_INVALID_HANDLE;
    }
    UserLeave();
    return status;
}

NTSTATUS NTAPI NtGdiMimeAudioControl(ULONG index, ULONG op)
{
    NTSTATUS status = STATUS_SUCCESS;
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    W32AUDIO *a = p ? p->Audio : nullptr;
    AUDIO_SLOT *s = a && index < MIME_AUDIO_MAX_STREAMS && a->Slots[index].InUse ? &a->Slots[index] : nullptr;
    if (!s) {
        status = STATUS_INVALID_HANDLE;
    } else if (op == MIME_AUDIO_OPEN) {
        ULONG64 stream = 0;
        close_stream(s);
        /* the host plays the stream as the program's own, which it tells by its image. */
        ULONG chars = p->ImageChars;
        PWCHAR image = chars ? MmAllocateContiguousPages(sizeof(p->ImagePath)) : nullptr;
        if (image)
            memcpy(image, p->ImagePath, chars * sizeof(WCHAR));
        ULONG64 result = HalMimeHypercall(MIME_HC_AUDIO_OPEN, s->Pa, MIME_AUDIO_STREAM_SIZE, (ULONG_PTR)p->Pid,
                                          image ? (ULONG64)MmGetPhysicalAddress(image).QuadPart : 0, image ? chars : 0, 0,
                                          &stream);
        if (image)
            MmFreeContiguousPages(image, sizeof(p->ImagePath));
        if (result == MIME_HC_STATUS_OK)
            s->Stream = (ULONG)stream;
        else
            status = result == MIME_HC_STATUS_UNSUPPORTED ? STATUS_NOT_SUPPORTED
                     : result == MIME_HC_STATUS_NOT_FOUND ? STATUS_NO_SUCH_DEVICE
                                                          : STATUS_DEVICE_NOT_READY;
    } else if (op == MIME_AUDIO_START || op == MIME_AUDIO_STOP) {
        if (!s->Stream ||
            HalMimeHypercall(MIME_HC_AUDIO_START, s->Stream, op == MIME_AUDIO_START, 0, 0, 0, 0, nullptr) != MIME_HC_STATUS_OK)
            status = STATUS_DEVICE_NOT_READY;
    } else if (op == MIME_AUDIO_OUTPUTS || op == MIME_AUDIO_INPUTS) {
        if (s->Stream)
            status = STATUS_DEVICE_BUSY;
        else if (HalMimeHypercall(MIME_HC_AUDIO_DEVICES, s->Pa, MIME_AUDIO_STREAM_SIZE, op == MIME_AUDIO_INPUTS, 0, 0, 0,
                                  nullptr) != MIME_HC_STATUS_OK)
            status = STATUS_DEVICE_NOT_READY;
    } else if (op == MIME_AUDIO_CLOSE) {
        close_stream(s);
        s->InUse = FALSE;
    } else {
        status = STATUS_INVALID_PARAMETER;
    }
    UserLeave();
    return status;
}

/* the host is done with the memory once each close returns. */
void AudioFreeProcess(W32PROCESS *p)
{
    W32AUDIO *a = p->Audio;
    if (!a)
        return;
    for (ULONG i = 0; i < MIME_AUDIO_MAX_STREAMS; i++) {
        close_stream(&a->Slots[i]);
        free_slot(&a->Slots[i]);
    }
    p->Audio = nullptr;
    W32Free(a);
}
