/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Local accounts and primary logon tokens
 */
#include "accounts.h"
#include "../../../base/services/appinfo/split.h"
#include <bcrypt.h>
#include <sddl.h>
#include <ndk/exfuncs.h>
#include <reactos/srmp.h>

typedef struct
{
    ACCOUNT Account;
    BYTE Salt[16], Verifier[32];
} RECORD;

static HKEY Accounts, Uid, Gid;
static DWORD Machine[3];
static HANDLE Monitor;
static BCRYPT_ALG_HANDLE Sha256;
static SID SystemSid = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_LOCAL_SYSTEM_RID}};

BOOL
SecurityFor(SECURITY *Security, PSID Sid, DWORD Rights, DWORD Inherit)
{
    PACL Acl = (PACL)Security->Acl;
    Security->Attributes.nLength = sizeof(SECURITY_ATTRIBUTES);
    Security->Attributes.bInheritHandle = FALSE;
    Security->Attributes.lpSecurityDescriptor = &Security->Descriptor;
    return InitializeSecurityDescriptor(&Security->Descriptor, SECURITY_DESCRIPTOR_REVISION) &&
           InitializeAcl(Acl, sizeof(Security->Acl), ACL_REVISION) &&
           AddAccessAllowedAceEx(Acl, ACL_REVISION, Inherit, GENERIC_ALL, &SystemSid) &&
           (!Sid || AddAccessAllowedAceEx(Acl, ACL_REVISION, Inherit, Rights, Sid)) &&
           SetSecurityDescriptorDacl(&Security->Descriptor, TRUE, Acl, FALSE) &&
           SetSecurityDescriptorControl(&Security->Descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
}

/* MinWin has no LSASS. Complete the two-way SRM handshake before registering LUIDs. */
static BOOL
ConnectMonitor(VOID)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityIdentification, SECURITY_DYNAMIC_TRACKING, TRUE};
    HANDLE Event, Listener, Client;
    LSAP_RM_API_MESSAGE Message = {0};
    REMOTE_PORT_VIEW View = {sizeof(View)};
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, L"\\SeLsaCommandPort");
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    if (!NT_SUCCESS(NtCreatePort(&Listener, &Attributes, 0, PORT_MAXIMUM_MESSAGE_LENGTH, 8192)))
        return FALSE;
    RtlInitUnicodeString(&Name, L"\\SeLsaInitEvent");
    if (!NT_SUCCESS(NtOpenEvent(&Event, EVENT_MODIFY_STATE, &Attributes)))
        return FALSE;
    Status = NtSetEvent(Event, NULL);
    NtClose(Event);
    if (!NT_SUCCESS(Status))
        return FALSE;
    RtlInitUnicodeString(&Name, L"\\SeRmCommandPort");
    return NT_SUCCESS(NtConnectPort(&Monitor, &Name, &Qos, NULL, NULL, NULL, NULL, NULL)) &&
           NT_SUCCESS(NtListenPort(Listener, &Message.Header)) &&
           NT_SUCCESS(NtAcceptConnectPort(&Client, NULL, &Message.Header, TRUE, NULL, &View)) &&
           NT_SUCCESS(NtCompleteConnectPort(Client));
}

HANDLE
GetMonitorPort(VOID)
{
    return Monitor;
}

static NTSTATUS
LogonRequest(RM_API_NUMBER Operation, PLUID Logon)
{
    SEP_RM_API_MESSAGE Request = {0}, Reply = {0};
    NTSTATUS Status;
    Request.Header.u1.s1.TotalLength = FIELD_OFFSET(SEP_RM_API_MESSAGE, u.LogonLuid) + sizeof(LUID);
    Request.Header.u1.s1.DataLength = Request.Header.u1.s1.TotalLength - sizeof(PORT_MESSAGE);
    Request.ApiNumber = Operation;
    Request.u.LogonLuid = *Logon;
    Status = NtRequestWaitReplyPort(Monitor, &Request.Header, &Reply.Header);
    if (NT_SUCCESS(Status))
        Status = Reply.u.ResultStatus;
    return Status;
}

