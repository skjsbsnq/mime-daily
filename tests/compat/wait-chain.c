#include <mime/win32/winbase.h>
#include <mime/nt.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }
void mainCRTStartup(void) {
 HMODULE m=LoadLibraryW(L"advapi32.dll");
 typedef HANDLE (WINAPI *OPEN)(DWORD,PVOID);
 typedef void (WINAPI *CLOSE)(HANDLE);
 typedef BOOL (WINAPI *GET)(HANDLE,ULONG_PTR,DWORD,DWORD,PDWORD,PVOID,PBOOL);
 typedef void (WINAPI *REG)(PVOID,PVOID);
 OPEN o=(OPEN)GetProcAddress(m,"OpenThreadWaitChainSession");
 CLOSE c=(CLOSE)GetProcAddress(m,"CloseThreadWaitChainSession");
 GET g=(GET)GetProcAddress(m,"GetThreadWaitChain");
 REG reg=(REG)GetProcAddress(m,"RegisterWaitChainCOMCallback");
 check(o && c && g && reg,"WCT four exports"); if(!o||!c||!g||!reg)ExitProcess(1);
 check(!o(0,0) && GetLastError()==50,"unavailable provider explicitly unsupported");
 check(!o(2,0) && GetLastError()==87,"invalid flags");
 check(!o(1,0) && GetLastError()==87,"async requires callback");
 check(!o(1,(void*)1) && GetLastError()==50,"no fake async session or callback");
 DWORD n=7;BOOL cycle=1;
 check(!g(0,0,0,GetCurrentThreadId(),&n,(void*)1,&cycle) && GetLastError()==6 && n==7 && cycle==1,"invalid session leaves outputs untouched");
 c(0); check(GetLastError()==6,"close absent session"); reg((void*)1,(void*)1);
 check(!failures,"REGRESSION PASS");ExitProcess(failures?1:0);
}
