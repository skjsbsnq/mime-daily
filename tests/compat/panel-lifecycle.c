#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
static COLORREF color=0x00ff00ff;
static void out(const char*s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);}
static LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l){if(m==WM_PAINT){PAINTSTRUCT ps;HDC dc=BeginPaint(h,&ps);RECT r;GetClientRect(h,&r);HBRUSH b=CreateSolidBrush(GetWindowLongPtrW(h,GWLP_USERDATA)?color:0x00402010);FillRect(dc,&r,b);DeleteObject(b);EndPaint(h,&ps);return 0;}return DefWindowProcW(h,m,w,l);}
static void phase(const char*s){out(s);out("\r\n");DWORD end=GetTickCount()+2500;do{MSG msg;while(PeekMessageW(&msg,0,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}MsgWaitForMultipleObjectsEx(0,0,15,QS_ALLINPUT,MWMO_INPUTAVAILABLE);}while((LONG)(end-GetTickCount())>0);}
void mainCRTStartup(void){HINSTANCE inst=GetModuleHandleW(0);WNDCLASSW c={.style=CS_DBLCLKS|CS_SAVEBITS,.lpfnWndProc=proc,.hInstance=inst,.lpszClassName=L"MimePanelLifecycle"};if(!RegisterClassW(&c)){out("FAIL register\r\n");ExitProcess(1);}HWND owner=CreateWindowExW(0,c.lpszClassName,L"Mime panel lifecycle test",WS_OVERLAPPEDWINDOW|WS_VISIBLE,250,250,520,330,0,0,inst,0);if(!owner){out("FAIL owner\r\n");ExitProcess(1);}UpdateWindow(owner);RECT r;GetWindowRect(owner,&r);HWND panel=CreateWindowExW(0,c.lpszClassName,L"Mime bare owned panel",WS_POPUP|WS_CLIPSIBLINGS,r.left+45,r.top+65,140,40,owner,0,inst,0);if(!panel){DestroyWindow(owner);out("FAIL panel\r\n");ExitProcess(1);}SetWindowLongPtrW(panel,GWLP_USERDATA,1);ShowWindow(panel,SW_SHOWNOACTIVATE);UpdateWindow(panel);phase("PHASE show");
SetWindowPos(panel,0,r.left+230,r.top+130,140,40,SWP_NOZORDER|SWP_NOACTIVATE);color=0x0000ffff;InvalidateRect(panel,0,FALSE);UpdateWindow(panel);phase("PHASE move");
ShowWindow(panel,SW_HIDE);out(IsWindowVisible(panel)?"FAIL hidden state\r\n":"API hidden\r\n");phase("PHASE hide");
ShowWindow(panel,SW_SHOWNOACTIVATE);phase("PHASE reshow_cached");
color=0x00ffff00;InvalidateRect(panel,0,FALSE);UpdateWindow(panel);phase("PHASE reshow");
ShowWindow(panel,SW_HIDE);SetWindowPos(panel,0,r.left+70,r.top+155,180,55,SWP_NOZORDER|SWP_NOACTIVATE);ShowWindow(panel,SW_SHOWNOACTIVATE);UpdateWindow(panel);phase("PHASE resize_reshow");
for(int i=0;i<8;i++){ShowWindow(panel,SW_HIDE);ShowWindow(panel,SW_SHOWNOACTIVATE);}phase("PHASE rapid");
ShowWindow(owner,SW_HIDE);phase("PHASE owner_hide");ShowWindow(owner,SW_SHOWNOACTIVATE);UpdateWindow(owner);phase("PHASE owner_reshow");
ShowWindow(panel,SW_HIDE);phase("PHASE final_hide");
DestroyWindow(panel);phase("PHASE destroy");DestroyWindow(owner);out("LIFECYCLE API PASS; host pixels require separate validation\r\n");ExitProcess(0);}
