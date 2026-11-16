/* Bounded public API regression; never prints machine identifiers or strings. */
#include <mime/win32/winbase.h>
static unsigned failures;
static void out(const char *s) { DWORD n=0,w; while(s[n]) n++; WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0); }
static void check(int ok,const char *s) { if(!ok) {out("FAIL ");out(s);out("\r\n");failures++;} }
static ULONG rd32(const BYTE *p) { return p[0] | ((ULONG)p[1]<<8) | ((ULONG)p[2]<<16) | ((ULONG)p[3]<<24); }
static void ref(const BYTE *p,unsigned at,unsigned count) { check(at<p[1] && p[at]<=count,"string index bounds"); }
void mainCRTStartup(void) {
    DWORD ids[2]={0xa5a5a5a5,0xa5a5a5a5};
    UINT en=EnumSystemFirmwareTables(0x52534d42,0,0);
    check(en==4,"enumeration size");
    check(EnumSystemFirmwareTables(0x52534d42,ids,1)==4 && ids[0]==0xa5a5a5a5,"short enumeration size and unchanged output");
    check(EnumSystemFirmwareTables(0x52534d42,ids,sizeof(ids))==4 && ids[0]==0 && ids[1]==0xa5a5a5a5,"enumeration and output guard");
    UINT n=GetSystemFirmwareTable(0x52534d42,0,0,0);
    if(n<8||n>65536) { check(0,"firmware size bounds"); ExitProcess(1); }
    BYTE *base=HeapAlloc(GetProcessHeap(),0,n+2), *b=base+1;
    if(!base) ExitProcess(1);
    for(UINT i=0;i<n+2;i++) base[i]=0xa5;
    check(GetSystemFirmwareTable(0x52534d42,0,b,n-1)==n,"short buffer required size");
    for(UINT i=0;i<n+2;i++) if(base[i]!=0xa5) {check(0,"short buffer leaves output unchanged");break;}
    check(GetSystemFirmwareTable(0x52534d42,0,b,n)==n,"firmware read size");
    check(base[0]==0xa5 && base[n+1]==0xa5,"firmware output guards");
    ULONG size=rd32(b+4);
    if(size!=n-8) {check(0,"raw header length excludes structure padding"); if(size>n-8) ExitProcess(1);}
    BYTE *p=b+8,*end=p+size;
    static const BYTE types[]={0,1,2,3,4,16,17,32,43,127};
    static const BYTE lengths[]={20,27,15,21,42,23,40,11,31,4};
    unsigned tables=0;
    while(p<end) {
        if(end-p<4||p[1]<4||p[1]>end-p) {check(0,"formatted header bounds");break;}
        check(tables<sizeof(types) && p[0]==types[tables] && p[1]==lengths[tables],"formatted section exact length and type");
        BYTE *s=p+p[1],*next=0; unsigned count=0;
        if(end-s>=2 && !s[0]&&!s[1]) next=s+2;
        else while(s<end) {count++;while(s<end&&*s)s++;if(s>=end)break;s++;if(s<end&&!*s){next=s+1;break;}}
        if(!next) {check(0,"string set terminator");break;}
        switch(p[0]) {
        case 0: ref(p,4,count);ref(p,5,count);ref(p,8,count);break;
        case 1: for(unsigned i=4;i<8;i++) ref(p,i,count);ref(p,25,count);ref(p,26,count);break;
        case 2: for(unsigned i=4;i<9;i++) ref(p,i,count);ref(p,10,count);break;
        case 3: ref(p,4,count);for(unsigned i=6;i<9;i++) ref(p,i,count);break;
        case 4: ref(p,4,count);ref(p,7,count);ref(p,16,count);for(unsigned i=32;i<35;i++) ref(p,i,count);break;
        case 17: ref(p,16,count);ref(p,17,count);for(unsigned i=23;i<27;i++) ref(p,i,count);break;
        case 43: ref(p,18,count);break;
        }
        tables++;p=next;
    }
    check(tables==sizeof(types)&&p==end,"complete bounded traversal");
    SetLastError(0);
    check(GetSystemFirmwareTable(0x52534d42,1,b,n)==0 && GetLastError()==87,"invalid table ID rejected");
    SetLastError(0);
    check(GetSystemFirmwareTable(0x12345678,0,b,n)==0 && GetLastError()!=0,"invalid provider rejected");
    HeapFree(GetProcessHeap(),0,base);
    if(!failures) out("SMBIOS LAYOUT REGRESSION PASS\r\n");
    ExitProcess(failures?1:0);
}
