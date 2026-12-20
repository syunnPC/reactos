/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native process job and token isolation
 */

#include "test.h"
#include <ndk/setypes.h>

static UNICODE_STRING SandboxCommand = RTL_CONSTANT_STRING(L"restricted child");

static NTSTATUS
CreateMember(PUNICODE_STRING Image, HANDLE Parent, PHANDLE Jobs, ULONG Count,
             HANDLE Token, ULONG Flags, PHANDLE Process)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[4];
    } List;
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    ULONG Index = 0;
    PRTL_USER_PROCESS_PARAMETERS Params = NULL;
    HANDLE Thread;
    NTSTATUS Status;

    Info.InitState.IFEOSkipDebugger = TRUE;
    SetAttribute(&List.Attributes[Index++], PS_ATTRIBUTE_IMAGE_NAME, Image->Length, Image->Buffer);
    if (Parent)
        SetAttribute(&List.Attributes[Index++], PS_ATTRIBUTE_PARENT_PROCESS, sizeof(Parent), Parent);
    if (Count)
        SetAttribute(&List.Attributes[Index++], PS_ATTRIBUTE_JOB_LIST, Count * sizeof(HANDLE), Jobs);
    if (Token)
    {
        SetAttribute(&List.Attributes[Index++], PS_ATTRIBUTE_TOKEN, sizeof(Token), Token);
        Check(NT_SUCCESS(RtlCreateProcessParameters(&Params, Image, NULL, NULL, &SandboxCommand,
                                                   NULL, NULL, NULL, NULL, NULL)));
    }
    List.TotalLength = FIELD_OFFSET(PS_ATTRIBUTE_LIST, Attributes[Index]);
    Status = NtCreateUserProcess(Process, &Thread, PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA |
                                 PROCESS_CREATE_PROCESS | PROCESS_TERMINATE | SYNCHRONIZE,
                                 THREAD_QUERY_INFORMATION, NULL, NULL, Flags,
                                 Token ? 0 : THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
                                 Params, &Info, (PPS_ATTRIBUTE_LIST)&List);
    if (Params)
        RtlDestroyProcessParameters(Params);
    if (NT_SUCCESS(Status))
    {
        NtClose(Info.SuccessState.FileHandle);
        NtClose(Info.SuccessState.SectionHandle);
        NtClose(Thread);
    }
    return Status;
}

static VOID
WaitAndClose(HANDLE Handle)
{
    LARGE_INTEGER Timeout;
    Timeout.QuadPart = -300000000;
    Check(NtWaitForSingleObject(Handle, FALSE, &Timeout) == STATUS_SUCCESS);
    NtClose(Handle);
}

static VOID
CheckCounts(HANDLE Job, ULONG Total, ULONG Active)
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Accounting;
    ULONG_PTR Buffer[8];
    PJOBOBJECT_BASIC_PROCESS_ID_LIST Ids = (PVOID)Buffer;

    Check(NT_SUCCESS(NtQueryInformationJobObject(Job, JobObjectBasicAccountingInformation,
                                                 &Accounting, sizeof(Accounting), NULL)));
    Check(Accounting.TotalProcesses == Total && Accounting.ActiveProcesses == Active);
    Check(NT_SUCCESS(NtQueryInformationJobObject(Job, JobObjectBasicProcessIdList, Ids, sizeof(Buffer), NULL)));
    Check(Ids->NumberOfAssignedProcesses == Active && Ids->NumberOfProcessIdsInList == Active);
}

static VOID
SetLimits(HANDLE Job, ULONG Flags, ULONG Active)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits = {0};
    Limits.BasicLimitInformation.LimitFlags = Flags;
    Limits.BasicLimitInformation.ActiveProcessLimit = Active;
    Check(NT_SUCCESS(NtSetInformationJobObject(Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits))));
}

typedef struct
{
    PUNICODE_STRING Image;
    HANDLE Jobs[3];
    HANDLE Start;
} JOB_WORK;

