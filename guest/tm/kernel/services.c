#include "mime_svc_nt.h"

void KiRegisterService(unsigned int number, void *routine, unsigned char stack_args);
#if defined(__x86_64__)
#define REGISTER_ARGS 4
#else
#define REGISTER_ARGS 8
#endif
#define SERVICE(name, args) KiRegisterService(MIME_SVC_##name, (void *)name, (args) > REGISTER_ARGS ? (args) - REGISTER_ARGS : 0)

void NtCommitComplete(void);
void NtCommitEnlistment(void);
void NtCommitTransaction(void);
void NtCreateEnlistment(void);
void NtCreateResourceManager(void);
void NtCreateTransaction(void);
void NtCreateTransactionManager(void);
void NtEnumerateTransactionObject(void);
void NtFreezeTransactions(void);
void NtGetNotificationResourceManager(void);
void NtOpenEnlistment(void);
void NtOpenResourceManager(void);
void NtOpenTransaction(void);
void NtOpenTransactionManager(void);
void NtPrePrepareComplete(void);
void NtPrePrepareEnlistment(void);
void NtPrepareComplete(void);
void NtPrepareEnlistment(void);
void NtPropagationComplete(void);
void NtPropagationFailed(void);
void NtQueryInformationEnlistment(void);
void NtQueryInformationResourceManager(void);
void NtQueryInformationTransaction(void);
void NtQueryInformationTransactionManager(void);
void NtReadOnlyEnlistment(void);
void NtRecoverEnlistment(void);
void NtRecoverResourceManager(void);
void NtRecoverTransactionManager(void);
void NtRegisterProtocolAddressInformation(void);
void NtRenameTransactionManager(void);
void NtRollbackComplete(void);
void NtRollbackEnlistment(void);
void NtRollbackTransaction(void);
void NtRollforwardTransactionManager(void);
void NtSetInformationEnlistment(void);
void NtSetInformationResourceManager(void);
void NtSetInformationTransaction(void);
void NtSetInformationTransactionManager(void);
void NtSinglePhaseReject(void);
void NtThawTransactions(void);

void TmpRegisterServices(void)
{
    SERVICE(NtCommitComplete, 2);
    SERVICE(NtCommitEnlistment, 2);
    SERVICE(NtCommitTransaction, 2);
    SERVICE(NtCreateEnlistment, 8);
    SERVICE(NtCreateResourceManager, 7);
    SERVICE(NtCreateTransaction, 10);
    SERVICE(NtCreateTransactionManager, 6);
    SERVICE(NtEnumerateTransactionObject, 5);
    SERVICE(NtFreezeTransactions, 2);
    SERVICE(NtGetNotificationResourceManager, 7);
    SERVICE(NtOpenEnlistment, 5);
    SERVICE(NtOpenResourceManager, 5);
    SERVICE(NtOpenTransaction, 5);
    SERVICE(NtOpenTransactionManager, 6);
    SERVICE(NtPrePrepareComplete, 2);
    SERVICE(NtPrePrepareEnlistment, 2);
    SERVICE(NtPrepareComplete, 2);
    SERVICE(NtPrepareEnlistment, 2);
    SERVICE(NtPropagationComplete, 4);
    SERVICE(NtPropagationFailed, 3);
    SERVICE(NtQueryInformationEnlistment, 5);
    SERVICE(NtQueryInformationResourceManager, 5);
    SERVICE(NtQueryInformationTransaction, 5);
    SERVICE(NtQueryInformationTransactionManager, 5);
    SERVICE(NtReadOnlyEnlistment, 2);
    SERVICE(NtRecoverEnlistment, 2);
    SERVICE(NtRecoverResourceManager, 1);
    SERVICE(NtRecoverTransactionManager, 1);
    SERVICE(NtRegisterProtocolAddressInformation, 5);
    SERVICE(NtRenameTransactionManager, 2);
    SERVICE(NtRollbackComplete, 2);
    SERVICE(NtRollbackEnlistment, 2);
    SERVICE(NtRollbackTransaction, 2);
    SERVICE(NtRollforwardTransactionManager, 2);
    SERVICE(NtSetInformationEnlistment, 4);
    SERVICE(NtSetInformationResourceManager, 4);
    SERVICE(NtSetInformationTransaction, 4);
    SERVICE(NtSetInformationTransactionManager, 4);
    SERVICE(NtSinglePhaseReject, 2);
    SERVICE(NtThawTransactions, 0);
}
