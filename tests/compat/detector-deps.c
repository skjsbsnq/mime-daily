#include <mime/win32/winbase.h>
#include <mime/nt.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }
void mainCRTStartup(void) {
 HMODULE m=LoadLibraryW(L"setupapi.dll"),sh=LoadLibraryW(L"shell32.dll");
 typedef HANDLE (WINAPI *CREATE)(PVOID,HWND);typedef BOOL (WINAPI *DESTROY)(HANDLE);
 typedef BOOL (WINAPI *PARAM)(HANDLE,PVOID,PVOID,DWORD);typedef HRESULT (WINAPI *EMPTY)(HWND,PVOID,DWORD);
 CREATE create=(CREATE)GetProcAddress(m,"SetupDiCreateDeviceInfoList");DESTROY destroy=(DESTROY)GetProcAddress(m,"SetupDiDestroyDeviceInfoList");
 PARAM a=(PARAM)GetProcAddress(m,"SetupDiSetClassInstallParamsA"),w=(PARAM)GetProcAddress(m,"SetupDiSetClassInstallParamsW");
 EMPTY ea=(EMPTY)GetProcAddress(sh,"SHEmptyRecycleBinA"),ew=(EMPTY)GetProcAddress(sh,"SHEmptyRecycleBinW");
 check(create&&destroy&&a&&w&&ea&&ew,"detector dependency exports");if(!create||!destroy||!a||!w||!ea||!ew)ExitProcess(1);
 HANDLE h=create(0,0);DWORD params[2]={8,0x12};check(h!=(HANDLE)-1,"real empty device set");
 check(!w(h,0,params,8)&&GetLastError()==120,"class install explicitly unavailable");
 check(!a(h,0,0,1)&&GetLastError()==87,"NULL inconsistent size rejected");
 params[0]=0;check(!w(h,0,params,8)&&GetLastError()==87,"invalid header rejected");
 check(destroy(h),"device set release");
 check(ea(0,0,7)==(HRESULT)0x80004001&&ew(0,0,7)==(HRESULT)0x80004001,"recycle provider explicitly unavailable, no files removed");
 check(ew(0,0,8)==(HRESULT)0x80070057,"invalid recycle flags rejected");
 check(!failures,"REGRESSION PASS");ExitProcess(failures?1:0);
}
