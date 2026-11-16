#include <mime/win32/winbase.h>
#include <mime/nt.h>
#include <mime/win32/ole2.h>
#include <mime/win32/iphlpapi.h>
typedef NTSTATUS (NTAPI *RAISE)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static unsigned failures;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0); WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); failures+=!ok; }

typedef struct O {void **v;} O;
typedef ULONG (STDMETHODCALLTYPE *REF)(O*);
typedef HRESULT (STDMETHODCALLTYPE *GET)(O*,O**);
typedef HRESULT (STDMETHODCALLTYPE *NEXT)(O*,ULONG,O**,ULONG*);
typedef HRESULT (STDMETHODCALLTYPE *ID)(O*,GUID*);
typedef HRESULT (STDMETHODCALLTYPE *QI)(O*,REFIID,void**);
static void drop(O*o){((REF)o->v[2])(o);}
static BOOL equal(GUID a,GUID b){BYTE *x=(BYTE*)&a,*y=(BYTE*)&b;for(int i=0;i<16;i++)if(x[i]!=y[i])return 0;return 1;}
void mainCRTStartup(void) {
 const GUID cls={0xdcb00c01,0x570f,0x4a9b,{0x8d,0x69,0x19,0x9f,0xdb,0xa5,0x72,0x3b}};
 const GUID iid={0xdcb00000,0x570f,0x4a9b,{0x8d,0x69,0x19,0x9f,0xdb,0xa5,0x72,0x3b}};
 check(CoInitializeEx(0,0)==0,"COM initialization");O*m=0;
 check(CoCreateInstance(&cls,0,1,&iid,(void**)&m)==0&&m,"real NLM manager activation");if(!m)ExitProcess(1);
 GUID bad={0};void *obj=(void*)1;
 check(((QI)m->v[0])(m,&bad,&obj)==(HRESULT)0x80004002&&!obj,"unknown IID rejected");
 O*e=0;check(((GET)m->v[9])(m,&e)==0&&e,"host adapter snapshot enumeration");if(!e)ExitProcess(1);
 O*copy=0;check(((GET)e->v[11])(e,&copy)==0&&copy,"enumerator clone");
 PMIB_IF_TABLE2 table=0;DWORD err=GetIfTable2(&table);check(!err&&table,"independent IP Helper snapshot");
 ULONG count=0;for(;;){O*c=0;ULONG got=0;HRESULT hr=((NEXT)e->v[8])(e,1,&c,&got);if(hr==1){check(!c&&!got,"enumeration end");break;}
 check(hr==0&&c&&got==1,"Next returns one connection");if(!c)break;
 GUID adapter,id;check(((ID)c->v[12])(c,&adapter)==0&&((ID)c->v[11])(c,&id)==0,"adapter and connection identities");
 BOOL found=0;for(ULONG i=0;table&&i<table->NumEntries;i++)if(equal(adapter,table->Table[i].InterfaceGuid)&&table->Table[i].Type!=24)found=1;
 check(found,"connection corresponds to actual non-loopback host adapter");
 O*again=0;typedef HRESULT(STDMETHODCALLTYPE*FIND)(O*,GUID,O**);
 check(((FIND)m->v[10])(m,id,&again)==0&&again,"connection lookup by stable ID");if(again)drop(again);
 typedef HRESULT(STDMETHODCALLTYPE*BOOLGET)(O*,SHORT*);SHORT online=37;
 check(((BOOLGET)c->v[8])(c,&online)==(HRESULT)0x80004001&&online==37,"internet classification explicitly unavailable");
 drop(c);count++;if(count>256){check(0,"bounded enumeration");break;}}
 ULONG actual=0;for(ULONG i=0;table&&i<table->NumEntries;i++)if(table->Table[i].Type!=24)actual++;
 check(actual==count,"complete actual adapter count");if(table)FreeMibTable(table);
 if(copy){O*c=0;ULONG n=0;HRESULT hr=((NEXT)copy->v[8])(copy,1,&c,&n);check((actual&&hr==0&&c)||(!actual&&hr==1&&!c),"clone has independent cursor");if(c)drop(c);drop(copy);}
 drop(e);drop(m);CoUninitialize();check(!failures,"REGRESSION PASS");ExitProcess(failures?1:0);
}
