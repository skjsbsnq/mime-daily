"""Exercise the guest's actual shutdown drain with a simulated process and clock.

The fixture only runs on the host; NT objects, file flushes and hypercalls are
stubs. Pass a source directory to run the same cases against an older tree.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
source = (root / 'guest/ntos/ps/shutdown.c').read_text()
code = source[source.index('/* ------------------------------------------------------------------ the machine */'):
              source.index('static void finish(')]

prefix = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int32_t NTSTATUS;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int64_t LONGLONG;
typedef uintptr_t ULONG_PTR;
typedef bool BOOLEAN;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct LIST_ENTRY { struct LIST_ENTRY *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef struct EPROCESS {
    LIST_ENTRY ActiveProcessLinks;
    BOOLEAN SystemProcess, Exited, Terminating;
    ULONG_PTR UniqueProcessId;
    const char *ImageFileName;
    unsigned refs, terminations;
    int Pcb;
} EPROCESS, *PEPROCESS;
#define CONTAINING_RECORD(p, T, member) ((T *)((char *)(p) - offsetof(T, member)))
#define TRUE true
#define FALSE false
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_CANCELLED ((NTSTATUS)0xC0000120u)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_TIMEOUT ((NTSTATUS)0x102u)
#define STATUS_SYSTEM_SHUTDOWN ((NTSTATUS)0xC00002EBu)
#define STATUS_SHUTDOWN_IN_PROGRESS ((NTSTATUS)0xC00002FEu)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185u)
#define MX_SHUTDOWN_IMMEDIATE 1
#define MIME_HC_HALT 1
#define MIME_HC_FS_SYNC 2
#define MIME_HC_BOOT_DRIVER 3
#define MIME_FS_VOLUME_SYSTEM 4
#define ShutdownReboot 1
#define ShutdownPowerOff 2
#define Executive 0
#define KernelMode 0

typedef struct {
    BOOLEAN NotifyHost, Replaced;
    ULONG Control;
    char RequesterName[16];
    bool Cancel, Expire;
} SHUTDOWN_REQUEST;
static SHUTDOWN_REQUEST request;
static struct {
    int Lock;
    BOOLEAN Stopping, NotifyDrainHost;
    SHUTDOWN_REQUEST *Current, *Replacing;
    ULONG Control;
    char RequesterName[16];
} g;
static LIST_ENTRY PsActiveProcessHead;
static EPROCESS system, service;
static ULONG64 clock_ms, service_exit, first_flush_at, second_flush_at;
static NTSTATUS failed, buffered_error;
static unsigned flushes, failures;
static bool post_flush_failure;
static char trace[32], diagnostic[160];
static jmp_buf halt;

static void record(char step)
{
    size_t at = strlen(trace);
    assert(at + 1 < sizeof(trace));
    trace[at] = step;
    trace[at + 1] = 0;
}
static ULONG64 now_ms(void) { return clock_ms; }
static PEPROCESS PsCurrentProcess(void) { return &system; }
static ULONG64 KiAcquireDispatcherLock(void) { return 0; }
static void KiReleaseDispatcherLock(ULONG64 held) { (void)held; }
static void ExAcquireFastMutex(int *m) { (void)m; }
static void ExReleaseFastMutex(int *m) { (void)m; }
static int32_t KeSetEvent(bool *event, int32_t increment, BOOLEAN wait)
{
    assert(!increment && !wait && !*event);
    *event = true;
    return 0;
}
static void ObReferenceObject(PEPROCESS p) { ++p->refs; }
static void ObDereferenceObject(PEPROCESS p) { assert(p->refs); --p->refs; }
static void KiLogPrintf(const char *format, ...)
{
    if (strncmp(format, "shutdown: still waiting", 23))
        return;
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(diagnostic, sizeof(diagnostic), format, arguments);
    va_end(arguments);
}
static void PspTerminateProcess(PEPROCESS p, NTSTATUS status)
{
    assert(p == &service && status == STATUS_SYSTEM_SHUTDOWN);
    p->Terminating = true;
    ++p->terminations;
}
static NTSTATUS KeWaitForSingleObject(void *object, int reason, int mode, bool alertable, const LARGE_INTEGER *t)
{
    assert(object == &service.Pcb && service.Terminating && service.refs == 1);
    assert(reason == Executive && mode == KernelMode && !alertable);
    assert(t->QuadPart < 0 && t->QuadPart >= -500000);
    ULONG64 until = clock_ms + (ULONG64)(-t->QuadPart / 10000);
    if (service_exit <= until) {
        clock_ms = service_exit;
        service.Exited = true;
        return STATUS_SUCCESS;
    }
    clock_ms = until;
    return STATUS_TIMEOUT;
}
static NTSTATUS MmFlushAllMappedFiles(void)
{
    if (!flushes++)
        first_flush_at = now_ms();
    else
        second_flush_at = now_ms();
    record('M');
    return STATUS_SUCCESS;
}
static NTSTATUS FsWbFlushAll(void)
{
    record('B');
    return post_flush_failure && flushes == 1 ? STATUS_SUCCESS : buffered_error;
}
static void TmShutdownSystem(void) { record('T'); }
static NTSTATUS CmpJournalShutdown(void) { record('J'); return STATUS_SUCCESS; }
static void reset_taken(void) { record('R'); }
static NTSTATUS MimeFsHostStatus(ULONG64 value, bool writing) { (void)writing; return (NTSTATUS)value; }
static ULONG64 HalHypercallUnlocked(unsigned op, ULONG64 verb, ULONG64 status, ...)
{
    if (op == MIME_HC_BOOT_DRIVER) {
        assert(verb == 4);
#ifdef REQUEST_DRAIN
        assert(g.Stopping && g.NotifyDrainHost && !request.NotifyHost);
#endif
        record('F');
        failed = (NTSTATUS)status;
    } else {
        assert(op == MIME_HC_FS_SYNC && verb == MIME_FS_VOLUME_SYSTEM);
        record('S');
    }
    return 0;
}
static void HalHypercall(unsigned op, ...)
{
    assert(op == MIME_HC_HALT);
    record('H');
    longjmp(halt, 1);
}
static void KiPause(void) { assert(false); }
'''

cases = r'''
static void reset(ULONG64 exit, bool terminating)
{
    memset(&g, 0, sizeof(g));
    request = (SHUTDOWN_REQUEST){.NotifyHost = true};
    g.Current = &request;
    system = (EPROCESS){.SystemProcess = true};
    service = (EPROCESS){.UniqueProcessId = 324, .ImageFileName = "test-service", .Terminating = terminating};
    PsActiveProcessHead = (LIST_ENTRY){&system.ActiveProcessLinks, &service.ActiveProcessLinks};
    system.ActiveProcessLinks = (LIST_ENTRY){&service.ActiveProcessLinks, &PsActiveProcessHead};
    service.ActiveProcessLinks = (LIST_ENTRY){&PsActiveProcessHead, &system.ActiveProcessLinks};
    service_exit = exit;
    clock_ms = first_flush_at = second_flush_at = 0;
    buffered_error = failed = 0;
    post_flush_failure = false;
    flushes = 0;
    trace[0] = diagnostic[0] = 0;
}
static NTSTATUS shutdown_test(BOOLEAN short_drain)
{
    if (setjmp(halt))
        return STATUS_SUCCESS;
#ifdef REQUEST_DRAIN
    if (request.Control & MX_SHUTDOWN_IMMEDIATE)
        return stop_machine(ShutdownPowerOff, short_drain, &request);
#endif
    return CALL_SHUTDOWN(short_drain);
}
static void expect(bool ok, const char *name, NTSTATUS r)
{
    printf("%s %s: status=%08x elapsed=%llu ms phases=%s\n", ok ? "PASS" : "FAIL", name,
           (unsigned)r, (unsigned long long)clock_ms, trace);
    failures += !ok;
}
static bool clean(NTSTATUS r, ULONG64 when)
{
    return NT_SUCCESS(r) && !strcmp(trace, "MBTMBJSH") && !failed && service.Exited && !service.refs &&
           first_flush_at == 0 && second_flush_at == when && clock_ms == when;
}
int main(void)
{
    reset(9973, true);
    NTSTATUS r = shutdown_test(false);
    expect(clean(r, 9973) && !service.terminations, "normal stop lets the observed late service finish", r);
    reset(137, false);
    r = shutdown_test(false);
    expect(clean(r, 137) && service.terminations == 1, "fast stop still finishes immediately and flushes", r);
    reset(20000, true);
    r = shutdown_test(false);
    expect(clean(r, 20000), "completion at the deadline is not reported as busy", r);
    reset(UINT64_MAX, true);
    r = shutdown_test(false);
    expect(r == STATUS_DEVICE_BUSY && failed == r && clock_ms == 20000 && !service.refs && !g.Stopping &&
           !strcmp(trace, "MB" FAILURE_PHASES) && strstr(diagnostic, "process 324"), "genuine stall is bounded and names the blocker", r);
    reset(9973, true);
    request.Control = MX_SHUTDOWN_IMMEDIATE;
    r = shutdown_test(true);
    expect(r == STATUS_DEVICE_BUSY && failed == r && clock_ms >= 5000 && clock_ms < 5100 && !service.refs &&
           !strcmp(trace, "MB" FAILURE_PHASES), "explicit short drain does not inherit the normal wait limit", r);
#ifdef REQUEST_DRAIN
    // A forced direct call takes over and returns the failure to its caller.
    reset(9973, true);
    r = shutdown_test(true);
    expect(r == STATUS_DEVICE_BUSY && !failed && clock_ms == 5000 && !service.refs &&
           !g.Stopping && !g.NotifyDrainHost && !request.NotifyHost && request.Replaced &&
           request.Cancel && request.Expire && !strcmp(trace, "MBR"),
           "direct short drain cancels the worker and returns its own failure", r);
#endif
    reset(137, false);
    buffered_error = STATUS_IO_DEVICE_ERROR;
    r = shutdown_test(false);
    expect(r == buffered_error && failed == r && !strcmp(trace, "MB" FAILURE_PHASES) && !service.terminations && clock_ms == 0,
           "a pre-drain write failure is not hidden and does not halt", r);
    reset(137, true);
    buffered_error = STATUS_IO_DEVICE_ERROR;
    post_flush_failure = true;
    r = shutdown_test(false);
    expect(r == buffered_error && failed == r && clock_ms == 137 && !strcmp(trace, "MBTMB" FAILURE_PHASES) && !service.refs,
           "a post-drain write failure is not hidden and does not halt", r);
    return failures != 0;
}
'''

call = ('#define CALL_SHUTDOWN(short_drain) PsShutdownSystem(ShutdownPowerOff, (short_drain))\n'
        if 'BOOLEAN short_drain' in code else
        '#define CALL_SHUTDOWN(short_drain) PsShutdownSystem(ShutdownPowerOff)\n')
# The request-aware drain resets process state before it notifies the host.
if 'static NTSTATUS stop_machine(' in code:
    call += '#define REQUEST_DRAIN 1\n#define FAILURE_PHASES "RF"\n'
else:
    call += '#define FAILURE_PHASES "FR"\n'
with tempfile.TemporaryDirectory(prefix='mime-shutdown-drain-') as tmp:
    src = Path(tmp) / 'shutdown.c'
    exe = src.with_suffix('')
    src.write_text(call + prefix + code + cases)
    subprocess.run(['clang', '-std=gnu23', '-O1', '-g', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', str(src), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([exe], timeout=8).returncode)
