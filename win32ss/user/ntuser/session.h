/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* MM owns this context until the last attachment to the session drains. */
typedef struct _USER_SESSION
{
    ULONG Id;
    NTSTATUS InitializationStatus;
    HANDLE Heap;
    PVOID HeapSection;
    PUSER_HANDLE_TABLE Handles;
    PVOID ReferencesSection;
    LIST_ENTRY DceList;
    LIST_ENTRY DwmDesktopList;
    INT DceCount;
    PEPROCESS CsrProcess;
    PVOID ApiPort;
    DWORD PendingThreads;
    HANDLE LogonProcess;
    HWND SasWindow;
    PWINSTATION_OBJECT InputStation;
    UNICODE_STRING StationDirectory;
    HANDLE StationHandle;
    PDESKTOP InputDesktop;
    PTHREADINFO DesktopThread;
    PKEVENT DesktopStarted;
    PKEVENT DesktopSwitch;
    HANDLE SwitchHandle;
    PPROCESSINFO InputProvider;
    PPROCESSINFO ProcessList;
    PPROCESSINFO ScreenSaver;
    PUSER_MESSAGE_QUEUE ForegroundQueue;
    PUSER_MESSAGE_QUEUE PreviousQueue;
    PTHREADINFO ForegroundThread;
    PTHREADINFO LastInputThread;
    PPROCESSINFO ForegroundLock;
    ULONG ForegroundLockCount;
    HWND OldFullscreen;
    PTHREADINFO RawInputThread;
    PATTACHINFO AttachList;
    INT AttachCount;
    PKL BaseLayout;
    PKBDFILE KeyboardFiles;
    DWORD FontSignature;
    UINT SystemCharSet;
    HKL ShellLayout;
    PHOT_KEY HotKeys;
    UINT ModifierCandidate;
    LONG KeyboardFlags;
    PKEVENT KeyboardEvent;
    BYTE KeyState[64];
    BYTE RecentKeys[32];
    MOUSEMOVEPOINT MouseHistory[64];
    INT MouseCount;
    PUSER_MESSAGE_QUEUE CursorQueue;
    ULONG_PTR MouseMoveExtraInfo;
    DWORD MouseMoveTimeStamp;
    LIST_ENTRY SentMessages;
    SYSTEMCURICO SystemCursors[ROCR_HELP + 1];
    SYSTEMCURICO SystemIcons[ROIC_WINLOGO + 1];
    SYSTEM_CURSORINFO Cursor;
    PCURICON_OBJECT CursorList;
    DWORD InputTick;
    PKTIMER InputTimer;
    LIST_ENTRY TimerList;
    LONG LastTimerTick;
    LONG GuiApps;
    PMONITOR Monitors;
    PMDEVOBJ Display;
    GRAPHICS_DEVICE VirtualDevice;
    SIZEL Resolution;
    PPDEVOBJ DeviceList;
    KEVENT VirtualKeyboard;
    HDC ScreenDC;
    HDC SystemBitmapDC;
    PPROCESSINFO Fullscreen;
    PSERVERINFO ServerInfo;
    HINSTANCE ClientModule;
    BOOL ClientInitialized;
    PRTL_ATOM_TABLE Atoms;
    SPIVALUES Parameters;
    BOOL ParametersInitialized;
    PGDI_HANDLE_TABLE GdiHandles;
    PVOID GdiSection;
    PENTRY GdiEntries;
    PULONG GdiReferences;
    volatile ULONG FreeIndex;
    volatile ULONG UnusedIndex;
    HGDIOBJ Stock[NB_STOCK_OBJECTS];
} USER_SESSION, *PUSER_SESSION;

PVOID NTAPI PsGetWin32SessionData(VOID);
NTSTATUS NTAPI PsSetWin32SessionData(PVOID Data, VOID (NTAPI *Cleanup)(PVOID));

FORCEINLINE PUSER_SESSION UserSession(VOID)
{
    return (PUSER_SESSION)PsGetWin32SessionData();
}

NTSTATUS UserInitializeSession(VOID);

