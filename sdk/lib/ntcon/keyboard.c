/*
 * PROJECT:     ReactOS Native Console
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Keyboard class scan code translation
 */

#include "ntconp.h"

#define LEFT_SHIFT  0x01
#define RIGHT_SHIFT 0x02
#define LEFT_CTRL   0x04
#define RIGHT_CTRL  0x08
#define CAPS_LOCK   0x10
#define NUM_LOCK    0x20
#define KANA_LOCK   0x40
#define LEFT_ALT    0x80
#define RIGHT_ALT   0x100
#define KBDKANA     0x08

#define SHIFT_KEYS (LEFT_SHIFT | RIGHT_SHIFT)
#define CTRL_KEYS  (LEFT_CTRL | RIGHT_CTRL)
#define ALT_KEYS   (LEFT_ALT | RIGHT_ALT)

static BOOLEAN
ComposeKey(
    _Inout_ PKEY_STATE State,
    _In_reads_(Count) PCWSTR Text,
    _In_ UCHAR Count,
    _In_ BOOLEAN Dead,
    _Out_ PWCHAR Key)
{
    WCHAR Accent = State->DeadKey, First = *Text;
    PDEADKEY Entry;

    State->DeadKey = 0;
    if (Accent)
    {
        for (Entry = State->Layout->pDeadKey; Entry && Entry->dwBoth; ++Entry)
        {
            if (Entry->dwBoth == MAKELONG(*Text, Accent))
            {
                First = Entry->wchComposed;
                Dead = !!(Entry->uFlags & DKF_DEAD);
                Accent = 0;
                break;
            }
        }
    }

    if (Dead)
    {
        State->DeadKey = First;
        *Key = Accent;
        return Accent != 0;
    }

    /* The layout remains loaded until all characters have been read. */
    if (Accent)
        *Key = Accent;
    else
    {
        *Key = First;
        ++Text;
        --Count;
    }
    State->Pending = Text;
    State->Remaining = Count;
    return TRUE;
}

static BOOLEAN
LigatureKey(
    _Inout_ PKEY_STATE State,
    _In_ UCHAR Vk,
    _In_ ULONG Column,
    _Out_ PWCHAR Key)
{
    PKBDTABLES Layout = State->Layout;
    PLIGATURE1 Entry;
    UCHAR Count;

    for (Entry = Layout->pLigature; Entry && Entry->VirtualKey; Entry = (PLIGATURE1)((PUCHAR)Entry + Layout->cbLgEntry))
    {
        if (Entry->VirtualKey != Vk || Entry->ModificationNumber != Column)
            continue;

        Count = Layout->nLgMaxd;
        while (Count && Entry->wch[Count - 1] == WCH_NONE)
            --Count;
        return Count && ComposeKey(State, Entry->wch, Count, FALSE, Key);
    }
    return FALSE;
}

static BOOLEAN
CharacterKey(
    _Inout_ PKEY_STATE State,
    _In_ UCHAR Vk,
    _In_ ULONG Bits,
    _Out_ PWCHAR Key)
{
    PMODIFIERS Modifiers = State->Layout->pCharModifiers;
    PVK_TO_WCHAR_TABLE Table;
    PVK_TO_WCHARS1 Row;
    ULONG Column;
    UCHAR Caps = (Bits & KBDALT) ? CAPLOKALTGR : CAPLOK;

    if ((Bits & (KBDCTRL | KBDALT)) == KBDCTRL && Vk >= 'A' && Vk <= 'Z')
    {
        *Key = Vk - 'A' + 1;
        return TRUE;
    }

    for (Table = State->Layout->pVkToWcharTable; Table->pVkToWchars; ++Table)
    {
        for (Row = Table->pVkToWchars; Row->VirtualKey; Row = (PVK_TO_WCHARS1)((PUCHAR)Row + Table->cbSize))
        {
            if (Row->VirtualKey != Vk)
                continue;

            if (State->CapsLock && (Row->Attributes & Caps))
                Bits ^= KBDSHIFT;
            if (State->KanaLock && (Row->Attributes & KANALOK))
                Bits |= KBDKANA;
            if (Bits > Modifiers->wMaxModBits)
                return FALSE;
            Column = Modifiers->ModNumber[Bits];
            if (Column == SHFT_INVALID || Column >= Table->nModifications)
                return FALSE;

            switch (Row->wch[Column])
            {
                case WCH_NONE:
                    return FALSE;
                case WCH_LGTR:
                    return LigatureKey(State, Vk, Column, Key);
                case WCH_DEAD:
                    Row = (PVK_TO_WCHARS1)((PUCHAR)Row + Table->cbSize);
                    return Row->VirtualKey == 0xff && ComposeKey(State, &Row->wch[Column], 1, TRUE, Key);
                default:
                    return ComposeKey(State, &Row->wch[Column], 1, FALSE, Key);
            }
        }
    }
    return FALSE;
}