static NTSTATUS NTAPI
JobWorker(PVOID Context)
{
    JOB_WORK *Work = Context;
    HANDLE Process;
    ULONG Index;

    Check(NtWaitForSingleObject(Work->Start, FALSE, NULL) == STATUS_SUCCESS);
    for (Index = 0; Index < 4; Index++)
    {
        Check(NT_SUCCESS(CreateMember(Work->Image, NULL, Work->Jobs, 3, NULL, 0, &Process)));
        Check(NtIsProcessInJob(Process, Work->Jobs[0]) == STATUS_PROCESS_IN_JOB);
        Check(NT_SUCCESS(NtTerminateProcess(Process, 0)));
        WaitAndClose(Process);
    }
    return STATUS_SUCCESS;
}

static VOID
CheckNestedJobs(PUNICODE_STRING Image)
{
    OBJECT_ATTRIBUTES Attributes;
    JOB_WORK Work = {Image};
    HANDLE Other, Parent, Child, Extra, Duplicate, Workers[2], Invalid[3];
    JOBOBJECT_BASIC_PROCESS_ID_LIST ShortList;
    ULONG Index;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    for (Index = 0; Index < 3; Index++)
        Check(NT_SUCCESS(NtCreateJobObject(&Work.Jobs[Index], JOB_OBJECT_ALL_ACCESS, &Attributes)));
    Check(NT_SUCCESS(NtCreateJobObject(&Other, JOB_OBJECT_ALL_ACCESS, &Attributes)));
    Invalid[0] = Work.Jobs[0];
    Invalid[1] = Work.Jobs[1];
    Invalid[2] = NULL;
    Check(CreateMember(Image, NULL, Invalid, 3, NULL, 0, &Extra) == STATUS_INVALID_HANDLE);
    CheckCounts(Work.Jobs[0], 0, 0);
    CheckCounts(Work.Jobs[1], 0, 0);
    Invalid[2] = Work.Jobs[0];
    Check(CreateMember(Image, NULL, Invalid, 3, NULL, 0, &Extra) == STATUS_ACCESS_DENIED);
    CheckCounts(Work.Jobs[0], 0, 0);
    CheckCounts(Work.Jobs[1], 0, 0);
    Check(CreateMember(Image, NULL, Work.Jobs, 3, UlongToHandle(0xdead), 0, &Extra) == STATUS_INVALID_HANDLE);
    for (Index = 0; Index < 3; Index++)
        CheckCounts(Work.Jobs[Index], 0, 0);
    Check(NT_SUCCESS(CreateMember(Image, NULL, Work.Jobs, 2, NULL, 0, &Parent)));
    Check(NT_SUCCESS(NtAssignProcessToJobObject(Work.Jobs[2], Parent)));
    Check(NtAssignProcessToJobObject(Work.Jobs[0], Parent) == STATUS_ACCESS_DENIED);
    Check(NtIsProcessInJob(Parent, NULL) == STATUS_PROCESS_IN_JOB);
    Check(NtIsProcessInJob(Parent, Other) == STATUS_PROCESS_NOT_IN_JOB);
    SetLimits(Work.Jobs[0], JOB_OBJECT_LIMIT_ACTIVE_PROCESS, 2);
    Check(NT_SUCCESS(CreateMember(Image, Parent, NULL, 0, NULL, 0, &Child)));
    for (Index = 0; Index < 3; Index++)
    {
        Check(NtIsProcessInJob(Child, Work.Jobs[Index]) == STATUS_PROCESS_IN_JOB);
        CheckCounts(Work.Jobs[Index], 2, 2);
    }
    Check(NtQueryInformationJobObject(Work.Jobs[0], JobObjectBasicProcessIdList, &ShortList,
                                      sizeof(ShortList), NULL) == STATUS_BUFFER_OVERFLOW);
    Check(ShortList.NumberOfAssignedProcesses == 2 && ShortList.NumberOfProcessIdsInList == 1);
    Check(CreateMember(Image, NULL, Work.Jobs, 3, NULL, 0, &Extra) == STATUS_QUOTA_EXCEEDED);
    CheckCounts(Work.Jobs[0], 2, 2);
    Check(NT_SUCCESS(NtTerminateProcess(Child, 0)));
    WaitAndClose(Child);
    SetLimits(Work.Jobs[1], JOB_OBJECT_LIMIT_ACTIVE_PROCESS, 1);
    Check(CreateMember(Image, NULL, Work.Jobs, 3, NULL, 0, &Extra) == STATUS_QUOTA_EXCEEDED);
    for (Index = 0; Index < 3; Index++)
        CheckCounts(Work.Jobs[Index], 2, 1);
    SetLimits(Work.Jobs[2], JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK, 0);
    SetLimits(Work.Jobs[1], JOB_OBJECT_LIMIT_BREAKAWAY_OK, 0);
    Check(NT_SUCCESS(CreateMember(Image, Parent, NULL, 0, NULL, 0, &Child)));
    Check(NtIsProcessInJob(Child, Work.Jobs[2]) == STATUS_PROCESS_NOT_IN_JOB);
    Check(NtIsProcessInJob(Child, Work.Jobs[1]) == STATUS_PROCESS_IN_JOB);
    Check(NT_SUCCESS(NtTerminateProcess(Child, 0)));
    WaitAndClose(Child);
    Check(NT_SUCCESS(CreateMember(Image, Parent, NULL, 0, NULL, PROCESS_CREATE_FLAGS_BREAKAWAY, &Child)));
    Check(NtIsProcessInJob(Child, Work.Jobs[1]) == STATUS_PROCESS_NOT_IN_JOB);
    Check(NtIsProcessInJob(Child, Work.Jobs[0]) == STATUS_PROCESS_IN_JOB);
    Check(NT_SUCCESS(NtTerminateJobObject(Work.Jobs[0], 72)));
    WaitAndClose(Child);
    WaitAndClose(Parent);
    CheckCounts(Work.Jobs[0], 4, 0);
    SetLimits(Work.Jobs[0], JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, 0);
    Check(NT_SUCCESS(NtCreateEvent(&Work.Start, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE)));
    for (Index = 0; Index < 2; Index++)
        Check(NT_SUCCESS(NtCreateThreadEx(&Workers[Index], THREAD_ALL_ACCESS, NULL, NtCurrentProcess(),
                                         JobWorker, &Work, 0, 0, 0, 0, NULL)));
    Check(NT_SUCCESS(NtSetEvent(Work.Start, NULL)));
    for (Index = 0; Index < 2; Index++)
        WaitAndClose(Workers[Index]);
    NtClose(Work.Start);
    CheckCounts(Work.Jobs[0], 12, 0);
    CheckCounts(Work.Jobs[2], 10, 0);
    Check(NT_SUCCESS(CreateMember(Image, NULL, Work.Jobs, 3, NULL, 0, &Child)));
    Check(NT_SUCCESS(NtDuplicateObject(NtCurrentProcess(), Work.Jobs[0], NtCurrentProcess(),
                                       &Duplicate, 0, 0, DUPLICATE_SAME_ACCESS)));
    NtClose(Work.Jobs[0]);
    Check(NtIsProcessInJob(Child, Duplicate) == STATUS_PROCESS_IN_JOB);
    CheckCounts(Duplicate, 13, 1);
    NtClose(Duplicate);
    WaitAndClose(Child);
    CheckCounts(Work.Jobs[2], 11, 0);
    NtClose(Work.Jobs[1]);
    NtClose(Work.Jobs[2]);
    NtClose(Other);
    DbgPrint("ntuserprocess: nested jobs passed\n");
}

