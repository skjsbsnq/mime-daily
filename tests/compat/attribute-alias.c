/* Regression for a negative leaf probe followed by creation through a trailing
 * separator alias. All changes stay in one newly created temporary directory. */
#include <mime/win32/winbase.h>
static int failures;
static void out(const char*s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);}
static void check(BOOL ok,const char*s){out(ok?"PASS ":"FAIL ");out(s);out("\r\n");if(!ok)failures++;}
static void copy(WCHAR*d,LPCWSTR s){while((*d++=*s++));}
static void append(WCHAR*d,LPCWSTR s){while(*d)d++;copy(d,s);}
static BOOL directory(LPCWSTR p){DWORD a=GetFileAttributesW(p);return a!=INVALID_FILE_ATTRIBUTES&&(a&FILE_ATTRIBUTE_DIRECTORY);}
static BOOL missing(LPCWSTR p){DWORD a=GetFileAttributesW(p);DWORD e=GetLastError();return a==INVALID_FILE_ATTRIBUTES&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND);}
static void warm(LPCWSTR p){for(int i=0;i<4;i++)GetFileAttributesW(p);}
void mainCRTStartup(void){WCHAR root[360],plain[400],slash[404],other[400];DWORD n=GetTempPathW(260,root);if(!n||n>220)ExitProcess(2);append(root,L"mime-attribute-alias-");n=0;while(root[n])n++;DWORD pid=GetCurrentProcessId(),tick=GetTickCount();for(int i=0;i<8;i++){root[n++]=L'a'+(pid&15);pid>>=4;root[n++]=L'a'+(tick&15);tick>>=4;}root[n]=0;if(!CreateDirectoryW(root,0))ExitProcess(3);
copy(plain,root);append(plain,L"\\cef");copy(slash,plain);append(slash,L"\\");
warm(plain);check(missing(plain),"negative leaf cached before creation");check(CreateDirectoryW(slash,0),"create directory through trailing separator");check(directory(plain),"leaf immediately sees trailing-separator creation");check(directory(slash),"trailing-separator probe sees new directory");warm(plain);warm(slash);check(RemoveDirectoryW(slash),"remove directory through trailing separator");check(missing(plain),"leaf immediately sees trailing-separator removal");check(missing(slash),"trailing-separator probe sees removal");
warm(slash);check(CreateDirectoryW(plain,0),"create directory through plain leaf");check(directory(slash),"trailing-separator negative probe does not survive plain creation");check(directory(plain),"plain creation retains directory attributes");
copy(other,root);append(other,L"\\renamed");warm(other);check(MoveFileExW(plain,other,0),"rename directory after warmed destination miss");check(missing(plain)&&missing(slash),"old directory aliases disappear after rename");check(directory(other),"renamed directory immediately visible");check(RemoveDirectoryW(other),"remove renamed test directory");
copy(plain,root);append(plain,L"\\regular");copy(slash,plain);append(slash,L"\\");HANDLE h=CreateFileW(plain,GENERIC_WRITE,0,0,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,0);check(h!=INVALID_HANDLE_VALUE,"create regular file control");if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);warm(plain);DWORD a=GetFileAttributesW(plain);check(a!=INVALID_FILE_ATTRIBUTES&&!(a&FILE_ATTRIBUTE_DIRECTORY),"regular file leaf remains non-directory");check(!directory(slash),"separator alias must not turn regular file into directory");check(DeleteFileW(plain),"delete regular test file");check(missing(plain),"regular file negative result reflects deletion");check(directory(L"C:\\"),"root directory semantics retained");check(RemoveDirectoryW(root),"temporary test tree fully removed");out(failures?"ATTRIBUTE ALIAS REGRESSION FAIL\r\n":"ATTRIBUTE ALIAS REGRESSION PASS\r\n");ExitProcess(failures?1:0);}