static UCHAR
NumpadKey(
    _In_ UCHAR Vk)
{
    static const UCHAR Numbers[] = {VK_NUMPAD9, VK_NUMPAD3, VK_NUMPAD1, VK_NUMPAD7,
                                    VK_NUMPAD4, VK_NUMPAD8, VK_NUMPAD6, VK_NUMPAD2};

    if (Vk >= VK_PRIOR && Vk <= VK_DOWN)
        return Numbers[Vk - VK_PRIOR];
    if (Vk == VK_CLEAR)
        return VK_NUMPAD5;
    if (Vk == VK_INSERT)
        return VK_NUMPAD0;
    if (Vk == VK_DELETE)
        return VK_DECIMAL;
    return Vk;
}

BOOLEAN
NtConTranslateKey(
    _Inout_ PKEY_STATE State,
    _In_ PKEYBOARD_INPUT_DATA Input,
    _Out_ PWCHAR Key)
{
    USHORT Code = Input->MakeCode;
    USHORT Mask = 0, Mapping;
    BOOLEAN Shift = !!(State->Pressed & SHIFT_KEYS);
    ULONG Bits = Shift ? KBDSHIFT : 0;
    PVSC_VK Extended;
    UCHAR Vk;

    if (Code == KEYBOARD_OVERRUN_MAKE_CODE)
    {
        State->Pressed = 0;
        State->SwitchPending = FALSE;
        State->DeadKey = 0;
        return FALSE;
    }

    if (Input->Flags & (KEY_E0 | KEY_E1))
    {
        Extended = (Input->Flags & KEY_E0) ? State->Layout->pVSCtoVK_E0 : State->Layout->pVSCtoVK_E1;
        if (!Extended)
            return FALSE;
        while (Extended->Vsc && Extended->Vsc != Code)
            ++Extended;
        if (!Extended->Vsc)
            return FALSE;
        Mapping = Extended->Vk;
    }
    else
    {
        if (Code >= State->Layout->bMaxVSCtoVK)
            return FALSE;
        Mapping = State->Layout->pusVSCtoVK[Code];
    }
    Vk = LOBYTE(Mapping);
    if (!Vk || Vk == 0xff)
        return FALSE;

    switch (Vk)
    {
        case VK_LSHIFT:
            Mask = LEFT_SHIFT;
            break;
        case VK_RSHIFT:
            Mask = RIGHT_SHIFT;
            break;
        case VK_LCONTROL:
            Mask = LEFT_CTRL;
            break;
        case VK_RCONTROL:
            Mask = RIGHT_CTRL;
            break;
        case VK_LMENU:
            Mask = LEFT_ALT;
            break;
        case VK_RMENU:
            Mask = RIGHT_ALT;
            break;
        case VK_CAPITAL:
        case VK_DBE_ALPHANUMERIC:
            Mask = CAPS_LOCK;
            break;
        case VK_NUMLOCK:
            Mask = NUM_LOCK;
            break;
        case VK_KANA:
        case VK_DBE_HIRAGANA:
            Mask = KANA_LOCK;
            break;
    }
    if (Input->Flags & KEY_BREAK)
    {
        State->Pressed &= ~Mask;
        if (State->SwitchPending && (Mask & (SHIFT_KEYS | LEFT_ALT)))
        {
            State->SwitchPending = FALSE;
            NtConLoadLayout(State);
        }
        return FALSE;
    }
    if (Mask & State->Pressed)
        return FALSE;

    State->Pressed |= Mask;
    State->SwitchPending = (Mask & (SHIFT_KEYS | LEFT_ALT)) && (State->Pressed & SHIFT_KEYS) &&
                           (State->Pressed & LEFT_ALT) && !(State->Pressed & (CTRL_KEYS | RIGHT_ALT));
    if (Mask)
    {
        if (Mask == CAPS_LOCK)
            State->CapsLock = !State->CapsLock;
        if (Mask == NUM_LOCK)
            State->NumLock = !State->NumLock;
        if (Mask == KANA_LOCK)
            State->KanaLock = !State->KanaLock;
        return FALSE;
    }

    if ((Mapping & KBDNUMPAD) && State->NumLock != Shift)
    {
        Vk = NumpadKey(Vk);
        Bits &= ~KBDSHIFT;
    }

    switch (Vk)
    {
        case VK_HOME:
            *Key = NTCON_KEY_HOME;
            break;
        case VK_UP:
            *Key = NTCON_KEY_UP;
            break;
        case VK_LEFT:
            *Key = NTCON_KEY_LEFT;
            break;
        case VK_RIGHT:
            *Key = NTCON_KEY_RIGHT;
            break;
        case VK_END:
            *Key = NTCON_KEY_END;
            break;
        case VK_DOWN:
            *Key = NTCON_KEY_DOWN;
            break;
        case VK_DELETE:
            *Key = NTCON_KEY_DELETE;
            break;
        default:
            if (State->Pressed & CTRL_KEYS)
                Bits |= KBDCTRL;
            if (State->Pressed & ALT_KEYS)
                Bits |= KBDALT;
            if ((State->Pressed & RIGHT_ALT) && (State->Layout->fLocaleFlags & KLLF_ALTGR))
                Bits |= KBDCTRL;
            return CharacterKey(State, Vk, Bits, Key);
    }
    return TRUE;
}
