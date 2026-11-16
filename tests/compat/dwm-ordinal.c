#include <mime/win32/winbase.h>
#include <mime/nt.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }
void mainCRTStartup(void) {
 HMODULE m=LoadLibraryW(L"dwmapi.dll");
 typedef HRESULT (WINAPI *ENABLE)(UINT);typedef HRESULT (WINAPI *QUERY)(BOOL*);
 ENABLE named=(ENABLE)GetProcAddress(m,"DwmEnableComposition");
 ENABLE ordinal=(ENABLE)GetProcAddress(m,(LPCSTR)102);
 QUERY q=(QUERY)GetProcAddress(m,"DwmIsCompositionEnabled");
 check(named && ordinal && named==ordinal,"DWM ordinal 102 aliases named implementation");
 if(!named||!ordinal||!q)ExitProcess(1);
 BOOL on=0;check(ordinal(0)==0&&q(&on)==0&&on,"Windows8+ disable preserves composition");
 on=0;check(ordinal(1)==0&&q(&on)==0&&on,"enable preserves composition");
 check(!GetProcAddress(m,(LPCSTR)65535),"unknown ordinal remains missing");
 check(!failures,"REGRESSION PASS");ExitProcess(failures?1:0);
}
