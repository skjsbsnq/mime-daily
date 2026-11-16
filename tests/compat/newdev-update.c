#include <mime/win32/winbase.h>
#include <mime/nt.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }
void mainCRTStartup(void) {
 HMODULE m=LoadLibraryW(L"newdev.dll");
 typedef BOOL (WINAPI *A)(HWND,LPCSTR,LPCSTR,DWORD,PBOOL);
 typedef BOOL (WINAPI *W)(HWND,LPCWSTR,LPCWSTR,DWORD,PBOOL);
 A a=(A)GetProcAddress(m,"UpdateDriverForPlugAndPlayDevicesA");
 W w=(W)GetProcAddress(m,"UpdateDriverForPlugAndPlayDevicesW");
 check(a&&w,"newdev A/W exports");if(!a||!w)ExitProcess(1);
 BOOL r=77;
 check(!a(0,"ROOT\\MIME","Z:\\missing.inf",0,&r)&&GetLastError()==50&&r==77,"A explicitly unsupported, no reboot claim");
 check(!w(0,L"ROOT\\MIME",L"Z:\\missing.inf",0,&r)&&GetLastError()==50&&r==77,"W explicitly unsupported, no reboot claim");
 check(!a(0,0,0,0,&r)&&GetLastError()==87,"required parameters");
 check(!w(0,0,0,8,&r)&&GetLastError()==1004,"invalid flags");
 check(!failures,"REGRESSION PASS");ExitProcess(failures?1:0);
}