static ULONG
Integrity(HANDLE Token)
{
    struct
    {
        TOKEN_MANDATORY_LABEL Label;
        SID Sid;
    } Info;
    ULONG Length;
    SID_IDENTIFIER_AUTHORITY Authority = {SECURITY_MANDATORY_LABEL_AUTHORITY};

    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenIntegrityLevel, &Info, sizeof(Info), &Length)));
    Check(Info.Label.Label.Sid == &Info.Sid && (Info.Label.Label.Attributes & SE_GROUP_INTEGRITY));
    Check(RtlValidSid(&Info.Sid) && Info.Sid.SubAuthorityCount == 1);
    Check(RtlEqualMemory(&Info.Sid.IdentifierAuthority, &Authority, sizeof(Authority)));
    return Info.Sid.SubAuthority[0];
}

BOOLEAN
RunIsolationChild(PUNICODE_STRING Command)
{
    HANDLE Token;
    ULONG_PTR Buffer[16];
    PTOKEN_GROUPS Groups = (PVOID)Buffer;
    ULONG Length;
    SID World = {SID_REVISION, 1, {SECURITY_WORLD_SID_AUTHORITY}, {SECURITY_WORLD_RID}};

    if (!RtlEqualUnicodeString(Command, &SandboxCommand, FALSE))
        return FALSE;
    Check(NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token)));
    Check(Integrity(Token) == SECURITY_MANDATORY_LOW_RID);
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenRestrictedSids, Groups, sizeof(Buffer), &Length)));
    Check(Groups->GroupCount == 1 && RtlEqualSid(Groups->Groups[0].Sid, &World));
    NtClose(Token);
    return TRUE;
}

