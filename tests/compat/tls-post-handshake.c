/* Host state-machine regression; the runner includes the real TlsPostHandshake body. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef unsigned char BYTE;
typedef size_t SIZE_T;
typedef int32_t SECURITY_STATUS;
#define SEC_E_OK 0
#define SEC_E_INSUFFICIENT_MEMORY ((int32_t)0x80090300)
#define REC_ALERT 21
#define REC_HANDSHAKE 22
#define HS_KEY_UPDATE 24
typedef struct { SIZE_T PendingSkip; bool KeyUpdatePending, SentClose, AlertPending; BYTE AlertLevel, AlertNumber; struct { bool Failed; } Out; unsigned updates, alerts; } TLS;
static void send_key_update(TLS *t) { t->updates++; t->KeyUpdatePending = false; }
static void write_record(TLS *t, BYTE type, const BYTE *data, SIZE_T size) { (void)type; (void)data; (void)size; t->alerts++; }
#include "tls-post-handshake-body.inc"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void) {
 TLS t={.PendingSkip=542}; SIZE_T consumed=99;
 CHECK(TlsPostHandshake(&t,0,&consumed)==SEC_E_OK); CHECK(consumed==0); CHECK(t.PendingSkip==542);
 CHECK(TlsPostHandshake(&t,541,&consumed)==SEC_E_OK); CHECK(consumed==0); CHECK(t.PendingSkip==542);
 CHECK(TlsPostHandshake(&t,549,&consumed)==SEC_E_OK); CHECK(consumed==542); CHECK(t.PendingSkip==0);
 CHECK(TlsPostHandshake(&t,0,&consumed)==SEC_E_OK); CHECK(consumed==0);
 t.PendingSkip=542;t.KeyUpdatePending=true;
 CHECK(TlsPostHandshake(&t,0,&consumed)==SEC_E_OK);CHECK(t.updates==1);CHECK(t.PendingSkip==542);
 CHECK(TlsPostHandshake(&t,542,&consumed)==SEC_E_OK);CHECK(consumed==542);CHECK(t.updates==1);
 t.PendingSkip=7;t.AlertPending=true;
 CHECK(TlsPostHandshake(&t,0,&consumed)==SEC_E_OK);CHECK(t.alerts==1);CHECK(t.SentClose);CHECK(t.PendingSkip==7);
 CHECK(TlsPostHandshake(&t,7,&consumed)==SEC_E_OK);CHECK(consumed==7);CHECK(t.alerts==1);
 t.Out.Failed=true;CHECK(TlsPostHandshake(&t,0,&consumed)==SEC_E_INSUFFICIENT_MEMORY);
 puts("TLS POST-HANDSHAKE REGRESSION PASS");return 0;
}
