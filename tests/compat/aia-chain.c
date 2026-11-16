#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include "aia-public-chain.h"
#define DISABLE_AUTH_UPDATE 0x100
#define DISABLE_AIA 0x2000
static unsigned failures;
/* 2026-11-15 UTC, inside every fixture certificate's validity interval. */
static FILETIME fixture_time={0x41dd8000,0x01dd7494};
static void out(const char*s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);}
static void num(DWORD n){char b[16];int i=15;b[i]=0;do{b[--i]='0'+n%10;n/=10;}while(n);out(b+i);}
static void hex(DWORD n){char b[9];for(int i=7;i>=0;i--){b[i]="0123456789abcdef"[n&15];n>>=4;}b[8]=0;out(b);}
static void check(BOOL yes,const char*name){if(!yes){out("FAIL ");out(name);out(" error=");hex(GetLastError());out("\r\n");failures++;}}
static void test(const char*label,HCERTCHAINENGINE engine,PCCERT_CONTEXT leaf,HCERTSTORE extra,DWORD flags,BOOL trusted){
 CERT_CHAIN_PARA p={0};p.cbSize=sizeof(p);p.dwUrlRetrievalTimeout=3000;LPSTR usages[]={szOID_PKIX_KP_SERVER_AUTH};p.RequestedUsage.dwType=USAGE_MATCH_TYPE_AND;p.RequestedUsage.Usage.cUsageIdentifier=1;p.RequestedUsage.Usage.rgpszUsageIdentifier=usages;
 PCCERT_CHAIN_CONTEXT c=0;BOOL ok=CertGetCertificateChain(engine,leaf,&fixture_time,extra,&p,flags|DISABLE_AUTH_UPDATE,0,&c);out(label);out(" build=");num(ok);if(!ok||!c){out("\r\n");failures++;return;}out(" elements=");num(c->rgpChain[0]->cElement);out(" errors=");hex(c->TrustStatus.dwErrorStatus);out("\r\n");
 CERT_CHAIN_POLICY_PARA pp={0};pp.cbSize=sizeof(pp);SSL_EXTRA_CERT_CHAIN_POLICY_PARA s={0};s.cbSize=sizeof(s);s.dwAuthType=AUTHTYPE_SERVER;s.pwszServerName=L"rocket.snssdk.com";pp.pvExtraPolicyPara=&s;CERT_CHAIN_POLICY_STATUS ps={0};ps.cbSize=sizeof(ps);BOOL policy=CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL,c,&pp,&ps);out(" ssl_policy=");hex(ps.dwError);out("\r\n");
 if(trusted)check(c->TrustStatus.dwErrorStatus==0&&policy&&ps.dwError==0,"AIA supplies validated intermediate to trusted root");else check((c->TrustStatus.dwErrorStatus&CERT_TRUST_IS_PARTIAL_CHAIN)&&policy&&ps.dwError!=0,"disabled AIA leaves missing issuer rejected");CertFreeCertificateChain(c);
}
static void reject(const char*label,HCERTCHAINENGINE engine,PCCERT_CONTEXT leaf,HCERTSTORE empty){
 CERT_CHAIN_PARA p={0};p.cbSize=sizeof(p);p.dwUrlRetrievalTimeout=3000;PCCERT_CHAIN_CONTEXT c=0;BOOL ok=CertGetCertificateChain(engine,leaf,&fixture_time,empty,&p,DISABLE_AUTH_UPDATE|CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL,0,&c);check(ok&&c,"negative chain returns diagnostics");if(!c)return;
 CERT_CHAIN_POLICY_PARA pp={0};pp.cbSize=sizeof(pp);CERT_CHAIN_POLICY_STATUS ps={0};ps.cbSize=sizeof(ps);BOOL policy=CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_BASE,c,&pp,&ps);out(label);out(" errors=");hex(c->TrustStatus.dwErrorStatus);out(" policy=");hex(ps.dwError);out("\r\n");check(c->TrustStatus.dwErrorStatus!=0&&policy&&ps.dwError!=0,"AIA does not bypass signature or root trust");CertFreeCertificateChain(c);
}
void mainCRTStartup(void){
 PCCERT_CONTEXT leaf=CertCreateCertificateContext(X509_ASN_ENCODING,leaf_der,sizeof(leaf_der)),root=CertCreateCertificateContext(X509_ASN_ENCODING,root_der,sizeof(root_der));check(leaf&&root,"decode public certificate fixture");if(!leaf||!root)ExitProcess(1);
 HCERTSTORE roots=CertOpenStore(CERT_STORE_PROV_MEMORY,0,0,0,0),empty=CertOpenStore(CERT_STORE_PROV_MEMORY,0,0,0,0);check(roots&&empty,"memory stores");check(CertAddCertificateContextToStore(roots,root,CERT_STORE_ADD_ALWAYS,0),"exclusive public root");CERT_CHAIN_ENGINE_CONFIG config={0};config.cbSize=sizeof(config);config.hExclusiveRoot=roots;config.dwFlags=0x30;HCERTCHAINENGINE engine=0;check(CertCreateCertificateChainEngine(&config,&engine),"exclusive engine");if(!engine)ExitProcess(1);
 test("leaf-only-disable-AIA",engine,leaf,empty,DISABLE_AIA|CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL,FALSE);
 /* Prime only the publicly named issuer URL, not ROOT/AuthRoot or application data. */
 DWORD n=0;BOOL got=CryptGetObjectUrl(URL_OID_CERTIFICATE_ISSUER,(void*)leaf,CRYPT_GET_URL_FROM_EXTENSION,0,&n,0,0,0);check(got&&n,"AIA URLs size");PCRYPT_URL_ARRAY urls=n?HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,n):0;check(urls!=0,"AIA URLs buffer");got=urls&&CryptGetObjectUrl(URL_OID_CERTIFICATE_ISSUER,(void*)leaf,CRYPT_GET_URL_FROM_EXTENSION,urls,&n,0,0,0);check(got&&urls->cUrl,"extract public caIssuers URL");BOOL primed=FALSE;
 if(got)for(DWORD i=0;i<urls->cUrl&&!primed;i++){HCERTSTORE downloaded=0;primed=CryptRetrieveObjectByUrlW(urls->rgwszUrl[i],CONTEXT_OID_CERTIFICATE,CRYPT_RETRIEVE_MULTIPLE_OBJECTS,5000,(void**)&downloaded,0,0,0,0);if(downloaded)CertCloseStore(downloaded,0);}
 check(primed,"prime public issuer URL cache using existing cryptnet API");if(primed){test("leaf-only-cache-hit",engine,leaf,empty,CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL,TRUE);test("leaf-only-AIA-enabled",engine,leaf,empty,0,TRUE);test("leaf-only-disable-AIA-after-cache",engine,leaf,empty,DISABLE_AIA|CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL,FALSE);}
 if(primed){
  BYTE tampered[sizeof(leaf_der)];for(unsigned i=0;i<sizeof(leaf_der);i++)tampered[i]=leaf_der[i];tampered[sizeof(tampered)-1]^=1;
  PCCERT_CONTEXT bad=CertCreateCertificateContext(X509_ASN_ENCODING,tampered,sizeof(tampered));check(bad!=0,"decode signature-tampered fixture");if(bad){reject("tampered-signature",engine,bad,empty);CertFreeCertificateContext(bad);}
  HCERTCHAINENGINE untrusted=0;config.hExclusiveRoot=empty;check(CertCreateCertificateChainEngine(&config,&untrusted),"untrusted-root engine");if(untrusted){reject("exclusive-empty-root",untrusted,leaf,empty);CertFreeCertificateChainEngine(untrusted);}
  HCERTCHAINENGINE disabled=0;config.hExclusiveRoot=roots;config.dwFlags=0x30|DISABLE_AIA;check(CertCreateCertificateChainEngine(&config,&disabled),"engine-level AIA disable");if(disabled){test("engine-disables-AIA",disabled,leaf,empty,CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL,FALSE);CertFreeCertificateChainEngine(disabled);}
 }
 if(urls)HeapFree(GetProcessHeap(),0,urls);CertFreeCertificateChainEngine(engine);CertCloseStore(empty,0);CertCloseStore(roots,0);CertFreeCertificateContext(root);CertFreeCertificateContext(leaf);if(!failures)out("PUBLIC AIA CACHE PROBE PASS\r\n");ExitProcess(failures?1:0);
}