static VOID
CheckRestrictedAccess(HANDLE Token)
{
    GENERIC_MAPPING Mapping = {EVENT_QUERY_STATE, EVENT_MODIFY_STATE, SYNCHRONIZE, EVENT_ALL_ACCESS};
    ULONG AclBuffer[32], Size;
    PACL Dacl = (PACL)AclBuffer;
    SECURITY_DESCRIPTOR Descriptor;
    PRIVILEGE_SET Privileges;
    ACCESS_MASK Granted;
    NTSTATUS Access;
    SID Users = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_AUTHENTICATED_USER_RID}};
    SID World = {SID_REVISION, 1, {SECURITY_WORLD_SID_AUTHORITY}, {SECURITY_WORLD_RID}};

    /* Only the normal SID list grants this access. The restricting list
     * contains Everyone, so it must be consulted only for writes. */
    Check(NT_SUCCESS(RtlCreateSecurityDescriptor(&Descriptor, SECURITY_DESCRIPTOR_REVISION)));
    Check(NT_SUCCESS(RtlSetOwnerSecurityDescriptor(&Descriptor, &Users, FALSE)));
    Check(NT_SUCCESS(RtlSetGroupSecurityDescriptor(&Descriptor, &Users, FALSE)));
    Check(NT_SUCCESS(RtlCreateAcl(Dacl, sizeof(AclBuffer), ACL_REVISION)));
    Check(NT_SUCCESS(RtlAddAccessAllowedAce(Dacl, ACL_REVISION, EVENT_ALL_ACCESS, &Users)));
    Check(NT_SUCCESS(RtlSetDaclSecurityDescriptor(&Descriptor, TRUE, Dacl, FALSE)));
    Size = sizeof(Privileges);
    Check(NT_SUCCESS(NtAccessCheck(&Descriptor, Token, MAXIMUM_ALLOWED, &Mapping,
                                   &Privileges, &Size, &Granted, &Access)));
    Check(NT_SUCCESS(Access) && (Granted & EVENT_QUERY_STATE) && !(Granted & EVENT_MODIFY_STATE));
    Check(NT_SUCCESS(NtAccessCheck(&Descriptor, Token, EVENT_MODIFY_STATE, &Mapping,
                                   &Privileges, &Size, &Granted, &Access)));
    Check(Access == STATUS_ACCESS_DENIED && !Granted);
    Check(NT_SUCCESS(RtlAddAccessAllowedAce(Dacl, ACL_REVISION, EVENT_MODIFY_STATE, &World)));
    Check(NT_SUCCESS(NtAccessCheck(&Descriptor, Token, EVENT_MODIFY_STATE, &Mapping,
                                   &Privileges, &Size, &Granted, &Access)));
    Check(NT_SUCCESS(Access) && Granted == EVENT_MODIFY_STATE);
}

