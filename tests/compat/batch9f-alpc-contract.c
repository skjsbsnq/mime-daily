#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
typedef struct HEADER {USHORT Data,Total,Type,Offset;ULONG_PTR Process,Thread;ULONG Id;ULONG_PTR Callback;} HEADER;
typedef struct MESSAGE {HEADER h;ULONG Payload;BYTE spare[16];} MESSAGE;
typedef struct PA {ULONG Flags,Qos[3];SIZE_T Max,Bandwidth,Pool,Section,View,Total;ULONG Types;} PA;
typedef struct ATTR {ULONG Allocated,Valid;ULONG Flags;HANDLE Handle;ULONG Type,Access;} ATTR;
static HANDLE listener,go,done,source_event,read_event;
static LONG failures;
static const WCHAR path[]=L"\\RPC Control\\MimeBatch9AlpcContract";
static void check(BOOL ok, const char *message)
{
    char line[256];
    DWORD length = lstrlenA(message), written;
    if (length > sizeof(line) - 7)
        ExitProcess(2);
    const char *prefix = ok ? "PASS " : "FAIL ";
    for (DWORD i = 0; i < 5; i++)
        line[i] = prefix[i];
    for (DWORD i = 0; i < length; i++)
        line[5 + i] = message[i];
    line[5 + length] = '\r';
    line[6 + length] = '\n';
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, length + 7, &written, nullptr) || written != length + 7)
        ExitProcess(2);
    if (!ok)
        InterlockedIncrement(&failures);
}
static LARGE_INTEGER deadline(void){return (LARGE_INTEGER){.QuadPart=-30000000};}
static NTSTATUS recv(HANDLE p,MESSAGE*m,SIZE_T*n,ATTR*a){LARGE_INTEGER t=deadline();return NtAlpcSendWaitReceivePort(p,0,0,0,m,n,a,&t);}
static DWORD WINAPI client(void*arg){
    if(arg){go=OpenEventW(0x1f0003,FALSE,L"Local\\MimeBatch9AlpcGo");done=OpenEventW(0x1f0003,FALSE,L"Local\\MimeBatch9AlpcDone");}
    HANDLE p=0;UNICODE_STRING n={sizeof(path)-2,sizeof(path),(PWSTR)path};PA pa={.Flags=0x2000000,.Max=256};LARGE_INTEGER t=deadline();
    NTSTATUS s=NtAlpcConnectPort(&p,&n,0,&pa,0x20000,0,0,0,0,0,&t);check(s==0&&p,"client connects real named ALPC port");
    if(s){SetEvent(done);return 1;}
    MESSAGE send={.h={.Data=4,.Total=sizeof(HEADER)+4},.Payload=0x11223344},reply={0};SIZE_T size=sizeof(reply);ATTR a={.Allocated=0x10000000};
    WaitForSingleObject(go,3000);
    s=NtAlpcSendWaitReceivePort(p,0x20000,&send,0,&reply,&size,&a,&t);
    check(s==0&&reply.Payload==0x55667788&&size==sizeof(HEADER)+4,"sync reply payload and actual header length");
    check(a.Valid==0x10000000 && a.Flags==0x40000 && a.Type==1,"indirect reply reports handle count");
    struct {ULONG Index,Flags,Handle,Type,Access;} info={0};
    s=NtAlpcQueryInformationMessage(p,&reply,3,&info,sizeof(info),0);
    check(s==0&&info.Handle&&info.Type==0x10&&info.Access==0x100000,"take reply event with original access and type");
    if(s==0){HANDLE e=(HANDLE)(ULONG_PTR)info.Handle;check(WaitForSingleObject(e,0)==WAIT_OBJECT_0,"transferred event references same signaled object");check(NtSetEvent(e,0)==(NTSTATUS)0xc0000022,"transferred read-only event cannot signal");CloseHandle(e);}
    info.Index=0;check(NtAlpcQueryInformationMessage(p,&reply,3,&info,sizeof(info),0)==(NTSTATUS)0xc0000225,"reply handle consumed once");
    /* Negative checks: wrong port handle & read-only output buffer */
    HANDLE dummy_port=0;PA dpa={.Max=256};
    if(NtAlpcCreatePort(&dummy_port,0,&dpa)==0&&dummy_port){
        check(NtAlpcQueryInformationMessage(dummy_port,&reply,3,&info,sizeof(info),0)==(NTSTATUS)0xc0000225,"QueryInformationMessage on wrong port rejected");
        CloseHandle(dummy_port);
    }
    void *ro=VirtualAlloc(0,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READONLY);
    if(ro){
        check(NtAlpcQueryInformationMessage(p,&reply,3,ro,sizeof(info),0)==(NTSTATUS)0xc0000005,"QueryInformationMessage rejects read-only info buffer");
        VirtualFree(ro,0,MEM_RELEASE);
    }
#ifndef _WIN64
    /* WoW64 40-byte header (0x40000000) roundtrip + QueryInformationMessage on 40-byte header! */
    struct { USHORT Data,Total,Type,Offset; ULONG64 Process,Thread; ULONG Id,Pad; ULONG64 Callback; ULONG Payload; BYTE spare[16]; } s40={0}, r40={0};
    s40.Data=4; s40.Total=44; s40.Payload=0x44332211;
    SIZE_T sz40=sizeof(r40); ATTR a40={.Allocated=0x10000000};
    s=NtAlpcSendWaitReceivePort(p,0x40020000u,&s40,0,&r40,&sz40,&a40,&t);
    check(s==0&&r40.Payload==0x88776655u&&sz40==44&&r40.Total==44,"WoW64 40-byte header (0x40000000) sync reply");
    struct {ULONG Index,Flags,Handle,Type,Access;} info40={0};
    s=NtAlpcQueryInformationMessage(p,&r40,3,&info40,sizeof(info40),0);
    check(s==0&&info40.Handle&&info40.Type==0x10,"WoW64 QueryInformationMessage handles 40-byte header");
    if(s==0&&info40.Handle) CloseHandle((HANDLE)(ULONG_PTR)info40.Handle);
#endif
    /* Direct-handle port (without ALPC_PORFLG_INDIRECT_HANDLES) */
    HANDLE dp=0;PA pa_dir={.Flags=0,.Max=256};
    if(NtAlpcConnectPort(&dp,&n,0,&pa_dir,0x20000,0,0,0,0,0,&t)==0&&dp){
        MESSAGE ds={.h={.Data=4,.Total=sizeof(HEADER)+4},.Payload=0x77770001}, dr={0}; SIZE_T dsz=sizeof(dr); ATTR da={.Allocated=0x10000000};
        s=NtAlpcSendWaitReceivePort(dp,0x20000,&ds,0,&dr,&dsz,&da,&t);
        check(s==0&&dr.Payload==0x77770002&&(da.Valid&0x10000000)&&!(da.Flags&0x40000)&&da.Handle&&da.Type==0x10,"direct-handle port delivers live handle inline");
        if(s==0&&da.Handle){check(WaitForSingleObject(da.Handle,0)==WAIT_OBJECT_0,"direct handle references signaled event");CloseHandle(da.Handle);}
        /* The listener also receives disconnect notifications. Keep the direct port
         * alive until the server has finished its short-buffer datagram test. */
    }
    send.h.Id=0;send.h.Callback=0;send.h.Type=3;send.h.Total=sizeof(HEADER);send.h.Data=4;
    check(NtAlpcSendWaitReceivePort(p,0,&send,0,0,0,0,0)==(NTSTATUS)0xc000000d,"mismatched short message header rejected");
    send.h.Total=sizeof(HEADER)+4;send.Payload=0x99aa;
    check(NtAlpcSendWaitReceivePort(p,0,&send,0,0,0,0,0)==0,"queue datagram");
    SetEvent(done);
    check(WaitForSingleObject(go, 4000) == WAIT_OBJECT_0, "server consumed datagram before disconnect");
    CloseHandle(p);
    if (dp)
        CloseHandle(dp);
    return failures != 0;
}
void mainCRTStartup(void){
    if(wcsstr(GetCommandLineW(),L"--alpc-client")){ExitProcess(client((void*)1));}
    UNICODE_STRING n={sizeof(path)-2,sizeof(path),(PWSTR)path};OBJECT_ATTRIBUTES oa;InitializeObjectAttributes(&oa,&n,OBJ_CASE_INSENSITIVE,0,0);PA pa={.Max=256};
    NTSTATUS s=NtAlpcCreatePort(&listener,&oa,&pa);check(s==0&&listener,"create named ALPC port");
    if(s){check(0,"BATCH9F ALPC CONTRACT REGRESSION PASS");ExitProcess(1);}
    go=CreateEventW(0,0,0,L"Local\\MimeBatch9AlpcGo");done=CreateEventW(0,1,0,L"Local\\MimeBatch9AlpcDone");source_event=CreateEventW(0,1,1,0);NtDuplicateObject(NtCurrentProcess(),source_event,NtCurrentProcess(),&read_event,0x100000,0,0);
    WCHAR exe[MAX_PATH],command[MAX_PATH+64];GetModuleFileNameW(0,exe,MAX_PATH);
    WCHAR *arch=wcsstr(exe,L"-x64.exe");if(!arch)arch=wcsstr(exe,L"-x86.exe");
    lstrcpyW(arch,sizeof(void*)==8?L"-x86.exe":L"-x64.exe");
    lstrcpyW(command,L"\"");lstrcatW(command,exe);lstrcatW(command,L"\" --alpc-client");STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={0};
    check(CreateProcessW(exe,command,0,0,FALSE,0,0,0,&si,&pi),"start opposite-bitness real peer");
    HANDLE th=pi.hProcess;CloseHandle(pi.hThread);MESSAGE m={0};SIZE_T size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&(m.h.Type&0xff)==10,"server receives connection request");
    HANDLE p=0;if(s==0){s=NtAlpcAcceptConnectPort(&p,listener,0,0,&pa,(void*)0x89ab,&m,0,1);check(s==0&&p,"server accepts connection");}
    SetEvent(go);size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&m.Payload==0x11223344&&(m.h.Type&0xff)==1,"server receives exact request");
    if(s==0){
        /* Verify QueryInformationMessage class 0 (sender SID) and class 1 (modified id) */
        BYTE sidbuf[128]={0}; ULONG sidlen=0;
        check(NtAlpcQueryInformationMessage(p,&m,0,sidbuf,sizeof(sidbuf),&sidlen)==0&&sidlen>=12,"QueryInformationMessage class 0 returns sender SID");
        ULONGLONG modid=0; ULONG modlen=0;
        check(NtAlpcQueryInformationMessage(p,&m,1,&modid,sizeof(modid),&modlen)==0&&modlen==8,"QueryInformationMessage class 1 returns modified id");
        ATTR a={.Allocated=0x10000000,.Valid=0x10000000,.Handle=read_event,.Access=2};m.Payload=0x55667788;
        check(NtAlpcSendWaitReceivePort(p,0,&m,&a,0,0,0,0)==(NTSTATUS)0xc0000022,"ALPC cannot amplify sender handle access");
        a.Flags=0x10000;a.Access=0;
        check(NtAlpcSendWaitReceivePort(p,0,&m,&a,0,0,0,0)==0,"reply carries read-only event");
    }
    /* When server is x64 and client is x86, handle WoW64 40-byte request too */
