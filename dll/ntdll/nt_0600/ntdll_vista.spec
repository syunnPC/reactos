@ stdcall LdrRegisterDllNotification(long ptr ptr ptr)
@ stdcall LdrUnregisterDllNotification(ptr)

@ stdcall NtGetCurrentProcessorNumberEx(ptr)

@ stdcall RtlGetProductInfo(long long long long ptr)
@ stdcall RtlInitializeConditionVariable(ptr) ntdll.RtlInitializeConditionVariable
@ stdcall RtlWakeConditionVariable(ptr) ntdll.RtlWakeConditionVariable
@ stdcall RtlWakeAllConditionVariable(ptr) ntdll.RtlWakeAllConditionVariable
@ stdcall RtlSleepConditionVariableCS(ptr ptr ptr) ntdll.RtlSleepConditionVariableCS
@ stdcall RtlSleepConditionVariableSRW(ptr ptr ptr long) ntdll.RtlSleepConditionVariableSRW
@ stdcall RtlInitializeSRWLock(ptr) ntdll.RtlInitializeSRWLock
@ stdcall RtlAcquireSRWLockShared(ptr) ntdll.RtlAcquireSRWLockShared
@ stdcall RtlReleaseSRWLockShared(ptr) ntdll.RtlReleaseSRWLockShared
@ stdcall RtlAcquireSRWLockExclusive(ptr) ntdll.RtlAcquireSRWLockExclusive
@ stdcall RtlReleaseSRWLockExclusive(ptr) ntdll.RtlReleaseSRWLockExclusive
@ stdcall RtlTryAcquireSRWLockExclusive(ptr) ntdll.RtlTryAcquireSRWLockExclusive
@ stdcall RtlWaitOnAddress(ptr ptr long ptr) ntdll.RtlWaitOnAddress
@ stdcall RtlWakeAddressAll(ptr) ntdll.RtlWakeAddressAll
@ stdcall RtlWakeAddressSingle(ptr) ntdll.RtlWakeAddressSingle
@ stdcall RtlRunOnceInitialize(ptr) ntdll.RtlRunOnceInitialize
@ stdcall RtlRunOnceBeginInitialize(ptr long ptr) ntdll.RtlRunOnceBeginInitialize
@ stdcall RtlRunOnceComplete(ptr long ptr) ntdll.RtlRunOnceComplete
@ stdcall RtlRunOnceExecuteOnce(ptr ptr ptr ptr) ntdll.RtlRunOnceExecuteOnce
@ stdcall RtlWow64GetProcessMachines(ptr ptr ptr)
@ stdcall RtlInitializeNtUserPfn(wstr long ptr long wstr ptr)
@ stdcall RtlRetrieveNtUserPfn(ptr ptr ptr)

@ stdcall RtlConnectToSm(ptr ptr long ptr) SmConnectToSm
@ stdcall RtlSendMsgToSm(ptr ptr) SmSendMsgToSm
@ stdcall RtlLcidToLocaleName(long ptr long long)
@ stdcall RtlLocaleNameToLcid(wstr ptr long)
@ stdcall RtlCompareUnicodeStrings(wstr long wstr long long)
@ stdcall RtlGetCurrentProcessorNumberEx(ptr)
@ stdcall -arch=i386 RtlInterlockedPushListSListEx(ptr ptr ptr long)
@ stdcall -arch=!i386 RtlInterlockedPushListSListEx(ptr ptr ptr long) ntdll.RtlInterlockedPushListSList
@ stdcall RtlIsProcessorFeaturePresent(long)

@ stdcall RtlUnicodeToUTF8N(ptr long ptr wstr long)
@ stdcall RtlUTF8ToUnicodeN(ptr long ptr str long)

@ stdcall RtlIsNameInExpression(ptr ptr long ptr)

@ stdcall TpAllocCleanupGroup(ptr)
@ stdcall TpAllocAlpcCompletion(ptr ptr ptr ptr ptr)
@ stdcall TpAlpcRegisterCompletionList(ptr)
@ stdcall TpAlpcUnregisterCompletionList(ptr)
@ stdcall TpAllocIoCompletion(ptr ptr ptr ptr ptr)
@ stdcall TpAllocPool(ptr ptr)
@ stdcall TpAllocTimer(ptr ptr ptr ptr)
@ stdcall TpAllocWait(ptr ptr ptr ptr)
@ stdcall TpAllocWork(ptr ptr ptr ptr)
@ stdcall TpCallbackLeaveCriticalSectionOnCompletion(ptr ptr)
@ stdcall TpCallbackMayRunLong(ptr)
@ stdcall TpCallbackReleaseMutexOnCompletion(ptr ptr)
@ stdcall TpCallbackReleaseSemaphoreOnCompletion(ptr ptr long)
@ stdcall TpCallbackSetEventOnCompletion(ptr ptr)
@ stdcall TpCallbackUnloadDllOnCompletion(ptr ptr)
@ stdcall TpCancelAsyncIoOperation(ptr)
@ stdcall TpDisassociateCallback(ptr)
@ stdcall TpIsTimerSet(ptr)
@ stdcall TpPostWork(ptr)
@ stdcall TpQueryPoolStackInformation(ptr ptr)
@ stdcall TpReleaseCleanupGroup(ptr)
@ stdcall TpReleaseCleanupGroupMembers(ptr long ptr)
@ stdcall TpReleaseAlpcCompletion(ptr)
@ stdcall TpReleaseIoCompletion(ptr)
@ stdcall TpReleasePool(ptr)
@ stdcall TpReleaseTimer(ptr)
@ stdcall TpReleaseWait(ptr)
@ stdcall TpReleaseWork(ptr)
@ stdcall TpSetPoolMaxThreads(ptr long)
@ stdcall TpSetPoolMinThreads(ptr long)
@ stdcall TpSetPoolStackInformation(ptr ptr)
@ stdcall TpSetTimer(ptr ptr long long)
@ stdcall TpSetWait(ptr long ptr)
@ stdcall TpSimpleTryPost(ptr ptr ptr)
@ stdcall TpStartAsyncIoOperation(ptr)
@ stdcall TpWaitForAlpcCompletion(ptr)
@ stdcall TpWaitForAlpcCompletionEx(ptr long)
@ stdcall TpWaitForIoCompletion(ptr long)
@ stdcall TpWaitForTimer(ptr long)
@ stdcall TpWaitForWait(ptr long)
@ stdcall TpWaitForWork(ptr long)

@ stdcall RtlTryAcquireSRWLockShared(ptr) ntdll.RtlTryAcquireSRWLockShared
