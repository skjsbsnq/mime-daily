#!/usr/bin/env python3
"""Run production storage and IRP helpers under ASan/UBSan, with Windows-width host header adapters."""
from pathlib import Path
import re, subprocess, sys
r = Path(__file__).resolve().parents[2]
if len(sys.argv) != 2 and not (len(sys.argv) == 3 and sys.argv[2] == '--common-only'):
    raise SystemExit('usage: batch14-storage-host.py OUTPUT_DIRECTORY [--common-only]')
common_only = len(sys.argv) == 3
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
io = (r/'guest/ntos/io/iomgr.c').read_text()
fs = (r/'guest/ntos/io/mimefs.c').read_text()
wdm = (r/'guest/ntos/io/wdmlib.c').read_text()
wmi = (r/'guest/ntos/io/wmi.c').read_text()
wmi_header = (r/'guest/ntos/io/wmi.h').read_text()
ranges = (r/'guest/ntos/io/fslocks.c').read_text()
ntos = (r/'guest/ntos/ntos.h').read_text()
def fn(s,name):
 m=re.search(r'^([^\n]*\b'+name+r'\([^;]*?\n\{)',s,re.M)
 if not m:raise Exception(name)
 start=m.start();pos=m.end();depth=1
 while depth:
  if s[pos]=='{':depth+=1
  elif s[pos]=='}':depth-=1
  pos+=1
 return s[start:pos]+'\n'
