/* native system service prototypes, shared by user mode and the kernel. */
#ifndef MIME_NTAPI_H
#define MIME_NTAPI_H

#include <mime/nt.h>

#ifndef NTSYSCALLAPI
#ifdef MIME_KERNEL
#define NTSYSCALLAPI
#else
#define NTSYSCALLAPI DECLSPEC_IMPORT
#endif
#endif

typedef void(NTAPI *PPS_APC_ROUTINE)(PVOID arg1, PVOID arg2, PVOID arg3);

NTSYSCALLAPI NTSTATUS NTAPI NtAlertThread(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtGetWriteWatch(HANDLE process_handle, ULONG flags, PVOID base, SIZE_T size, PVOID *addresses, PULONG_PTR count, PULONG granularity);
NTSYSCALLAPI NTSTATUS NTAPI NtResetWriteWatch(HANDLE process_handle, PVOID base, SIZE_T size);
NTSYSCALLAPI NTSTATUS NTAPI NtAllocateVirtualMemoryEx(HANDLE process_handle, PVOID *base, PSIZE_T size, ULONG type, ULONG protect, PMEM_EXTENDED_PARAMETER parameters, ULONG count);
NTSYSCALLAPI NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *base, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG allocation_type, ULONG protect, PMEM_EXTENDED_PARAMETER parameters, ULONG count);
NTSYSCALLAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE process_handle, PVOID *base, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSYSCALLAPI NTSTATUS NTAPI NtApphelpCacheControl(ULONG type, PVOID data);
NTSYSCALLAPI NTSTATUS NTAPI NtCallbackReturn(PVOID result, ULONG result_length, NTSTATUS status);
NTSYSCALLAPI NTSTATUS NTAPI NtCancelIoFile(HANDLE handle, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtCancelTimer(HANDLE handle, PBOOLEAN current);
NTSYSCALLAPI NTSTATUS NTAPI NtClearEvent(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtClose(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtContinue(PCONTEXT context, BOOLEAN test_alert);
NTSYSCALLAPI NTSTATUS NTAPI NtGetCachedSigningLevel(HANDLE file, PULONG flags, PUCHAR level, PUCHAR thumbprint,
                                                    PULONG thumbprint_size, PULONG algorithm);
NTSYSCALLAPI NTSTATUS NTAPI NtSetCachedSigningLevel(ULONG flags, UCHAR requested, PHANDLE sources, ULONG count, HANDLE target);
NTSYSCALLAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSCALLAPI NTSTATUS NTAPI NtCancelIoFileEx(HANDLE handle, PIO_STATUS_BLOCK request, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtCancelSynchronousIoFile(HANDLE thread, PIO_STATUS_BLOCK request, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateNamedPipeFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb, ULONG share, ULONG disposition, ULONG options, ULONG type, ULONG read_mode, ULONG completion_mode, ULONG max_instances, ULONG in_quota, ULONG out_quota, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateIoCompletion(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG concurrency);
NTSYSCALLAPI NTSTATUS NTAPI NtSetIoCompletion(HANDLE handle, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information);
NTSYSCALLAPI NTSTATUS NTAPI NtRemoveIoCompletion(HANDLE handle, PVOID *key, PVOID *apc_context, PIO_STATUS_BLOCK iosb, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtRemoveIoCompletionEx(HANDLE handle, PVOID entries, ULONG count, PULONG removed, PLARGE_INTEGER timeout, BOOLEAN alertable);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenIoCompletion(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAllocateReserveObject(PHANDLE handle, POBJECT_ATTRIBUTES attributes, ULONG type);
NTSYSCALLAPI NTSTATUS NTAPI NtSetIoCompletionEx(HANDLE handle, HANDLE reserve, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateWaitCompletionPacket(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAssociateWaitCompletionPacket(HANDLE packet, HANDLE port, HANDLE target, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information, PBOOLEAN already_signaled);
NTSYSCALLAPI NTSTATUS NTAPI NtCancelWaitCompletionPacket(HANDLE packet, BOOLEAN remove_signaled);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryIoCompletion(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateDirectoryObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateSymbolicLinkObject(PHANDLE handle, ACCESS_MASK access,
                                                        POBJECT_ATTRIBUTES attributes, PUNICODE_STRING target);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateKeyedEvent(PHANDLE result, ACCESS_MASK access, POBJECT_ATTRIBUTES attrs, ULONG flags);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenKeyedEvent(PHANDLE result, ACCESS_MASK access, POBJECT_ATTRIBUTES attrs);
NTSYSCALLAPI NTSTATUS NTAPI NtReleaseKeyedEvent(HANDLE handle, PVOID key, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtWaitForKeyedEvent(HANDLE handle, PVOID key, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateEvent(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, EVENT_TYPE type, BOOLEAN state);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb, PLARGE_INTEGER allocation, ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, PVOID ea, ULONG ea_length);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateKey(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG index, PUNICODE_STRING klass, ULONG options, PULONG disposition);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateMutant(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, BOOLEAN owner);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PLARGE_INTEGER maximum_size, ULONG protect, ULONG allocation, HANDLE file_handle);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateSemaphore(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, LONG initial, LONG maximum);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateThreadEx(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, HANDLE process_handle, PVOID start, PVOID parameter, ULONG flags, SIZE_T zero_bits, SIZE_T stack_size, SIZE_T max_stack_size, PVOID attribute_list);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateTimer(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, TIMER_TYPE type);
NTSYSCALLAPI NTSTATUS NTAPI NtDelayExecution(BOOLEAN alertable, PLARGE_INTEGER interval);
NTSYSCALLAPI NTSTATUS NTAPI NtDeviceIoControlFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSYSCALLAPI NTSTATUS NTAPI NtDisplayString(PUNICODE_STRING s);
NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateObject(HANDLE source_process_handle, HANDLE source, HANDLE target_process_handle, PHANDLE target, ACCESS_MASK access, ULONG attributes, ULONG options);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushBuffersFile(HANDLE handle, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushBuffersFileEx(HANDLE handle, ULONG flags, PVOID parameters, ULONG length, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushInstructionCache(HANDLE process, PVOID base, SIZE_T size);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushProcessWriteBuffers(void);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushVirtualMemory(HANDLE process_handle, PVOID *base, PSIZE_T size, PIO_STATUS_BLOCK iosb);
NTSYSCALLAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE process_handle, PVOID *base, PSIZE_T size, ULONG type);
NTSYSCALLAPI NTSTATUS NTAPI NtFsControlFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSYSCALLAPI ULONG NTAPI NtGetCurrentProcessorNumber(void);
NTSYSCALLAPI ULONG NTAPI NtGetTickCount(void);
NTSYSCALLAPI NTSTATUS NTAPI NtIsProcessInJob(HANDLE process, HANDLE job);
NTSYSCALLAPI NTSTATUS NTAPI NtMapViewOfSection(HANDLE section_handle, HANDLE process_handle, PVOID *base, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, SECTION_INHERIT inherit, ULONG allocation_type, ULONG protect);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenDirectoryObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtPlugPlayControl(ULONG klass, PVOID buffer, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDirectoryObject(HANDLE handle, PVOID buffer, ULONG length, BOOLEAN single,
                                             BOOLEAN restart, PULONG context, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenEvent(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb, ULONG share, ULONG options);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenKey(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenKeyEx(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG options);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenMutant(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenProcess(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PCLIENT_ID cid);
NTSYSCALLAPI NTSTATUS NTAPI NtSuspendProcess(HANDLE process);
NTSYSCALLAPI NTSTATUS NTAPI NtResumeProcess(HANDLE process);
NTSYSCALLAPI NTSTATUS NTAPI NtSetSecurityObject(HANDLE handle, ULONG info, PVOID descriptor);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenThread(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PCLIENT_ID cid);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateLowBoxToken(PHANDLE new_token, HANDLE token, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PVOID package_sid, ULONG capability_count, PVOID capabilities, ULONG handle_count, PHANDLE handles);
/* access tokens. advapi32 declares NtDuplicateToken and NtAdjustPrivilegesToken itself. */
NTSYSCALLAPI NTSTATUS NTAPI NtAdjustGroupsToken(HANDLE token, BOOLEAN reset_to_default, PVOID state, ULONG length, PVOID previous, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtAllocateLocallyUniqueId(PLUID luid);
NTSYSCALLAPI NTSTATUS NTAPI NtCompareTokens(HANDLE first, HANDLE second, PBOOLEAN equal);
NTSYSCALLAPI NTSTATUS NTAPI NtFilterToken(HANDLE token, ULONG flags, PVOID sids_to_disable, PVOID privileges_to_delete, PVOID restricted_sids, PHANDLE new_token);
NTSYSCALLAPI NTSTATUS NTAPI NtImpersonateAnonymousToken(HANDLE thread);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationToken(HANDLE token, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenProcessToken(HANDLE process, ACCESS_MASK access, PHANDLE token);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenProcessTokenEx(HANDLE process, ACCESS_MASK access, ULONG attributes, PHANDLE token);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenSemaphore(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtMakeTemporaryObject(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenSymbolicLinkObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenThreadToken(HANDLE thread, ACCESS_MASK access, BOOLEAN self, PHANDLE token);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenThreadTokenEx(HANDLE thread, ACCESS_MASK access, BOOLEAN self, ULONG attributes, PHANDLE token);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenTimer(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtProtectVirtualMemory(HANDLE process_handle, PVOID *base, PSIZE_T size, ULONG protect, PULONG old);
NTSYSCALLAPI NTSTATUS NTAPI NtLockVirtualMemory(HANDLE process, PVOID *base, PSIZE_T size, ULONG map_type);
NTSYSCALLAPI NTSTATUS NTAPI NtUnlockVirtualMemory(HANDLE process, PVOID *base, PSIZE_T size, ULONG map_type);
NTSYSCALLAPI NTSTATUS NTAPI NtPulseEvent(HANDLE handle, PLONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryAttributesFile(POBJECT_ATTRIBUTES attributes, PFILE_BASIC_INFORMATION info);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDebugFilterState(ULONG component, ULONG level);
NTSYSCALLAPI NTSTATUS NTAPI NtSetDebugFilterState(ULONG component, ULONG level, BOOLEAN state);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDefaultLocale(BOOLEAN user, LCID *locale);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDefaultUILanguage(LANGID *lang);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FILE_INFORMATION_CLASS klass, BOOLEAN single, PUNICODE_STRING pattern, BOOLEAN restart);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryDirectoryFileEx(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FILE_INFORMATION_CLASS klass, ULONG flags, PUNICODE_STRING pattern);
NTSYSCALLAPI NTSTATUS NTAPI NtNotifyChangeDirectoryFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, ULONG filter, BOOLEAN watch_tree);
NTSYSCALLAPI NTSTATUS NTAPI NtNotifyChangeDirectoryFileEx(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, ULONG filter, BOOLEAN watch_tree, ULONG information_class);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryFullAttributesFile(POBJECT_ATTRIBUTES attributes, PFILE_NETWORK_OPEN_INFORMATION info);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FILE_INFORMATION_CLASS klass);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationJobObject(HANDLE job, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationProcess(HANDLE handle, PROCESSINFOCLASS klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationThread(HANDLE handle, THREADINFOCLASS klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationToken(HANDLE token, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInstallUILanguage(LANGID *lang);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryLicenseValue(PUNICODE_STRING name, PULONG type, PVOID data, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryObject(HANDLE handle, OBJECT_INFORMATION_CLASS klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryPerformanceCounter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySection(HANDLE handle, ULONG klass, PVOID info, SIZE_T length, PSIZE_T returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySymbolicLinkObject(HANDLE handle, PUNICODE_STRING target, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtPowerInformation(ULONG level, PVOID input, ULONG input_length, PVOID output, ULONG output_length);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySystemInformationEx(SYSTEM_INFORMATION_CLASS klass, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySystemInformation(SYSTEM_INFORMATION_CLASS klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySystemEnvironmentValueEx(PUNICODE_STRING name, PGUID guid, PVOID buffer, PULONG size,
                                                            PULONG attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtSetSystemEnvironmentValueEx(PUNICODE_STRING name, PGUID guid, PVOID value, ULONG length,
                                                          ULONG attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtEnumerateSystemEnvironmentValuesEx(ULONG information_class, PVOID buffer, PULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySystemEnvironmentValue(PUNICODE_STRING name, PWSTR value, USHORT length,
                                                          PUSHORT returned);
NTSYSCALLAPI NTSTATUS NTAPI NtSetSystemEnvironmentValue(PUNICODE_STRING name, PUNICODE_STRING value);
NTSYSCALLAPI NTSTATUS NTAPI NtSetSystemInformation(SYSTEM_INFORMATION_CLASS klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtSystemDebugControl(ULONG command, PVOID input, ULONG input_length, PVOID output,
                                               ULONG output_length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtShutdownSystem(SHUTDOWN_ACTION action);
NTSYSCALLAPI NTSTATUS NTAPI NtInitiatePowerAction(ULONG action, ULONG lightest_state, ULONG flags, BOOLEAN asynchronous);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySystemTime(PLARGE_INTEGER time);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryTimerResolution(PULONG maximum, PULONG minimum, PULONG current);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryValueKey(HANDLE key, PUNICODE_STRING name, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE process_handle, PVOID base, MEMORY_INFORMATION_CLASS klass, PVOID info, SIZE_T length, PSIZE_T returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryVolumeInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FS_INFORMATION_CLASS klass);
NTSYSCALLAPI NTSTATUS NTAPI NtSetVolumeInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FS_INFORMATION_CLASS klass);
NTSYSCALLAPI NTSTATUS NTAPI NtQueueApcThread(HANDLE handle, PPS_APC_ROUTINE routine, PVOID arg1, PVOID arg2, PVOID arg3);
NTSYSCALLAPI NTSTATUS NTAPI NtRaiseException(PEXCEPTION_RECORD record, PCONTEXT context, BOOLEAN first_chance);
NTSYSCALLAPI NTSTATUS NTAPI NtLockFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK iosb, PLARGE_INTEGER offset, PLARGE_INTEGER length, ULONG key, BOOLEAN immediate, BOOLEAN exclusive);
NTSYSCALLAPI NTSTATUS NTAPI NtUnlockFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PLARGE_INTEGER offset, PLARGE_INTEGER length, ULONG key);
NTSYSCALLAPI NTSTATUS NTAPI NtReadFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, PLARGE_INTEGER offset, PULONG key);
NTSYSCALLAPI NTSTATUS NTAPI NtReadFileScatter(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID segments, ULONG length, PLARGE_INTEGER offset, PULONG key);
NTSYSCALLAPI NTSTATUS NTAPI NtWriteFileGather(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID segments, ULONG length, PLARGE_INTEGER offset, PULONG key);
NTSYSCALLAPI NTSTATUS NTAPI NtReadVirtualMemory(HANDLE process_handle, PVOID base, PVOID buffer, SIZE_T size, PSIZE_T read);
NTSYSCALLAPI NTSTATUS NTAPI NtReleaseMutant(HANDLE handle, PLONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryMutant(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtReleaseSemaphore(HANDLE handle, LONG count, PLONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtQuerySemaphore(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryEvent(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtResetEvent(HANDLE handle, PLONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtResumeThread(HANDLE handle, PULONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtSuspendThread(HANDLE handle, PULONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtSetEvent(HANDLE handle, PLONG previous);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, FILE_INFORMATION_CLASS klass);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationObject(HANDLE handle, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationProcess(HANDLE handle, PROCESSINFOCLASS klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationThread(HANDLE handle, THREADINFOCLASS klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationVirtualMemory(HANDLE process, ULONG klass, ULONG_PTR count, PVOID entries, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtSetTimer(HANDLE handle, PLARGE_INTEGER due, PVOID apc, PVOID apc_context, BOOLEAN resume, LONG period, PBOOLEAN previous);
NTSYSCALLAPI NTSTATUS NTAPI NtSetTimerResolution(ULONG desired, BOOLEAN set, PULONG current);
NTSYSCALLAPI NTSTATUS NTAPI NtSignalAndWaitForSingleObject(HANDLE signal, HANDLE wait, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtTerminateProcess(HANDLE handle, NTSTATUS exit_status);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateJobObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenJobObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAssignProcessToJobObject(HANDLE job, HANDLE process);
NTSYSCALLAPI NTSTATUS NTAPI NtTerminateJobObject(HANDLE job, NTSTATUS status);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationJobObject(HANDLE job, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtTerminateThread(HANDLE handle, NTSTATUS exit_status);
NTSYSCALLAPI NTSTATUS NTAPI NtTestAlert(void);
NTSYSCALLAPI NTSTATUS NTAPI NtTraceControl(ULONG code, PVOID in, ULONG in_len, PVOID out, ULONG out_len, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtTraceEvent(HANDLE handle, ULONG flags, ULONG length, PVOID data);
NTSYSCALLAPI NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE process_handle, PVOID base);
NTSYSCALLAPI NTSTATUS NTAPI NtUnmapViewOfSectionEx(HANDLE process_handle, PVOID base, ULONG flags);
NTSYSCALLAPI NTSTATUS NTAPI NtWaitForMultipleObjects(ULONG count, PHANDLE handles, WAIT_TYPE type, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtWaitForSingleObject(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtWriteFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context, PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, PLARGE_INTEGER offset, PULONG key);
NTSYSCALLAPI NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE process_handle, PVOID base, PVOID buffer, SIZE_T size, PSIZE_T written);
NTSYSCALLAPI NTSTATUS NTAPI NtYieldExecution(void);
NTSYSCALLAPI NTSTATUS NTAPI NtAlertThreadByThreadId(HANDLE thread_id);
NTSYSCALLAPI NTSTATUS NTAPI NtWaitForAlertByThreadId(PVOID hint, PLARGE_INTEGER timeout);

NTSYSCALLAPI NTSTATUS NTAPI NtEnumerateKey(HANDLE key, ULONG index, ULONG klass, PVOID info, ULONG length,
                                           PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtEnumerateValueKey(HANDLE key, ULONG index, ULONG klass, PVOID info, ULONG length,
                                                PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationKey(HANDLE key, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryKey(HANDLE key, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG title_index, ULONG type,
                                          PVOID data, ULONG size);
NTSYSCALLAPI NTSTATUS NTAPI NtDeleteKey(HANDLE key);
NTSYSCALLAPI NTSTATUS NTAPI NtDeleteValueKey(HANDLE key, PUNICODE_STRING name);
NTSYSCALLAPI NTSTATUS NTAPI NtFlushKey(HANDLE key);
NTSYSCALLAPI NTSTATUS NTAPI NtLoadKey(POBJECT_ATTRIBUTES target, POBJECT_ATTRIBUTES source);
NTSYSCALLAPI NTSTATUS NTAPI NtLoadKeyEx(POBJECT_ATTRIBUTES target, POBJECT_ATTRIBUTES source, ULONG flags, HANDLE trust_key, HANDLE event, ACCESS_MASK access, PHANDLE root, PVOID reserved);
NTSYSCALLAPI NTSTATUS NTAPI NtUnloadKey(POBJECT_ATTRIBUTES target);
NTSYSCALLAPI NTSTATUS NTAPI NtNotifyChangeKey(HANDLE key, HANDLE event, PVOID apc_routine, PVOID apc_context,
                                              PIO_STATUS_BLOCK iosb, ULONG filter, BOOLEAN subtree, PVOID buffer,
                                              ULONG length, BOOLEAN async);
NTSYSCALLAPI NTSTATUS NTAPI NtNotifyChangeMultipleKeys(HANDLE key, ULONG count, POBJECT_ATTRIBUTES subordinate,
                                                       HANDLE event, PVOID apc_routine, PVOID apc_context,
                                                       PIO_STATUS_BLOCK iosb, ULONG filter, BOOLEAN subtree,
                                                       PVOID buffer, ULONG buffer_length, BOOLEAN async);
/* windows notification facility. */

typedef struct _WNF_STATE_NAME {
    ULONG Data[2];
} WNF_STATE_NAME, *PWNF_STATE_NAME;
typedef const WNF_STATE_NAME *PCWNF_STATE_NAME;
typedef GUID WNF_TYPE_ID, *PWNF_TYPE_ID;
typedef const WNF_TYPE_ID *PCWNF_TYPE_ID;
typedef ULONG WNF_CHANGE_STAMP, *PWNF_CHANGE_STAMP;
typedef enum _WNF_STATE_NAME_LIFETIME {
    WnfWellKnownStateName = 0,
    WnfPermanentStateName = 1,
    WnfPersistentStateName = 2,
    WnfTemporaryStateName = 3,
} WNF_STATE_NAME_LIFETIME;
typedef enum _WNF_DATA_SCOPE {
    WnfDataScopeSystem = 0,
    WnfDataScopeSession = 1,
    WnfDataScopeUser = 2,
    WnfDataScopeProcess = 3,
    WnfDataScopeMachine = 4,
    WnfDataScopePhysicalMachine = 5,
} WNF_DATA_SCOPE;
typedef enum _WNF_STATE_NAME_INFORMATION {
    WnfInfoStateNameExist = 0,
    WnfInfoSubscribersPresent = 1,
    WnfInfoIsQuiescent = 2,
} WNF_STATE_NAME_INFORMATION;
#define WNF_MAX_STATE_SIZE 4096

NTSYSCALLAPI NTSTATUS NTAPI NtCreateWnfStateName(PWNF_STATE_NAME state_name, WNF_STATE_NAME_LIFETIME lifetime,
                                                 WNF_DATA_SCOPE scope, BOOLEAN persistent, PCWNF_TYPE_ID type_id,
                                                 ULONG maximum_size, PVOID descriptor);
NTSYSCALLAPI NTSTATUS NTAPI NtDeleteWnfStateName(PCWNF_STATE_NAME state_name);
NTSYSCALLAPI NTSTATUS NTAPI NtUpdateWnfStateData(PCWNF_STATE_NAME state_name, const VOID *buffer, ULONG length,
                                                 PCWNF_TYPE_ID type_id, const VOID *explicit_scope,
                                                 WNF_CHANGE_STAMP matching_stamp, ULONG check_stamp);
NTSYSCALLAPI NTSTATUS NTAPI NtDeleteWnfStateData(PCWNF_STATE_NAME state_name, const VOID *explicit_scope);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryWnfStateData(PCWNF_STATE_NAME state_name, PCWNF_TYPE_ID type_id,
                                                const VOID *explicit_scope, PWNF_CHANGE_STAMP change_stamp,
                                                PVOID buffer, PULONG buffer_size);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryWnfStateNameInformation(PCWNF_STATE_NAME state_name,
                                                           WNF_STATE_NAME_INFORMATION information_class,
                                                           const VOID *explicit_scope, PVOID information,
                                                           ULONG information_size);
NTSYSCALLAPI NTSTATUS NTAPI NtSubscribeWnfStateChange(PCWNF_STATE_NAME state_name, WNF_CHANGE_STAMP change_stamp,
                                                      ULONG event_mask, PULONG64 subscription_id);
NTSYSCALLAPI NTSTATUS NTAPI NtUnsubscribeWnfStateChange(PCWNF_STATE_NAME state_name);
NTSYSCALLAPI NTSTATUS NTAPI NtSetWnfProcessNotificationEvent(HANDLE event);
NTSYSCALLAPI NTSTATUS NTAPI NtGetCompleteWnfStateSubscription(PWNF_STATE_NAME old_state_name,
                                                              PULONG64 old_subscription_id,
                                                              ULONG old_event_mask, ULONG old_status,
                                                              PVOID new_delivery_descriptor, ULONG descriptor_size);

NTSYSCALLAPI NTSTATUS NTAPI NtAddAtom(PWSTR name, ULONG length, PUSHORT atom);
NTSYSCALLAPI NTSTATUS NTAPI NtAddAtomEx(PWSTR name, ULONG length, PUSHORT atom, ULONG flags);
NTSYSCALLAPI NTSTATUS NTAPI NtFindAtom(PWSTR name, ULONG length, PUSHORT atom);
NTSYSCALLAPI NTSTATUS NTAPI NtDeleteAtom(USHORT atom);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationAtom(USHORT atom, ULONG klass, PVOID info, ULONG length,
                                                   PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateUserProcess(PHANDLE process, PHANDLE thread, ACCESS_MASK process_access,
    ACCESS_MASK thread_access, POBJECT_ATTRIBUTES process_attributes, POBJECT_ATTRIBUTES thread_attributes,
    ULONG process_flags, ULONG thread_flags, PRTL_USER_PROCESS_PARAMETERS parameters, PVOID create_info,
    PVOID attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCreatePort(PHANDLE handle, POBJECT_ATTRIBUTES attributes, PVOID port_attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcConnectPort(PHANDLE handle, PUNICODE_STRING port_name, POBJECT_ATTRIBUTES attributes,
                                 PVOID port_attributes, ULONG flags, PVOID required_sid, PVOID message,
                                 PSIZE_T length, PVOID out_attributes, PVOID in_attributes, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcConnectPortEx(PHANDLE handle, POBJECT_ATTRIBUTES connection_attributes,
                                   POBJECT_ATTRIBUTES client_attributes, PVOID port_attributes, ULONG flags,
                                   PVOID server_requirements, PVOID message, PSIZE_T length, PVOID out_attributes,
                                   PVOID in_attributes, PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcAcceptConnectPort(PHANDLE handle, HANDLE connection_handle, ULONG flags,
                                       POBJECT_ATTRIBUTES attributes, PVOID port_attributes, PVOID context,
                                       PVOID request_message, PVOID message_attributes, BOOLEAN accept);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCreatePortSection(HANDLE port_handle, ULONG flags, HANDLE section_handle, SIZE_T size,
                                       PHANDLE alpc_section, PSIZE_T actual_size);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcDeletePortSection(HANDLE port_handle, ULONG flags, HANDLE alpc_section);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCreateSectionView(HANDLE port_handle, ULONG flags, PVOID view_attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcDeleteSectionView(HANDLE port_handle, ULONG flags, PVOID base);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCreateSecurityContext(HANDLE port_handle, ULONG flags, PVOID security_attribute);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcDeleteSecurityContext(HANDLE port_handle, ULONG flags, HANDLE context);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcRevokeSecurityContext(HANDLE port_handle, ULONG flags, HANDLE context);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCreateResourceReserve(HANDLE port_handle, ULONG flags, SIZE_T size, PHANDLE reserve);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcDeleteResourceReserve(HANDLE port_handle, ULONG flags, HANDLE reserve);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcSendWaitReceivePort(HANDLE handle, ULONG flags, PVOID send, PVOID send_attributes,
                                         PVOID receive_buffer, PSIZE_T length, PVOID receive_attributes,
                                         PLARGE_INTEGER timeout);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcCancelMessage(HANDLE port_handle, ULONG flags, PVOID context_attribute);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcDisconnectPort(HANDLE port_handle, ULONG flags);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcImpersonateClientOfPort(HANDLE port_handle, PVOID message, PVOID flags);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcImpersonateClientContainerOfPort(HANDLE port_handle, PVOID message, ULONG flags);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcOpenSenderProcess(PHANDLE handle, HANDLE port_handle, PVOID message, ULONG flags,
                                       ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcOpenSenderThread(PHANDLE handle, HANDLE port_handle, PVOID message, ULONG flags,
                                      ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcQueryInformationMessage(HANDLE port_handle, PVOID message, ULONG klass, PVOID info, ULONG length,
                                             PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcQueryInformation(HANDLE port_handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtAlpcSetInformation(HANDLE port_handle, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateWorkerFactory(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, HANDLE port_handle,
                                     HANDLE process_handle, PVOID start, PVOID parameter, ULONG maximum,
                                     SIZE_T stack_reserve, SIZE_T stack_commit);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationWorkerFactory(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationWorkerFactory(HANDLE handle, ULONG klass, PVOID info, ULONG length);
NTSYSCALLAPI NTSTATUS NTAPI NtShutdownWorkerFactory(HANDLE handle, volatile LONG *pending);
NTSYSCALLAPI NTSTATUS NTAPI NtReleaseWorkerFactoryWorker(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtWorkerFactoryWorkerReady(HANDLE handle);
NTSYSCALLAPI NTSTATUS NTAPI NtWaitForWorkViaWorkerFactory(HANDLE handle, PVOID packets, ULONG count, PULONG removed, PVOID deferred);
#endif