static VOID
CheckLabel(HANDLE Token, PTOKEN_MANDATORY_LABEL Label)
{
    struct
    {
        ACL Acl;
        ACE_HEADER Header;
        ACCESS_MASK Mask;
        SID Sid;
    } Sacl = {{ACL_REVISION, 0, sizeof(Sacl), 1},
              {SYSTEM_MANDATORY_LABEL_ACE_TYPE, 0, sizeof(Sacl) - sizeof(ACL)},
              SYSTEM_MANDATORY_LABEL_NO_WRITE_UP,
              {SID_REVISION, 1, {SECURITY_MANDATORY_LABEL_AUTHORITY}, {SECURITY_MANDATORY_MEDIUM_RID}}};
    SECURITY_DESCRIPTOR Descriptor;
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityImpersonation, SECURITY_STATIC_TRACKING, FALSE};
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"Isolation");
    HANDLE Directory, Event, Opened, Impersonation, Revert = NULL;
    TOKEN_MANDATORY_POLICY Policy = {0};
    TOKEN_LINKED_TOKEN Link = {Token};
    BOOLEAN WasEnabled, Ignored;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreateDirectoryObject(&Directory, DIRECTORY_ALL_ACCESS, &Attributes)));
    Check(NT_SUCCESS(RtlCreateSecurityDescriptor(&Descriptor, SECURITY_DESCRIPTOR_REVISION)));
    Check(NT_SUCCESS(RtlSetDaclSecurityDescriptor(&Descriptor, TRUE, NULL, FALSE)));
    Check(NT_SUCCESS(RtlSetSaclSecurityDescriptor(&Descriptor, TRUE, &Sacl.Acl, FALSE)));
    InitializeObjectAttributes(&Attributes, &Name, 0, Directory, &Descriptor);
    Check(NT_SUCCESS(RtlAdjustPrivilege(SE_SECURITY_PRIVILEGE, TRUE, FALSE, &WasEnabled)));
    Check(NT_SUCCESS(NtCreateEvent(&Event, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE)));
    Check(NT_SUCCESS(RtlAdjustPrivilege(SE_SECURITY_PRIVILEGE, WasEnabled, FALSE, &Ignored)));
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Attributes.SecurityQualityOfService = &Qos;
    Check(NT_SUCCESS(NtDuplicateToken(Token, TOKEN_IMPERSONATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &Attributes,
                                      FALSE, TokenImpersonation, &Impersonation)));
    Check(Integrity(Impersonation) == SECURITY_MANDATORY_LOW_RID);
    CheckRestrictedAccess(Impersonation);
    Check(NT_SUCCESS(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken,
                                           &Impersonation, sizeof(Impersonation))));
    Check(NtSetInformationToken(Token, TokenLinkedToken, &Link, sizeof(Link)) == STATUS_PRIVILEGE_NOT_HELD);
    *RtlSubAuthoritySid(Label->Label.Sid, 0) = SECURITY_MANDATORY_HIGH_RID;
    Check(NtSetInformationToken(Token, TokenIntegrityLevel, Label, sizeof(*Label)) == STATUS_PRIVILEGE_NOT_HELD);
    Check(NtSetInformationToken(Token, TokenMandatoryPolicy, &Policy, sizeof(Policy)) == STATUS_PRIVILEGE_NOT_HELD);
    InitializeObjectAttributes(&Attributes, &Name, 0, Directory, NULL);
    Check(NtOpenEvent(&Opened, EVENT_MODIFY_STATE, &Attributes) == STATUS_ACCESS_DENIED);
    Check(NtOpenEvent(&Opened, WRITE_DAC, &Attributes) == STATUS_ACCESS_DENIED);
    Check(NT_SUCCESS(NtOpenEvent(&Opened, EVENT_QUERY_STATE, &Attributes)));
    NtClose(Opened);
    Check(NT_SUCCESS(NtOpenEvent(&Opened, MAXIMUM_ALLOWED, &Attributes)));
    Check(NtSetEvent(Opened, NULL) == STATUS_ACCESS_DENIED);
    NtClose(Opened);
    *RtlSubAuthoritySid(Label->Label.Sid, 0) = SECURITY_MANDATORY_UNTRUSTED_RID;
    Check(NT_SUCCESS(NtSetInformationToken(Impersonation, TokenIntegrityLevel, Label, sizeof(*Label))));
    Check(Integrity(Impersonation) == SECURITY_MANDATORY_UNTRUSTED_RID);
    Check(NT_SUCCESS(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &Revert, sizeof(Revert))));
    NtClose(Impersonation);
    NtClose(Event);
    NtClose(Directory);
}