head=r'''#define MIME_KERNEL 1
#include <mime/ddk.h>
#include <mime/abi.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#define KI_TAG(a,b,c,d) ((ULONG)(a)|(ULONG)(b)<<8|(ULONG)(c)<<16|(ULONG)(d)<<24)
#define MIMEFS_MAX_CPUS 64
#define MAXIMUM_PROCESSORS 1
static struct { ULONG Number; } cpu;
static typeof(&cpu) KeGetCurrentPrcb(void){ return &cpu; }
static const BOOLEAN MmVerifyPool = FALSE;
static ULONG64 KiDisableInterrupts(void){ return 0; }
static void KiRestoreInterrupts(ULONG64 state){ (void)state; }
static long live,alloc_count,fail_at=-1;
PVOID NTAPI ExAllocatePool2(POOL_FLAGS flags,SIZE_T size,ULONG tag){(void)flags;(void)tag;if(alloc_count++==fail_at)return NULL;void *p=calloc(1,size);if(p)live++;return p;}
void NTAPI ExFreePool(PVOID p){if(p){live--;free(p);}}
void NTAPI KeBugCheckEx(ULONG code,ULONG_PTR a,ULONG_PTR b,ULONG_PTR c,ULONG_PTR d){(void)code;(void)a;(void)b;(void)c;(void)d;abort();}
LONG NTAPI KeSetEvent(PRKEVENT e,KPRIORITY n,BOOLEAN wait){(void)n;(void)wait;e->Header.SignalState=1;return 0;}
static PIRP IopAllocateRequestIrp(CCHAR size){return IoAllocateIrp(size,FALSE);}
static PETHREAD PsCurrentThread(void){return (PETHREAD)(ULONG_PTR)1;}
static void (*on_wait)(PKEVENT event);
static BOOLEAN interrupt_user_wait;
void NTAPI KeInitializeEvent(PKEVENT event, EVENT_TYPE type, BOOLEAN state){
    (void)type;
    event->Header.SignalState=state;
}
LONG NTAPI KeReadStateEvent(PKEVENT event){return event->Header.SignalState;}
NTSTATUS NTAPI KeWaitForSingleObject(PVOID object,KWAIT_REASON reason,KPROCESSOR_MODE mode,BOOLEAN alertable,
                                    PLARGE_INTEGER timeout){
    (void)reason;(void)mode;(void)alertable;(void)timeout;
    PKEVENT event=object;
    if (mode==UserMode && interrupt_user_wait) {
        assert(!KeReadStateEvent(event));
        interrupt_user_wait=FALSE;
        return STATUS_THREAD_IS_TERMINATING;
    }
    if (!KeReadStateEvent(event) && on_wait)
        on_wait(event);
    assert(KeReadStateEvent(event));
    return STATUS_WAIT_0;
}
static KIRQL current_irql;
KIRQL NTAPI KeGetCurrentIrql(void){return current_irql;}
KIRQL NTAPI KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK lock){
    assert(!*lock);
    *lock=1;
    KIRQL old=current_irql;
    current_irql=DISPATCH_LEVEL;
    return old;
}
void NTAPI KeReleaseSpinLock(PKSPIN_LOCK lock,KIRQL old){
    assert(*lock && current_irql==DISPATCH_LEVEL);
    *lock=0;
    current_irql=old;
}
static KSPIN_LOCK g_cancel_lock;

static NTSTATUS MiProbeAndLockMdl(PMDL mdl,KPROCESSOR_MODE mode,LOCK_OPERATION op){
    MmProbeAndLockPages(mdl,mode,op);
    return STATUS_SUCCESS;
}
static ULONG64 KiAcquireDispatcherLock(void){abort();}
static void KiReleaseDispatcherLock(ULONG64 state){(void)state;abort();}
typedef struct { BOOLEAN Started, Removed; } TEST_DEVICE_EXTENSION;
static TEST_DEVICE_EXTENSION *device_extension(PDEVICE_OBJECT device){(void)device;abort();}
static void PopRemoveFxEndpoint(PDEVICE_OBJECT device){(void)device;abort();}
static BOOLEAN IopDeviceDeleting(PDEVICE_OBJECT device){(void)device;abort();}
const ULONG_PTR MmUserProbeAddress=0x7fffffffffff;
static NTSTATUS KiCopyFromUser(void *a,const void *b,SIZE_T n){memcpy(a,b,n);return 0;}
static NTSTATUS KiCopyToUser(void *a,const void *b,SIZE_T n){memcpy(a,b,n);return 0;}
PMDL NTAPI IoAllocateMdl(PVOID p,ULONG n,BOOLEAN s,BOOLEAN q,PIRP irp){(void)s;(void)q;(void)irp;PMDL m=ExAllocatePool2(0,sizeof(MDL),0);if(m){m->MappedSystemVa=p;m->ByteCount=n;}return m;}
void NTAPI IoFreeMdl(PMDL m){ExFreePool(m);}
void NTAPI MmProbeAndLockPages(PMDL m,KPROCESSOR_MODE mode,LOCK_OPERATION op){(void)mode;(void)op;m->MdlFlags|=MDL_PAGES_LOCKED;}
void NTAPI MmUnlockPages(PMDL m){m->MdlFlags&=~MDL_PAGES_LOCKED;}
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)
'''
shim=out/'host-include/mime';shim.mkdir(parents=True,exist_ok=True)
(shim/'nt.h').write_text((r/'guest/include/mime/nt.h').read_text().replace('typedef long LONG,','typedef int LONG,').replace('typedef unsigned long ULONG,','typedef unsigned int ULONG,'))
# Include the allocator's per-CPU lookaside declarations for the single host CPU.
text = head + io[io.index('#define IRP_LOOKASIDE_MAX_STACK'):io.index('PIRP NTAPI IoAllocateIrp(')]
text += fn(io, 'IoAllocateIrp')
# Host fixtures have no attached-process requestor records.
text += 'void NTAPI IoFreeIrp(PIRP irp) { ExFreePool(irp); }\n'
text += '\n'.join(fn(io, n) for n in [
    'IofCallDriver', 'IofCompleteRequest', 'IopSetFinalCompletion', 'lock_buffer',
    'built_request_complete', 'own_built_request', 'IoBuildDeviceIoControlRequest',
])
text += io[io.index('typedef struct {\n    LIST_ENTRY Links;\n    KEVENT Done;'):
           io.index('NTSTATUS IopSynchronousRequest(')]
