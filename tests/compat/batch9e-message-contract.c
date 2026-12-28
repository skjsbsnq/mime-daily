#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winnls.h>
static unsigned failures;
static HANDLE ready;
static HWND thread_window, nested_target;
static unsigned nested_calls, chars;
static const WCHAR wide[]=L"A\x3042" L"B";
static const char narrow[]={ 'A',(char)0x82,(char)0xa0,'B',0};
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static BOOL equal_a(const char *a,const char *b){return !lstrcmpA(a,b);}
static LRESULT CALLBACK procW(HWND w,UINT m,WPARAM a,LPARAM b){
 if(m==WM_APP+1){chars=0;return 1;}if(m==WM_APP+2)return chars;if(m==WM_APP+3){nested_target=(HWND)a;return 1;}if(m==WM_APP+4){nested_calls++;return 17;}
 if(m==WM_CHAR){chars=(unsigned)a;return 1;}
 if(m==WM_GETTEXTLENGTH)return 30;
 if(m==WM_GETTEXT){if(nested_target)SendMessageW(nested_target,WM_APP+4,0,0);int n=0;while(n<3&&n+1<(int)a){((WCHAR*)b)[n]=wide[n];n++;}if(a)((WCHAR*)b)[n]=0;return n;}
 if(m==WM_DESTROY){PostQuitMessage(0);return 0;}return DefWindowProcW(w,m,a,b);
}
static LRESULT CALLBACK procA(HWND w,UINT m,WPARAM a,LPARAM b){
 if(m==WM_APP+1){chars=0;return 1;}if(m==WM_APP+2)return chars;
 if(m==WM_CHAR){chars=(chars<<8)|(a&255);return 1;}return DefWindowProcA(w,m,a,b);
}
static void classes(void){WNDCLASSW wc={.lpfnWndProc=procW,.hInstance=GetModuleHandleW(0),.lpszClassName=L"9eMessageW"};RegisterClassW(&wc);WNDCLASSA ac={.lpfnWndProc=procA,.hInstance=wc.hInstance,.lpszClassName="9eMessageA"};RegisterClassA(&ac);}
static HWND make(PCWSTR title){
 HWND w=CreateWindowExW(0,L"9eMessageW",title,WS_OVERLAPPEDWINDOW,20,20,350,250,0,0,GetModuleHandleW(0),0);
 HWND edit=CreateWindowExA(0,"EDIT",narrow,WS_CHILD|ES_MULTILINE,0,0,120,60,w,(HMENU)1,GetModuleHandleW(0),0);(void)edit;
 CreateWindowExW(0,L"LISTBOX",0,WS_CHILD|LBS_HASSTRINGS,0,70,120,60,w,(HMENU)2,GetModuleHandleW(0),0);
 CreateWindowExA(0,"COMBOBOX",0,WS_CHILD|CBS_DROPDOWNLIST|CBS_HASSTRINGS,0,140,120,60,w,(HMENU)3,GetModuleHandleW(0),0);
 CreateWindowExA(0,"9eMessageA",narrow,WS_CHILD,130,0,80,60,w,(HMENU)4,GetModuleHandleW(0),0);
 return w;
}
static void exercise(HWND w,HWND caller){
 char text[24];WCHAR wt[16];HWND edit=GetDlgItem(w,1),list=GetDlgItem(w,2),combo=GetDlgItem(w,3),aw=GetDlgItem(w,4);
 check(edit&&list&&combo&&aw,"find actual edit/list/combo and ANSI procedure windows");
 check(!IsWindowUnicode(edit)&&!IsWindowUnicode(combo)&&!IsWindowUnicode(aw)&&IsWindowUnicode(list),"CreateWindowExA control and custom-window ANSI identity");
 SendMessageW(edit,WM_GETTEXT,16,(LPARAM)wt);check(!lstrcmpW(wt,wide),"ANSI-created edit preserves initial DBCS text as Unicode");
 check(SetWindowTextA(edit,narrow)&&SendMessageA(edit,WM_GETTEXTLENGTH,0,0)==4,"SetWindowTextA and ANSI edit text length count DBCS bytes");
 for(unsigned cap=1;cap<=6;cap++){
  for(unsigned i=0;i<sizeof(text);i++)text[i]=0x55;LRESULT n=SendMessageA(edit,WM_GETTEXT,cap,(LPARAM)text);int want=cap==1?0:cap<4?1:cap==4?3:4;
  BOOL ok=n==want&&text[want]==0;for(int i=0;i<want;i++)ok&=text[i]==narrow[i];for(unsigned i=cap;i<sizeof(text);i++)ok&=text[i]==0x55;check(ok,"WM_GETTEXT keeps DBCS pairs whole and short-buffer guards");
 }
 SendMessageW(w,WM_APP+3,(WPARAM)caller,0);check(SendMessageA(w,WM_GETTEXTLENGTH,0,0)==4,"ANSI GETTEXTLENGTH asks actual text despite overestimated Unicode length");SendMessageW(w,WM_APP+3,0,0);
 SendMessageW(list,LB_RESETCONTENT,0,0);SendMessageW(combo,CB_RESETCONTENT,0,0);
 check(SendMessageA(list,LB_ADDSTRING,0,(LPARAM)narrow)==0&&SendMessageA(combo,CB_ADDSTRING,0,(LPARAM)narrow)==0,"ANSI list/combo strings reach real recipient");
 check(SendMessageA(list,LB_GETTEXTLEN,0,0)==4&&SendMessageA(combo,CB_GETLBTEXTLEN,0,0)==4,"list/combo ANSI lengths count DBCS bytes");
 for(int i=0;i<2;i++){
  HWND target=i?combo:list;UINT msg=i?CB_GETLBTEXT:LB_GETTEXT;for(unsigned j=0;j<sizeof(text);j++)text[j]=0x55;
  check(SendMessageA(target,msg,0,(LPARAM)text)==4&&equal_a(text,narrow)&&text[5]==0x55,"list/combo ANSI output and guard across transport");
  check(SendMessageW(target,msg,0,(LPARAM)wt)==3&&!lstrcmpW(wt,wide),"list/combo Unicode output after ANSI insertion");
 }
 SendMessageW(w,WM_APP+1,0,0);SendMessageA(w,WM_CHAR,0x82a0,0);check(SendMessageW(w,WM_APP+2,0,0)==0x3042,"packed ANSI DBCS WM_CHAR reaches Unicode procedure");
 SendMessageW(aw,WM_APP+1,0,0);SendMessageW(aw,WM_CHAR,0x3042,0);check(SendMessageW(aw,WM_APP+2,0,0)==0x82a0,"Unicode WM_CHAR reaches ANSI procedure as lead then trail");
}
static DWORD WINAPI worker(void *p){(void)p;thread_window=make(L"9e thread target");SetEvent(ready);MSG m;while(GetMessageW(&m,0,0,0)>0)DispatchMessageW(&m);return 0;}
static BOOL contains(PCWSTR s,PCWSTR q){for(;*s;s++){unsigned i=0;while(q[i]&&s[i]==q[i])i++;if(!q[i])return TRUE;}return FALSE;}
static BOOL wait_phase(HANDLE handle,DWORD timeout,const char *phase){char message[160];DWORD result=WaitForSingleObject(handle,timeout);wsprintfA(message,"%s wait result=%lu",phase,result);check(result==WAIT_OBJECT_0,message);return result==WAIT_OBJECT_0;}
static BOOL stop_thread(HANDLE thread,const char *phase){if(wait_phase(thread,3000,phase))return TRUE;char message[160];BOOL terminated=TerminateThread(thread,1);wsprintfA(message,"%s timeout TerminateThread=%d",phase,terminated);check(terminated,message);return wait_phase(thread,3000,phase);}
static BOOL stop_process(HANDLE process,const char *phase){if(wait_phase(process,5000,phase))return TRUE;char message[160];BOOL terminated=TerminateProcess(process,1);wsprintfA(message,"%s timeout TerminateProcess=%d",phase,terminated);check(terminated,message);return wait_phase(process,5000,phase);}
void mainCRTStartup(void){
 classes();if(contains(GetCommandLineW(),L"child")){HWND w=make(L"9e cross bit target");MSG m;while(GetMessageW(&m,0,0,0)>0)DispatchMessageW(&m);ExitProcess(w?0:1);}
 check(GetACP()==932,"isolated VM locale supplies CP932");HWND own=make(L"9e sender");exercise(own,own);
 ready=CreateEventW(0,TRUE,FALSE,0);HANDLE thread=CreateThread(0,0,worker,0,0,0);BOOL worker_ready=FALSE;if(!thread)check(FALSE,"worker readiness thread creation");else{worker_ready=wait_phase(ready,3000,"worker readiness");if(worker_ready&&!thread_window){check(FALSE,"worker readiness window missing");worker_ready=FALSE;}}if(!worker_ready){if(thread){if(thread_window)PostMessageW(thread_window,WM_CLOSE,0,0);if(!stop_thread(thread,"worker cleanup after readiness failure"))ExitProcess(1);CloseHandle(thread);}if(ready)CloseHandle(ready);ExitProcess(1);}exercise(thread_window,own);PostMessageW(thread_window,WM_CLOSE,0,0);if(!stop_thread(thread,"worker shutdown"))ExitProcess(1);CloseHandle(thread);CloseHandle(ready);
 WCHAR exe[1024],cmd[1200];GetModuleFileNameW(0,exe,1024);WCHAR *q=exe+lstrlenW(exe);while(q>exe&&q[-1]!=L'\\')q--;
#ifdef _WIN64
 lstrcpyW(q,L"batch9e-message-contract-x86.exe");
#else
 lstrcpyW(q,L"batch9e-message-contract-x64.exe");
#endif
 wsprintfW(cmd,L"\"%s\" child",exe);STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={0};BOOL child=CreateProcessW(exe,cmd,0,0,FALSE,0,0,0,&si,&pi);check(child,"launch opposite-bitness recipient process");
 HWND remote=0;for(int i=0;i<300&&child&&!remote;i++){remote=FindWindowW(L"9eMessageW",L"9e cross bit target");if(!remote)Sleep(10);}if(child){if(!remote)check(FALSE,"cross-bitness recipient window discovery timeout");if(remote){exercise(remote,own);PostMessageW(remote,WM_CLOSE,0,0);}if(!stop_process(pi.hProcess,remote?"cross-bitness child shutdown":"cross-bitness child cleanup after discovery failure"))ExitProcess(1);CloseHandle(pi.hThread);CloseHandle(pi.hProcess);}
 check(nested_calls>=3,"nested synchronous callbacks reached sender during text-length queries");DestroyWindow(own);check(!failures,"BATCH9E MESSAGE CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
