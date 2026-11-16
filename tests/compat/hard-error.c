#include <mime/win32/winbase.h>
#include <mime/nt.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }
void mainCRTStartup(void) {
 RAISE f=(RAISE)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtRaiseHardError");
 check(f!=0,"export"); if(!f)ExitProcess(1);
 ULONG r=99; NTSTATUS s=f(0x50000018,0,0,0,1,&r); check(s==0 && r==0,"no listener returns to caller");
 WCHAR text[]=L"Mime hard-error Unicode \x526a\x6620";
 UNICODE_STRING u={sizeof(text)-2,sizeof(text),text}; ULONG_PTR p[4]={(ULONG_PTR)&u,0x12345678,0,0};
 r=99; check(f(0x50000018,2,1,p,1,&r)==0 && r==0,"Unicode and integer parameters");
 r=99; check(f(0,5,0,p,1,&r)==(NTSTATUS)0xc00000f0 && r==99,"parameter count bound");
 check(f(0,0,0,0,9,&r)==(NTSTATUS)0xc00000f2,"option bound");
 check(f(0,1,0,(void*)1,1,&r)==(NTSTATUS)0xc0000005,"invalid parameter array");
 check(f(0,0,0,0,1,(void*)1)==(NTSTATUS)0xc0000005,"invalid output");
 void *page=VirtualAlloc(0,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); DWORD old;
 VirtualProtect(page,4096,PAGE_READONLY,&old); check(f(0,0,0,0,1,page)==(NTSTATUS)0xc0000005,"read-only output");
 VirtualProtect(page,4096,PAGE_NOACCESS,&old); check(f(0,1,0,page,1,&r)==(NTSTATUS)0xc0000005,"inaccessible array");
 VirtualFree(page,0,MEM_RELEASE);
 check(f(0,0,0,0,6,&r)==(NTSTATUS)0xc0000061,"unprivileged shutdown rejected");
 check(!failures,"REGRESSION PASS"); ExitProcess(failures?1:0);
}