#define gpepCSRSS                     (UserSession()->CsrProcess)
#define CsrApiPort                    (UserSession()->ApiPort)
#define gdwPendingSystemThreads       (UserSession()->PendingThreads)
#define gpidLogon                     (UserSession()->LogonProcess)
#define hwndSAS                       (UserSession()->SasWindow)
#define InputWindowStation            (UserSession()->InputStation)
#define gustrWindowStationsDir        (UserSession()->StationDirectory)
#define ghWinStaDir                   (UserSession()->StationHandle)
#define gpdeskInputDesktop            (UserSession()->InputDesktop)
#define gptiDesktopThread             (UserSession()->DesktopThread)
#define gpDesktopThreadStartedEvent   (UserSession()->DesktopStarted)
#define gpDesktopSwitchEvent          (UserSession()->DesktopSwitch)
#define ghDesktopSwitchEvent          (UserSession()->SwitchHandle)
#define gppiInputProvider             (UserSession()->InputProvider)
#define gppiList                      (UserSession()->ProcessList)
#define ppiScrnSaver                  (UserSession()->ScreenSaver)
#define gpqForeground                 (UserSession()->ForegroundQueue)
#define gpqForegroundPrev             (UserSession()->PreviousQueue)
#define gptiForeground                (UserSession()->ForegroundThread)
#define ptiLastInput                  (UserSession()->LastInputThread)
#define gppiLockSFW                   (UserSession()->ForegroundLock)
#define guSFWLockCount                (UserSession()->ForegroundLockCount)
#define ghwndOldFullscreen            (UserSession()->OldFullscreen)
#define ptiRawInput                   (UserSession()->RawInputThread)
#define gpai                          (UserSession()->AttachList)
#define paiCount                      (UserSession()->AttachCount)
#define gspklBaseLayout               (UserSession()->BaseLayout)
#define gpkfList                      (UserSession()->KeyboardFiles)
#define gSystemFS                     (UserSession()->FontSignature)
#define gSystemCPCharSet              (UserSession()->SystemCharSet)
#define ghKLSentToShell               (UserSession()->ShellLayout)
#define gphkFirst                     (UserSession()->HotKeys)
#define gfsModOnlyCandidate           (UserSession()->ModifierCandidate)
#define gKeyboardFlags                (UserSession()->KeyboardFlags)
#define gKeyboardUpdatesEvent         (UserSession()->KeyboardEvent)
#define gafAsyncKeyState              (UserSession()->KeyState)
#define gafAsyncKeyStateRecentDown    (UserSession()->RecentKeys)
#define gMouseHistoryOfMoves          (UserSession()->MouseHistory)
#define gcMouseHistoryOfMoves         (UserSession()->MouseCount)
#define gasyscur                      (UserSession()->SystemCursors)
#define gasysico                      (UserSession()->SystemIcons)
#define gSysCursorInfo                (UserSession()->Cursor)
#define gcurFirst                     (UserSession()->CursorList)
#define LastInputTick                 (UserSession()->InputTick)
#define MasterTimer                   (UserSession()->InputTimer)
#define TimersListHead                (UserSession()->TimerList)
#define TimeLast                      (UserSession()->LastTimerTick)
#define NrGuiAppsRunning              (UserSession()->GuiApps)
#define gMonitorList                  (UserSession()->Monitors)
#define gpmdev                        (UserSession()->Display)
#define ScreenDeviceContext           (UserSession()->ScreenDC)
#define hSystemBM                     (UserSession()->SystemBitmapDC)
#define gpFullscreen                  (UserSession()->Fullscreen)
#define gpsi                          (UserSession()->ServerInfo)
#define hModClient                    (UserSession()->ClientModule)
#define ClientPfnInit                 (UserSession()->ClientInitialized)
#define gAtomTable                    (UserSession()->Atoms)
#define gspv                          (UserSession()->Parameters)
#define gbSpiInitialized              (UserSession()->ParametersInitialized)
#define GdiHandleTable                (UserSession()->GdiHandles)
#define gpvGdiHdlTblSection           (UserSession()->GdiSection)
#define gpentHmgr                     (UserSession()->GdiEntries)
#define gpaulRefCount                 (UserSession()->GdiReferences)
#define gulFirstFree                  (UserSession()->FreeIndex)
#define gulFirstUnused                (UserSession()->UnusedIndex)
#define StockObjects                  (UserSession()->Stock)