static VOID
CheckSplitTokens(HANDLE Source)
{
    HANDLE Full, Limited;
    TOKEN_LINKED_TOKEN Link, Reverse;
    TOKEN_ELEVATION_TYPE Type;
    TOKEN_ELEVATION Elevation;
    SECURITY_IMPERSONATION_LEVEL Level;
    TOKEN_TYPE TokenKind;
    BOOLEAN WasEnabled, Ignored;
    ULONG Length;

    Check(NT_SUCCESS(NtDuplicateToken(Source, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT,
                                      NULL, FALSE, TokenPrimary, &Full)));
    Check(NT_SUCCESS(NtFilterToken(Full, LUA_TOKEN, NULL, NULL, NULL, &Limited)));
    Check(NT_SUCCESS(NtQueryInformationToken(Limited, TokenLinkedToken, &Link, sizeof(Link), &Length)));
    Check(!Link.LinkedToken && Length == sizeof(Link));
    Check(NT_SUCCESS(RtlAdjustPrivilege(SE_TCB_PRIVILEGE, TRUE, FALSE, &WasEnabled)));
    Link.LinkedToken = Full;
    Check(NT_SUCCESS(NtSetInformationToken(Limited, TokenLinkedToken, &Link, sizeof(Link))));
    Check(NtSetInformationToken(Limited, TokenLinkedToken, &Link, sizeof(Link)) == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(RtlAdjustPrivilege(SE_TCB_PRIVILEGE, WasEnabled, FALSE, &Ignored)));
    Check(NT_SUCCESS(NtQueryInformationToken(Full, TokenElevationType, &Type, sizeof(Type), &Length)));
    Check(Type == TokenElevationTypeFull);
    Check(NT_SUCCESS(NtQueryInformationToken(Limited, TokenElevationType, &Type, sizeof(Type), &Length)));
    Check(Type == TokenElevationTypeLimited);
    NtClose(Full);
    Check(NT_SUCCESS(NtQueryInformationToken(Limited, TokenLinkedToken, &Link, sizeof(Link), &Length)));
    NtClose(Limited);
    Check(NT_SUCCESS(NtQueryInformationToken(Link.LinkedToken, TokenType, &TokenKind, sizeof(TokenKind), &Length)));
    Check(TokenKind == TokenImpersonation);
    Check(NT_SUCCESS(NtQueryInformationToken(Link.LinkedToken, TokenImpersonationLevel, &Level, sizeof(Level), &Length)));
    Check(Level == SecurityIdentification);
    Check(NT_SUCCESS(NtQueryInformationToken(Link.LinkedToken, TokenElevation, &Elevation, sizeof(Elevation), &Length)));
    Check(Elevation.TokenIsElevated);
    Check(NT_SUCCESS(NtQueryInformationToken(Link.LinkedToken, TokenLinkedToken, &Reverse, sizeof(Reverse), &Length)));
    NtClose(Link.LinkedToken);
    Check(NT_SUCCESS(NtQueryInformationToken(Reverse.LinkedToken, TokenElevationType, &Type, sizeof(Type), &Length)));
    Check(Type == TokenElevationTypeLimited && Integrity(Reverse.LinkedToken) == SECURITY_MANDATORY_MEDIUM_RID);
    NtClose(Reverse.LinkedToken);
}