text += ''.join(fn(wdm, n) for n in ('IoAcquireCancelSpinLock', 'IoReleaseCancelSpinLock', 'IoCancelIrp'))
text+='\n'+fs[fs.index('typedef struct MIMEFS_COUNTERS'):fs.index('static NTSTATUS volume_bytes')]
text+=r'''
static MimeBootInfo boot;static MimeBootInfo *HalBootInfo=&boot;
static NTSTATUS volume_bytes(MIMEFS_VOLUME *v,ULONGLONG *n){*n=1ull<<40;return v->Gone?STATUS_DEVICE_NOT_READY:STATUS_SUCCESS;}
'''
text+=fn(fs,'complete')
text+=fs[fs.index('#define GPT_ENTRIES'):fs.index('static NTSTATUS disk_read')]
text+=fs[fs.index('#define IOCTL_STORAGE_QUERY_PROPERTY'):fs.index('/* the size of the host file system')]
text+='\n'.join(
    fn(fs,n)
    for n in [
        'drive_serial',
        'storage_query',
        'mimefs_device_control_general',
        'mimefs_device_control_error',
        'mimefs_device_control',
    ]
)
text += wmi_header.replace('#include "../ntos.h"', '')
text += r'''
/* The host substitutes object-manager and device-stack bookkeeping only.
   The provider issues WMI IRPs through the same completion path as a driver. */
typedef struct {
    POBJECT_TYPE Type;
    LONG References;
} TEST_OBJECT_HEADER;
#define OBJECT_TO_HEADER(o) (((TEST_OBJECT_HEADER *)(o))-1)
static char wmi_type;
POBJECT_TYPE ObCreateObjectType(PCWSTR name,const OBJECT_TYPE_INITIALIZER *init){
    (void)name;
    assert(init->ValidAccessMask==WMIGUID_QUERY);
    return (POBJECT_TYPE)&wmi_type;
}
NTSTATUS ObCreateObject(POBJECT_TYPE type,POBJECT_ATTRIBUTES attr,KPROCESSOR_MODE mode,ULONG size,PVOID *object){
    (void)attr;
    assert(mode==KernelMode);
    TEST_OBJECT_HEADER *header=ExAllocatePool2(0,sizeof(*header)+size,0);
    if (!header)
        return STATUS_INSUFFICIENT_RESOURCES;
    *header=(TEST_OBJECT_HEADER){type,1};
    *object=header+1;
    return STATUS_SUCCESS;
}
LONG_PTR FASTCALL ObfReferenceObject(PVOID o){return ++OBJECT_TO_HEADER(o)->References;}
LONG_PTR FASTCALL ObfDereferenceObject(PVOID o){
    TEST_OBJECT_HEADER *header=OBJECT_TO_HEADER(o);
    LONG count=--header->References;
    if (!count)
        ExFreePool(header);
    return count;
}
static unsigned stack_pins;
typedef struct IOP_STACK_REFERENCE IOP_STACK_REFERENCE;
PDEVICE_OBJECT IoGetAttachedDeviceReference(PDEVICE_OBJECT device){ObReferenceObject(device);return device;}
static NTSTATUS IopHoldDeviceStack(PDEVICE_OBJECT base,PDEVICE_OBJECT top,IOP_STACK_REFERENCE **reference){
    assert(base==top);
    stack_pins++;
    *reference=(IOP_STACK_REFERENCE *)base;
    return STATUS_SUCCESS;
}
static void IopDropDeviceStack(IOP_STACK_REFERENCE *reference){assert(reference && stack_pins);stack_pins--;}
void NTAPI ExInitializeRundownProtection(PEX_RUNDOWN_REF ref){ref->Count=0;}
BOOLEAN FASTCALL ExAcquireRundownProtection(PEX_RUNDOWN_REF ref){
    if (ref->Count & 1)
        return FALSE;
    ref->Count+=2;
    return TRUE;
}
void FASTCALL ExReleaseRundownProtection(PEX_RUNDOWN_REF ref){assert(ref->Count>=2);ref->Count-=2;}
void FASTCALL ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF ref){assert(!ref->Count);ref->Count=1;}
static int _wcsnicmp(PCWSTR a,PCWSTR b,SIZE_T count){
    for (SIZE_T i=0;i<count;i++){
        WCHAR x=a[i],y=b[i];
        if (x>='A' && x<='Z') x+='a'-'A';
        if (y>='A' && y<='Z') y+='a'-'A';
        if (x!=y) return x-y;
        if (!x) break;
    }
    return 0;
}
'''
text += wmi.replace('#include "wmi.h"', '')
text += ntos[ntos.index('typedef struct FS_IO_RANGE {'):ntos.index('NTSTATUS FsLocksBeginIo(')]
text += r'''
typedef struct {
    LIST_ENTRY Links;
    NTSTATUS Status;
} IO_USER_REQUEST;
static ULONG range_completions;
static void IopCompleteUserRequest(IO_USER_REQUEST *request,NTSTATUS status,ULONG_PTR info){
    assert(!info && request->Status==status);
    range_completions++;
}
static BOOLEAN MimeFsLockIdentity(PFILE_OBJECT file,PULONG volume,PULONG64 id){
    *volume=1;
    *id=(ULONG64)(ULONG_PTR)file->FsContext;
    return *id!=0;
}
KPROCESSOR_MODE NTAPI KeGetPreviousMode(void){return UserMode;}
static PEPROCESS PsCurrentProcess(void){return (PEPROCESS)(ULONG_PTR)1;}
void FASTCALL ExAcquireFastMutex(PFAST_MUTEX mutex){assert(!mutex->Count);mutex->Count=1;}
void FASTCALL ExReleaseFastMutex(PFAST_MUTEX mutex){assert(mutex->Count);mutex->Count=0;}
'''
text += ranges[ranges.index('#define STATUS_INVALID_LOCK_RANGE'):ranges.index('void FsLocksInitialize(')].replace(
    'g_lock', 'g_range_lock'
)
text += ''.join(fn(ranges, name).replace('g_lock', 'g_range_lock') for name in [
    'overlaps', 'same_owner', 'io_conflict', 'conflict', 'answered', 'finish',
    'grant_waiters', 'capture_range', 'FsLocksBeginIo', 'FsLocksEndIo',
])