#ifdef _WIN64
    size=sizeof(m);s=recv(listener,&m,&size,0);
    if(s==0&&m.Payload==0x44332211){
        ATTR a={.Allocated=0x10000000,.Valid=0x10000000,.Flags=0x10000,.Handle=read_event,.Access=0};
        m.Payload=0x88776655u;
        check(NtAlpcSendWaitReceivePort(p,0,&m,&a,0,0,0,0)==0,"server replies to WoW64 40-byte request");
    }
#endif
    /* Accept second connection for direct-handle test */
    HANDLE dp_srv=0;
    size=sizeof(m);s=recv(listener,&m,&size,0);
    if(s==0&&(m.h.Type&0xff)==10){
        if(NtAlpcAcceptConnectPort(&dp_srv,listener,0,0,&pa,(void*)0x1234,&m,0,1)==0&&dp_srv){
            size=sizeof(m);s=recv(listener,&m,&size,0);
            if(s==0&&m.Payload==0x77770001){
                ATTR a={.Allocated=0x10000000,.Valid=0x10000000,.Flags=0x10000,.Handle=read_event,.Access=0};
                m.Payload=0x77770002;
                check(NtAlpcSendWaitReceivePort(dp_srv,0,&m,&a,0,0,0,0)==0,"server replies with direct handle");
            }
            CloseHandle(dp_srv);
        }
    }
    check(WaitForSingleObject(done,4000)==WAIT_OBJECT_0,"client completes synchronous exchange");
    size=sizeof(HEADER);s=recv(listener,&m,&size,0);check(s==(NTSTATUS)0xc0000023&&size==sizeof(HEADER)+4,"short receive reports required size without consuming");
    size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&m.Payload==0x99aa,"datagram retained after short buffer");
    SetEvent(go);check(WaitForSingleObject(th,4000)==WAIT_OBJECT_0,"client exits without hang");
    size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&(m.h.Type&0xff)==5,"kernel close notification retains message kind");
    DWORD child_rc=99;GetExitCodeProcess(th,&child_rc);check(child_rc==0,"opposite-bitness peer validates reply handle and rights");
    CloseHandle(th);if(p)CloseHandle(p);CloseHandle(listener);CloseHandle(go);CloseHandle(done);CloseHandle(source_event);CloseHandle(read_event);
    unsigned count=failures;check(!count,"BATCH9F ALPC CONTRACT REGRESSION PASS");ExitProcess(count!=0);
}