NTSTATUS
DeleteLogon(PLUID Logon)
{
    NTSTATUS Status = LogonRequest(RmDeleteLogonSession, Logon);
    if (Status != STATUS_BAD_LOGON_SESSION_STATE)
        ReleaseProfile(Logon);
    return Status;
}

static VOID
SidString(DWORD Rid, PWSTR Buffer)
{
    _swprintf(Buffer, L"S-1-5-21-%lu-%lu-%lu-%lu", Machine[0], Machine[1], Machine[2], Rid);
}

static BOOL
Derive(PCWSTR Password, BYTE *Salt, BYTE *Hash)
{
    return NT_SUCCESS(BCryptDeriveKeyPBKDF2(Sha256, (PUCHAR)Password, wcslen(Password) * sizeof(WCHAR),
                                            Salt, 16, 600000, Hash, 32, 0));
}

static DWORD
ReadRecord(PCWSTR Name, RECORD *Record)
{
    DWORD Type, Size = sizeof(*Record);
    DWORD Error = RegQueryValueExW(Accounts, Name, NULL, &Type, (PBYTE)Record, &Size);
    if (Error)
        return Error;
    if (Type != REG_BINARY || Size != sizeof(*Record) || (DWORD)Record->Account.Role > MwGuest ||
        Record->Account.Name[32] || _wcsicmp(Name, Record->Account.Name))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

DWORD
Authenticate(PCWSTR Name, PCWSTR Password, ACCOUNT *Account)
{
    RECORD Record;
    BYTE Hash[32];
    volatile BYTE Difference = 0;
    DWORD i;

    if (ReadRecord(Name, &Record) || !Derive(Password, Record.Salt, Hash))
        return ERROR_LOGON_FAILURE;
    for (i = 0; i < sizeof(Hash); ++i)
        Difference |= Hash[i] ^ Record.Verifier[i];
    SecureZeroMemory(Hash, sizeof(Hash));
    if (Difference)
        return ERROR_LOGON_FAILURE;
    *Account = Record.Account;
    return ERROR_SUCCESS;
}

DWORD
ListAccounts(RESPONSE *Reply)
{
    DWORD i, Size, Error;
    WCHAR Name[33];
    RECORD Record;
    Reply->Count = 0;
    for (i = 0; ; ++i)
    {
        Size = ARRAYSIZE(Name);
        Error = RegEnumValueW(Accounts, i, Name, &Size, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
            return ERROR_SUCCESS;
        if (Error)
            return Error;
        if (Name[0] == L'@')
            continue;
        if (Reply->Count == MW_MAX_ACCOUNTS || ReadRecord(Name, &Record))
            return ERROR_INVALID_DATA;
        Record.Account.Active = IsSignedIn(Record.Account.Rid);
        Reply->Accounts[Reply->Count++] = Record.Account;
    }
}

static DWORD
Store(RECORD *Record, PCWSTR Password, BOOL New)
{
    WCHAR Sid[96];
    DWORD Error;
    ACCOUNT *Account = &Record->Account;
    if (!NT_SUCCESS(BCryptGenRandom(NULL, Record->Salt, sizeof(Record->Salt), BCRYPT_USE_SYSTEM_PREFERRED_RNG)) ||
        !Derive(Password, Record->Salt, Record->Verifier))
        return ERROR_GEN_FAILURE;
    SidString(Account->Rid, Sid);
    if (New)
    {
        Error = RegSetValueExW(Uid, Sid, 0, REG_DWORD, (PBYTE)&Account->UnixId, sizeof(DWORD));
        if (!Error)
            Error = RegSetValueExW(Gid, Sid, 0, REG_DWORD, (PBYTE)&Account->UnixId, sizeof(DWORD));
        if (Error)
        {
            RegDeleteValueW(Uid, Sid);
            return Error;
        }
    }
    Error = RegSetValueExW(Accounts, Account->Name, 0, REG_BINARY, (PBYTE)Record, sizeof(*Record));
    if (Error && New)
    {
        RegDeleteValueW(Uid, Sid);
        RegDeleteValueW(Gid, Sid);
    }
    return Error;
}

static BOOL
ValidName(PCWSTR Name)
{
    if (!*Name || !_wcsicmp(Name, L"Default") || !_wcsicmp(Name, L"Public") ||
        wcsspn(Name, L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != wcslen(Name))
        return FALSE;
    return !RtlIsDosDeviceName_U(Name);
}

DWORD
ChangeAccount(REQUEST *Request, PSID Caller, BOOL Admin)
{
    RECORD Record = {0};
    RESPONSE List;
    WCHAR Sid[96];
    DWORD Next, Type, Size = sizeof(Next), Error;
    PSID User;
    BOOL Own;

    if (!ValidName(Request->Name) || (DWORD)Request->Role > MwGuest)
        return ERROR_INVALID_PARAMETER;
    if (!Admin && Request->Operation != MwPassword)
        return ERROR_ACCESS_DENIED;
    Error = ReadRecord(Request->Name, &Record);
    if (Request->Operation == MwAdd)
    {
        if (Error != ERROR_FILE_NOT_FOUND)
            return Error ? Error : ERROR_ALREADY_EXISTS;
        if (ListAccounts(&List) || List.Count >= MW_MAX_ACCOUNTS)
            return ERROR_TOO_MANY_NAMES;
        if (RegQueryValueExW(Accounts, L"@Next", NULL, &Type, (PBYTE)&Next, &Size) ||
            Type != REG_DWORD || Size != sizeof(Next) || Next < 1002 || Next >= MAXDWORD - 1)
            return ERROR_INVALID_DATA;
        if (Next == 65534)
            ++Next;
        Record.Account.Rid = Record.Account.UnixId = Next++;
        Record.Account.Role = Request->Role;
        wcscpy(Record.Account.Name, Request->Name);
        Error = RegSetValueExW(Accounts, L"@Next", 0, REG_DWORD, (PBYTE)&Next, sizeof(Next));
        if (!Error)
            Error = Store(&Record, Request->Password, TRUE);
        return Error ? Error : RegFlushKey(Accounts);
    }
    if (Error)
        return Error;
    SidString(Record.Account.Rid, Sid);
    if (Request->Operation == MwDelete)
    {
        if (Record.Account.Rid == 500)
            return ERROR_ACCESS_DENIED;
        if (IsSignedIn(Record.Account.Rid))
            return ERROR_BUSY;
        Error = RegDeleteValueW(Accounts, Record.Account.Name);
        if (!Error)
        {
            RegDeleteValueW(Uid, Sid);
            RegDeleteValueW(Gid, Sid);
        }
        return Error ? Error : RegFlushKey(Accounts);
    }
    if (!ConvertStringSidToSidW(Sid, &User))
        return ERROR_INVALID_SID;
    Own = EqualSid(User, Caller);
    LocalFree(User);
    if (!Admin && !Own)
        return ERROR_ACCESS_DENIED;
    Error = Store(&Record, Request->Password, FALSE);
    return Error ? Error : RegFlushKey(Accounts);
}

BOOL
InitializeAccounts(VOID)
{
    RECORD Defaults[] = {{{L"Administrator", 500, 1000, MwAdmin}},
                         {{L"User", 1001, 1001, MwUser}},
                         {{L"Guest", 501, 65534, MwGuest}}};
    SECURITY Security;
    DWORD Disposition, Next = 1002, i, Size = sizeof(Machine), Type;
    BOOLEAN Old;
    SID World = {SID_REVISION, 1, {SECURITY_WORLD_SID_AUTHORITY}, {SECURITY_WORLD_RID}};

    if (!NT_SUCCESS(RtlAdjustPrivilege(SE_TCB_PRIVILEGE, TRUE, FALSE, &Old)) ||
        !NT_SUCCESS(RtlAdjustPrivilege(SE_CREATE_TOKEN_PRIVILEGE, TRUE, FALSE, &Old)) ||
        !NT_SUCCESS(RtlAdjustPrivilege(SE_ASSIGNPRIMARYTOKEN_PRIVILEGE, TRUE, FALSE, &Old)) ||
        !NT_SUCCESS(RtlAdjustPrivilege(SE_INCREASE_QUOTA_PRIVILEGE, TRUE, FALSE, &Old)) ||
        !ConnectMonitor() || !InitializeStandaloneProfiles() ||
        !NT_SUCCESS(BCryptOpenAlgorithmProvider(&Sha256, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
        return FALSE;
    if (!SecurityFor(&Security, NULL, 0, 0) ||
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ReactOS\\MinWin\\Accounts", 0, NULL, 0,
                        KEY_ALL_ACCESS, &Security.Attributes, &Accounts, &Disposition) ||
        !SecurityFor(&Security, &World, KEY_READ, 0) ||
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ReactOS\\Unix\\Uid", 0, NULL, 0,
                        KEY_ALL_ACCESS, &Security.Attributes, &Uid, NULL) ||
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ReactOS\\Unix\\Gid", 0, NULL, 0,
                        KEY_ALL_ACCESS, &Security.Attributes, &Gid, NULL))
        return FALSE;
    if (Disposition != REG_CREATED_NEW_KEY)
        return !RegQueryValueExW(Accounts, L"@Machine", NULL, &Type, (PBYTE)Machine, &Size) &&
               Type == REG_BINARY && Size == sizeof(Machine);
    if (!NT_SUCCESS(BCryptGenRandom(NULL, (PBYTE)Machine, sizeof(Machine), BCRYPT_USE_SYSTEM_PREFERRED_RNG)) ||
        RegSetValueExW(Accounts, L"@Machine", 0, REG_BINARY, (PBYTE)Machine, sizeof(Machine)) ||
        RegSetValueExW(Accounts, L"@Next", 0, REG_DWORD, (PBYTE)&Next, sizeof(Next)))
        return FALSE;
    for (i = 0; i < ARRAYSIZE(Defaults); ++i)
        if (Store(&Defaults[i], L"", TRUE))
            return FALSE;
    return !RegFlushKey(Accounts);
}

BOOL
CreateLogonToken(SESSION *Session)
{
    ROLE Role = Session->Account.Role;
    SID World = {SID_REVISION, 1, {SECURITY_WORLD_SID_AUTHORITY}, {SECURITY_WORLD_RID}};
    SID Local = {SID_REVISION, 1, {SECURITY_LOCAL_SID_AUTHORITY}, {SECURITY_LOCAL_RID}};
    SID Interactive = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_INTERACTIVE_RID}};
    SID Authenticated = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_AUTHENTICATED_USER_RID}};
    SID Label = {SID_REVISION, 1, {SECURITY_MANDATORY_LABEL_AUTHORITY}, {0}};
    struct { BYTE Revision, Count; SID_IDENTIFIER_AUTHORITY Authority; DWORD Rid[3]; }
        Builtin = {SID_REVISION, 2, {SECURITY_NT_AUTHORITY}, {SECURITY_BUILTIN_DOMAIN_RID}},
        Admin = {SID_REVISION, 2, {SECURITY_NT_AUTHORITY}, {SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS}},
        Logon = {SID_REVISION, 3, {SECURITY_NT_AUTHORITY}, {SECURITY_LOGON_IDS_RID}};
    const DWORD Flags = SE_GROUP_MANDATORY | SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT;
    struct { DWORD Count; SID_AND_ATTRIBUTES Entry[8]; } Groups =
        {Role == MwAdmin ? 8 : 7, {{&World, Flags}, {&Local, Flags}, {&Interactive, Flags},
         {&Authenticated, Flags}, {&Builtin, Flags}, {&Logon, Flags | SE_GROUP_LOGON_ID},
         {&Label, SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED}, {&Admin, Flags | SE_GROUP_OWNER}}};
    struct { DWORD Count; LUID_AND_ATTRIBUTES Entry[5]; } Privileges =
        {Role == MwAdmin ? 5 : Role == MwUser ? 2 : 1,
         {{{SE_CHANGE_NOTIFY_PRIVILEGE, 0}, SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT},
          {{SE_SHUTDOWN_PRIVILEGE, 0}, 0}, {{SE_BACKUP_PRIVILEGE, 0}, 0},
          {{SE_RESTORE_PRIVILEGE, 0}, 0}, {{SE_TAKE_OWNERSHIP_PRIVILEGE, 0}, 0}}};
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityImpersonation, SECURITY_STATIC_TRACKING, FALSE};
    OBJECT_ATTRIBUTES Attributes;
    TOKEN_USER User;
    TOKEN_OWNER Owner;
    TOKEN_PRIMARY_GROUP Primary;
    TOKEN_DEFAULT_DACL Dacl;
    TOKEN_SOURCE Source = {"MinWin"};
    LARGE_INTEGER Expiration;
    NTSTATUS Status;
    SECURITY Security;

    SidString(Session->Account.Rid, Session->SidString);
    if (!ConvertStringSidToSidW(Session->SidString, &Session->Sid) ||
        !SecurityFor(&Security, Session->Sid, GENERIC_ALL, 0) ||
        !NT_SUCCESS(NtAllocateLocallyUniqueId(&Source.SourceIdentifier)) ||
        !NT_SUCCESS(NtAllocateLocallyUniqueId(&Session->Logon)) ||
        !NT_SUCCESS(LogonRequest(RmCreateLogonSession, &Session->Logon)))
        return FALSE;

    Logon.Rid[1] = Session->Logon.HighPart;
    Logon.Rid[2] = Session->Logon.LowPart;
    Builtin.Rid[1] = Role == MwGuest ? DOMAIN_ALIAS_RID_GUESTS : DOMAIN_ALIAS_RID_USERS;
    Label.SubAuthority[0] = Role == MwAdmin ? SECURITY_MANDATORY_HIGH_RID :
                            Role == MwGuest ? SECURITY_MANDATORY_LOW_RID : SECURITY_MANDATORY_MEDIUM_RID;
    User.User.Sid = Primary.PrimaryGroup = Session->Sid;
    Owner.Owner = Role == MwAdmin ? (PSID)&Admin : Session->Sid;
    User.User.Attributes = 0;
    Dacl.DefaultDacl = (PACL)Security.Acl;
    Expiration.QuadPart = MAXLONGLONG;
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Attributes.SecurityQualityOfService = &Qos;
    /* SepCreateToken consumes the mandatory label as part of TokenGroups. */
    Status = NtCreateToken(&Session->Token, TOKEN_ALL_ACCESS, &Attributes, TokenPrimary, &Session->Logon,
                           &Expiration, &User, (PTOKEN_GROUPS)&Groups, (PTOKEN_PRIVILEGES)&Privileges,
                           &Owner, &Primary, &Dacl, &Source);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("mwdesk: NtCreateToken failed %08lx\n", Status);
        DeleteLogon(&Session->Logon);
        return FALSE;
    }
    if (Role == MwAdmin)
    {
        Status = LuaSplitToken(&Session->Token, &Session->FullToken);
        if (!NT_SUCCESS(Status))
        {
            SetLastError(RtlNtStatusToDosError(Status));
            return FALSE;
        }
    }
    return TRUE;
}