static VOID
CheckFilteredToken(PUNICODE_STRING Image)
{
    HANDLE Source, Token, Child;
    LARGE_INTEGER Timeout;
    PROCESS_BASIC_INFORMATION Basic;
    SID Low = {SID_REVISION, 1, {SECURITY_MANDATORY_LABEL_AUTHORITY}, {SECURITY_MANDATORY_LOW_RID}};
    SID World = {SID_REVISION, 1, {SECURITY_WORLD_SID_AUTHORITY}, {SECURITY_WORLD_RID}};
    SID Local = {SID_REVISION, 1, {SECURITY_LOCAL_SID_AUTHORITY}, {SECURITY_LOCAL_RID}};
    TOKEN_GROUPS Restrict = {1, {{&World, 0}}}, Disable = {1, {{&Local, 0}}};
    TOKEN_MANDATORY_LABEL Label = {{&Low, SE_GROUP_INTEGRITY}};
    TOKEN_MANDATORY_POLICY Policy;
    TOKEN_ELEVATION Elevation;
    TOKEN_ELEVATION_TYPE Type;
    TOKEN_PRIVILEGES Privileges;
    ULONG Length, Index;
    ULONG_PTR Buffer[128];
    PTOKEN_GROUPS Groups = (PVOID)Buffer;

    Check(NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE |
                                        TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_GROUPS, &Source)));
    Check(NtQueryInformationToken(Source, TokenIntegrityLevel, NULL, 0, &Length) == STATUS_BUFFER_TOO_SMALL);
    Check(Length == sizeof(TOKEN_MANDATORY_LABEL) + sizeof(SID));
    Check(Integrity(Source) >= SECURITY_MANDATORY_MEDIUM_RID);
    CheckSplitTokens(Source);
    Check(NT_SUCCESS(NtFilterToken(Source, DISABLE_MAX_PRIVILEGE | LUA_TOKEN | WRITE_RESTRICTED,
                                  &Disable, NULL, &Restrict, &Token)));
    Check(Integrity(Token) == SECURITY_MANDATORY_MEDIUM_RID);
    Check(NT_SUCCESS(NtSetInformationToken(Token, TokenIntegrityLevel, &Label, sizeof(Label))));
    Check(Integrity(Token) == SECURITY_MANDATORY_LOW_RID);
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenMandatoryPolicy, &Policy, sizeof(Policy), &Length)));
    Check(Policy.Policy & TOKEN_MANDATORY_POLICY_NO_WRITE_UP);
    Policy.Policy |= TOKEN_MANDATORY_POLICY_NEW_PROCESS_MIN;
    Check(NT_SUCCESS(NtSetInformationToken(Token, TokenMandatoryPolicy, &Policy, sizeof(Policy))));
    Policy.Policy = MAXULONG;
    Check(NtSetInformationToken(Token, TokenMandatoryPolicy, &Policy, sizeof(Policy)) == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenElevation, &Elevation, sizeof(Elevation), &Length)));
    Check(!Elevation.TokenIsElevated);
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenElevationType, &Type, sizeof(Type), &Length)));
    Check(Type == TokenElevationTypeDefault);
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenPrivileges, &Privileges, sizeof(Privileges), &Length)));
    Check(!Privileges.PrivilegeCount || (Privileges.PrivilegeCount == 1 &&
                                        Privileges.Privileges[0].Luid.LowPart == SE_CHANGE_NOTIFY_PRIVILEGE));
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenGroups, Groups, sizeof(Buffer), &Length)));
    for (Index = 0; Index < Groups->GroupCount; Index++)
        if (RtlEqualSid(Groups->Groups[Index].Sid, &Local))
            Check(Groups->Groups[Index].Attributes & SE_GROUP_USE_FOR_DENY_ONLY);
    Disable.Groups[0].Attributes = SE_GROUP_ENABLED;
    Check(NtAdjustGroupsToken(Token, FALSE, &Disable, 0, NULL, NULL) == STATUS_CANT_ENABLE_DENY_ONLY);
    Check(NT_SUCCESS(NtAdjustGroupsToken(Token, TRUE, NULL, 0, NULL, NULL)));
    CheckLabel(Token, &Label);
    Check(NT_SUCCESS(CreateMember(Image, NULL, NULL, 0, Token, 0, &Child)));
    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Child, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(Basic.ExitStatus == STATUS_SUCCESS);
    NtClose(Child);
    NtClose(Token);
    NtClose(Source);
    DbgPrint("ntuserprocess: token isolation passed\n");
}

VOID
CheckIsolation(PUNICODE_STRING Image)
{
    CheckNestedJobs(Image);
    CheckFilteredToken(Image);
}