text+=r'''
static PIRP held;
static NTSTATUS NTAPI pending(PDEVICE_OBJECT d,PIRP i){(void)d;held=i;return STATUS_PENDING;}
static NTSTATUS NTAPI short_dispatch(PDEVICE_OBJECT d,PIRP i){
    (void)d;held=i;
    memset(i->AssociatedIrp.SystemBuffer,0x19,24);
    return complete(i,STATUS_SUCCESS,24);
}
static NTSTATUS NTAPI direct(PDEVICE_OBJECT d,PIRP i){(void)d;PIO_STACK_LOCATION s=IoGetCurrentIrpStackLocation(i);assert(i->MdlAddress&&i->AssociatedIrp.SystemBuffer);assert(s->FileObject==NULL);memset(i->MdlAddress->MappedSystemVa,0x6b,s->Parameters.DeviceIoControl.OutputBufferLength);return complete(i,0,s->Parameters.DeviceIoControl.OutputBufferLength);}
static int stops;
static NTSTATUS NTAPI stop(PDEVICE_OBJECT d,PIRP i,PVOID c){(void)d;(void)i;(void)c;stops++;return STATUS_MORE_PROCESSING_REQUIRED;}
static NTSTATUS NTAPI forward(PDEVICE_OBJECT d,PIRP i){
    IoCopyCurrentIrpStackLocationToNext(i);
    IoSetCompletionRoutine(i,stop,NULL,TRUE,FALSE,FALSE);
    return IofCallDriver(d->DeviceExtension,i);
}
static void resume_completion(PKEVENT event){
    assert(!KeReadStateEvent(event) && held->IoStatus.Status==STATUS_SUCCESS);
    IofCompleteRequest(held,0);
    on_wait=NULL;
}

static unsigned cancellations;
static IO_STATUS_BLOCK user_status;
static PKEVENT cancel_event;
static void NTAPI cancel_read(PDEVICE_OBJECT device,PIRP irp){
    assert(device && irp==held && irp->Cancel);
    IoReleaseCancelSpinLock(irp->CancelIrql);
    cancellations++;
    complete(irp,STATUS_CANCELLED,0);
    if (cancel_event)
        assert(!KeReadStateEvent(cancel_event));
}
static NTSTATUS NTAPI queue_read(PDEVICE_OBJECT device,PIRP irp){
    (void)device;
    held=irp;
    irp->CancelRoutine=cancel_read;
    IoMarkIrpPending(irp);
    return STATUS_PENDING;
}
static void cancel_waiting_read(PKEVENT event){
    cancel_event=event;
    assert(IopCancelWaitRequests(PsCurrentThread(),&user_status)==STATUS_SUCCESS);
    assert(KeReadStateEvent(event));
    assert(IopCancelWaitRequests(PsCurrentThread(),&user_status)==STATUS_NOT_FOUND);
    on_wait=NULL;
}
static void test_synchronous_wait(void){
    DRIVER_OBJECT filter={0}, driver={0};
    DEVICE_OBJECT lower={.StackSize=1,.DriverObject=&driver};
    DEVICE_OBJECT upper={.StackSize=2,.DriverObject=&filter,.DeviceExtension=&lower};
    unsigned char buffer[24];
    filter.MajorFunction[IRP_MJ_DEVICE_CONTROL]=forward;
    driver.MajorFunction[IRP_MJ_DEVICE_CONTROL]=short_dispatch;
    PIRP irp=IopAllocateWaitIrp(&upper);
    assert(irp);
    IoGetNextIrpStackLocation(irp)->MajorFunction=IRP_MJ_DEVICE_CONTROL;
    irp->AssociatedIrp.SystemBuffer=buffer;
    on_wait=resume_completion;
    assert(IopCallAndWait(&upper,irp,NULL)==STATUS_SUCCESS && !on_wait);
    assert(irp->IoStatus.Information==sizeof(buffer) && buffer[23]==0x19);
    IoFreeIrp(irp);
    driver.MajorFunction[IRP_MJ_READ]=queue_read;
    irp=IopAllocateWaitIrp(&lower);
    assert(irp);
    IoGetNextIrpStackLocation(irp)->MajorFunction=IRP_MJ_READ;
    on_wait=cancel_waiting_read;
    assert(IopCallAndWait(&lower,irp,&user_status)==STATUS_CANCELLED && cancellations==1 && !on_wait);
    IoFreeIrp(irp);

    irp=IopAllocateWaitIrp(&lower);
    assert(irp);
    IoGetNextIrpStackLocation(irp)->MajorFunction=IRP_MJ_READ;
    interrupt_user_wait=TRUE;
    cancel_event=NULL;
    assert(IopCallAndWait(&lower,irp,&user_status)==STATUS_CANCELLED);
    assert(cancellations==2 && !interrupt_user_wait);
    assert(IopCancelWaitRequests(PsCurrentThread(),&user_status)==STATUS_NOT_FOUND);
    IoFreeIrp(irp);
    assert(!live);
}

static const GUID provider_guid={.Data1=0x61a2fc17};
static PDEVICE_OBJECT retiring;
static NTSTATUS NTAPI wmi_provider(PDEVICE_OBJECT device,PIRP irp){
    assert(stack_pins);
    PIO_STACK_LOCATION frame=IoGetCurrentIrpStackLocation(irp);
    ULONG capacity=(ULONG)(ULONG_PTR)frame->Parameters.Others.Argument3;
    PVOID buffer=frame->Parameters.Others.Argument4;
    if (frame->MinorFunction==IRP_MN_REGINFO_EX){
        WMIREGINFOW *info=buffer;
        assert(capacity>=sizeof(*info)+sizeof(WMIREGGUIDW));
        info->BufferSize=sizeof(*info)+sizeof(WMIREGGUIDW);
        info->GuidCount=1;
        info->WmiRegGuid[0].Guid=provider_guid;
        info->WmiRegGuid[0].InstanceCount=1;
        return complete(irp,STATUS_SUCCESS,info->BufferSize);
    }
    assert(frame->MinorFunction==IRP_MN_QUERY_ALL_DATA && device!=retiring);
    if (retiring){
        assert(IoWMIRegistrationControl(retiring,WMIREG_ACTION_DEREGISTER)==STATUS_SUCCESS);
        retiring=NULL;
    }
    WNODE_HEADER *node=buffer;
    enum { SIZE=0x50 };
    if (capacity<SIZE){
        WNODE_TOO_SMALL *small=buffer;
        node->BufferSize=sizeof(*small);
        node->Flags=WNODE_FLAG_TOO_SMALL;
        small->SizeNeeded=SIZE;
        return complete(irp,STATUS_SUCCESS,sizeof(*small));
    }
    node->BufferSize=SIZE;
    node->Flags=WNODE_FLAG_ALL_DATA | 0x10;
    ULONG *fields=(ULONG *)(node+1);
    fields[0]=0x40;
    fields[1]=1;
    fields[3]=sizeof(ULONG);
    fields[4]=(ULONG)(ULONG_PTR)device->DeviceExtension;
    return complete(irp,STATUS_SUCCESS,SIZE);
}
static void test_wmi_query(void){
    DRIVER_OBJECT driver={0};
    driver.MajorFunction[IRP_MJ_SYSTEM_CONTROL]=wmi_provider;
    PDEVICE_OBJECT devices[3];
    IopInitializeWmi();
    for (unsigned i=0;i<3;i++){
        assert(ObCreateObject(NULL,NULL,KernelMode,sizeof(DEVICE_OBJECT),(PVOID *)&devices[i])==STATUS_SUCCESS);
        devices[i]->StackSize=1;
        devices[i]->DriverObject=&driver;
        devices[i]->DeviceExtension=(PVOID)(ULONG_PTR)(i+1);
        assert(IoWMIRegistrationControl(devices[i],WMIREG_ACTION_REGISTER)==STATUS_SUCCESS);
    }
    PVOID block=NULL;
    assert(IoWMIOpenBlock(&provider_guid,WMIGUID_NOTIFICATION,&block)==STATUS_ACCESS_DENIED && !block);
    assert(IoWMIOpenBlock(&provider_guid,WMIGUID_QUERY,&block)==STATUS_SUCCESS);
    ULONG size=0;
    assert(IoWMIQueryAllData(block,&size,NULL)==STATUS_BUFFER_TOO_SMALL && size==0xf0);
    retiring=devices[1];
    alignas(8) UCHAR result[0xf0];
    memset(result,0xcc,sizeof(result));
    size=sizeof(result);
    assert(IoWMIQueryAllData(block,&size,result)==STATUS_SUCCESS && size==0xa0);
    WNODE_HEADER *node=(WNODE_HEADER *)result;
    assert(node->Linkage==0x50 && *(ULONG *)(result+0x40)==1);
    node=(WNODE_HEADER *)(result+node->Linkage);
    assert(!node->Linkage && *(ULONG *)(result+0x90)==3 && result[0xa0]==0xcc);
    assert(IoWMIRegistrationControl(devices[0],WMIREG_ACTION_DEREGISTER)==STATUS_SUCCESS);
    assert(IoWMIRegistrationControl(devices[2],WMIREG_ACTION_DEREGISTER)==STATUS_SUCCESS);
    for (unsigned i=0;i<3;i++) ObDereferenceObject(devices[i]);
    ObDereferenceObject(block);
    assert(!live && !stack_pins);
}
static void test_whole_file_lock(void){
    FILE_OBJECT file={.FsContext=(PVOID)(ULONG_PTR)21};
    LARGE_INTEGER offset={.QuadPart=0}, length={.LowPart=0xffffffffu,.HighPart=-1};
    FS_RANGE_LOCK lock={0};
    assert(capture_range(&file,&offset,&length,0,&lock)==STATUS_SUCCESS);
    assert(lock.Start==0 && lock.Length==~(ULONG64)0);
    lock.Exclusive=TRUE;
    g_active=&lock;
    FS_IO_RANGE io;
    assert(FsLocksBeginIo(&io,&file,(PEPROCESS)(ULONG_PTR)2,TRUE,0,1,0,FALSE)==STATUS_FILE_LOCK_CONFLICT);
    assert(FsLocksBeginIo(&io,&file,lock.Process,TRUE,0,1,0,FALSE)==STATUS_SUCCESS);
    FsLocksEndIo(&io);
    g_active=NULL;

    offset.QuadPart=1;
    assert(capture_range(&file,&offset,&length,0,&lock)==STATUS_SUCCESS);
    offset.QuadPart=2;
    assert(capture_range(&file,&offset,&length,0,&lock)==STATUS_INVALID_LOCK_RANGE);
}
static void test_range_admission(void){
    FILE_OBJECT first={.FsContext=(PVOID)(ULONG_PTR)21};
    FILE_OBJECT alias={.FsContext=first.FsContext};
    PEPROCESS owner=(PEPROCESS)(ULONG_PTR)1;
    PEPROCESS other=(PEPROCESS)(ULONG_PTR)2;
    FS_RANGE_LOCK lock={.File=&first,.Process=owner,.Volume=1,.FileId=21,
                        .Start=8,.Length=8,.Key=8,.Exclusive=TRUE};
    FS_IO_RANGE io;
    g_active=&lock;
    assert(FsLocksBeginIo(&io,&first,owner,TRUE,8,8,8,FALSE)==STATUS_SUCCESS);
    FsLocksEndIo(&io);
    assert(FsLocksBeginIo(&io,&first,other,TRUE,8,8,8,FALSE)==STATUS_FILE_LOCK_CONFLICT);
    assert(FsLocksBeginIo(&io,&alias,owner,FALSE,8,8,8,FALSE)==STATUS_FILE_LOCK_CONFLICT);
    assert(FsLocksBeginIo(&io,&first,owner,TRUE,0,1,8,TRUE)==STATUS_FILE_LOCK_CONFLICT);
    g_active=NULL;
    assert(FsLocksBeginIo(&io,&alias,other,TRUE,0,1,8,TRUE)==STATUS_SUCCESS);
    IO_USER_REQUEST waiter={0};
    lock.Request=&waiter;
    assert(conflict(&lock));
    g_pending=&lock;
    FsLocksEndIo(&io);
    assert(!g_pending && g_active==&lock && range_completions==1 && waiter.Status==STATUS_SUCCESS);
    g_active=NULL;
}
int main(void){
 MIMEFS_VOLUME v={0};DRIVER_OBJECT drv={0};DEVICE_OBJECT d={.StackSize=1,.DriverObject=&drv,.DeviceExtension=&v};drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=mimefs_device_control;
 unsigned char out[256],sentinel[256];memset(sentinel,0xa5,sizeof(sentinel));
 const ULONG codes[]={0x70050,0x70048,0x70000,0x700a0,0x56001c,0x560038,0x2d1080,0x560000,0x7405c};const ULONG sizes[]={192,144,24,32,20,8,12,32,8};
 for(unsigned round=0;round<64;round++)for(unsigned j=0;j<9;j++)for(unsigned k=0;k<4;k++){
  ULONG n=k==0?0:k==1?sizes[j]-1:k==2?sizes[j]:sizeof(out);IO_STATUS_BLOCK io={};KEVENT e={0};memcpy(out,sentinel,sizeof(out));PIRP i=IoBuildDeviceIoControlRequest(codes[j],&d,NULL,0,out,n,FALSE,&e,&io);assert(i&&IoGetNextIrpStackLocation(i)->FileObject==NULL&&i->UserBuffer==out);NTSTATUS status=IofCallDriver(&d,i);assert(status==(n<sizes[j]?STATUS_BUFFER_TOO_SMALL:0));assert(io.Status==status&&io.Information==sizes[j]&&e.Header.SignalState==1);assert(!memcmp(out+(n<sizes[j]?0:sizes[j]),sentinel,sizeof(out)-(n<sizes[j]?0:sizes[j])));assert(live==0);
 }
 ULONG query[2]={1,0};IO_STATUS_BLOCK result={};PIRP irp=IoBuildDeviceIoControlRequest(0x2d1400,&d,query,sizeof(query),out,sizeof(out),0,NULL,&result);assert(irp&&irp->AssociatedIrp.SystemBuffer!=query&&irp->AssociatedIrp.SystemBuffer!=out);assert(IofCallDriver(&d,irp)==0&&query[0]==1&&query[1]==0&&result.Information>0&&live==0);
 for(unsigned method=1;method<=3;method++){
  drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=method==3?pending:direct;memcpy(out,sentinel,sizeof(out));irp=IoBuildDeviceIoControlRequest(0x222000|method,&d,query,8,out,24,0,NULL,&result);assert(irp);if(method==3){assert(irp->AssociatedIrp.SystemBuffer==NULL&&IoGetNextIrpStackLocation(irp)->Parameters.DeviceIoControl.Type3InputBuffer==query);assert(IofCallDriver(&d,irp)==STATUS_PENDING);irp->Cancel=TRUE;complete(irp,STATUS_CANCELLED,0);assert(!memcmp(out,sentinel,sizeof(out)));}else{assert(IofCallDriver(&d,irp)==0&&out[0]==0x6b&&out[24]==0xa5);}assert(live==0);
 }
 drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=pending;
 memcpy(out,sentinel,sizeof(out));
 irp=IoBuildDeviceIoControlRequest(0x222000,&d,query,8,out,24,0,NULL,&result);
 assert(irp);
 PIO_STACK_LOCATION stack=IoGetNextIrpStackLocation(irp);
 stack->CompletionRoutine=stop;
 stack->Control=SL_INVOKE_ON_SUCCESS;
 assert(IofCallDriver(&d,irp)==STATUS_PENDING);
 memset(irp->AssociatedIrp.SystemBuffer,0x19,24);
 complete(irp,0,24);
 assert(stops==1&&live==2&&!memcmp(out,sentinel,sizeof(out)));
 IofCompleteRequest(irp,0);
 assert(live==0&&out[0]==0x19&&out[24]==0xa5);
 for(unsigned method=0;method<3;method++)for(unsigned fail=0;fail<3;fail++){alloc_count=0;fail_at=fail;irp=IoBuildDeviceIoControlRequest(0x222000|method,&d,query,8,out,24,0,NULL,&result);fail_at=-1;if(irp){IofCallDriver(&d,irp);complete(held,STATUS_CANCELLED,0);}assert(live==0);}
 assert(!IoBuildDeviceIoControlRequest(0,&d,NULL,1,out,24,0,NULL,&result));assert(!IoBuildDeviceIoControlRequest(0,&d,query,8,NULL,24,0,NULL,&result));
 v.DriveFlags=MIME_FS_DRIVE_CDROM;drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=mimefs_device_control;irp=IoBuildDeviceIoControlRequest(0x70050,&d,NULL,0,out,sizeof(out),0,NULL,&result);assert(IofCallDriver(&d,irp)==STATUS_INVALID_DEVICE_REQUEST&&live==0);
 v.DriveFlags=0;v.Gone=TRUE;irp=IoBuildDeviceIoControlRequest(0x70050,&d,NULL,0,out,sizeof(out),0,NULL,&result);assert(IofCallDriver(&d,irp)==STATUS_DEVICE_NOT_READY&&live==0);
 puts("REGRESSION PASS: actual storage/IRP code, null FileObject, buffered/direct/neither, pending, cancellation, completion takeover, failure cleanup, guards (2304 storage cases)");
#ifndef MIME_STORAGE_COMMON_ONLY
 DRIVER_OBJECT lower={0};DEVICE_OBJECT lower_device={.StackSize=1,.DriverObject=&lower};
 lower.MajorFunction[IRP_MJ_DEVICE_CONTROL]=short_dispatch;
 d.StackSize=2;d.DeviceExtension=&lower_device;
 drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=forward;
 memcpy(out,sentinel,sizeof(out));
 irp=IoBuildDeviceIoControlRequest(0x222000,&d,query,8,out,24,0,NULL,&result);
 assert(IofCallDriver(&d,irp)==STATUS_SUCCESS);
 assert(stops==2&&live==2&&!memcmp(out,sentinel,sizeof(out)));
 IofCompleteRequest(irp,0);
 assert(live==0&&out[0]==0x19&&out[24]==0xa5&&result.Information==24);
 test_synchronous_wait();
 test_wmi_query();
 test_whole_file_lock();
 test_range_admission();
 puts("REGRESSION PASS batch14-storage-host-extended");
#endif
 return 0;
}
'''
(out/'host-probe.c').write_text(text)
cmd=['clang','-std=c23','-fms-extensions','-fshort-wchar','-g','-O1','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(out/'host-include'),'-I',str(r/'guest/include'),'-I',str(r/'include'),str(out/'host-probe.c'),'-o',str(out/'host-probe')]
if common_only:
    cmd.insert(1, '-DMIME_STORAGE_COMMON_ONLY')
subprocess.run(cmd,check=True);subprocess.run([str(out/'host-probe')],check=True)
