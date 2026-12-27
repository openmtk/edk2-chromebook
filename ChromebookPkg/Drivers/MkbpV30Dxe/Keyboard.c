// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/ChromeEcLib.h>
#include <Library/ChromeEcTransportLib.h>

#define COLUMNS             18
#define POLL_MS             20
#define EVENTS_PER_POLL     8
#define MKBP_MORE_EVENTS    BIT7
#define MKBP_KEY_MATRIX     0
#define HOST_EVENT_MKBP     BIT26
#define HOST_EVENT_INVALID  BIT31

STATIC UINT8 mPrevious[COLUMNS];
STATIC UINT8 mVersion = 3;
STATIC BOOLEAN mMore;
STATIC EFI_KEY_DATA mQueue[64];
STATIC UINTN mHead;
STATIC UINTN mCount;
STATIC UINTN mRepeatCol;
STATIC UINTN mRepeatRow;
STATIC UINTN mRepeatTicks;

typedef struct {
  EFI_KEY_DATA               Match;
  EFI_KEY_NOTIFY_FUNCTION    Callback;
} NOTIFY;

STATIC NOTIFY mNotify[32];

STATIC
EFI_STATUS
EventsPending (BOOLEAN *Pending)
{
  EFI_STATUS Status;
  UINT32 Events;
  UINT32 Mask = HOST_EVENT_MKBP;

  Status = EcInterruptPending (Pending);
  if (Status != EFI_UNSUPPORTED) {
    return Status;
  }

  // Use the secondary host event mask when there is no interrupt GPIO.
  // Acknowledge only MKBP so other consumers retain their events.
  Status = EcCommand (EC_CMD_HOST_EVENT_GET_B, 0, NULL, 0, &Events, sizeof (Events));
  if (Status == EFI_UNSUPPORTED) {
    // Controllers without host event masks can be polled directly.
    *Pending = TRUE;
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status) || (Events & HOST_EVENT_INVALID)) {
    return EFI_DEVICE_ERROR;
  }

  *Pending = (Events & Mask) != 0;
  if (*Pending) {
    return EcCommand (EC_CMD_HOST_EVENT_CLEAR_B, 0, &Mask, sizeof (Mask), NULL, 0);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NextEvent (UINT8 *Event, UINTN *Size)
{
  EFI_STATUS Status;

  // Cache the working version. A transient SPI failure must not cause
  // a permanent downgrade to a narrower matrix.
  do {
    *Size = 1 + COLUMNS;
    Status = EcCommandEx (EC_CMD_GET_NEXT_EVENT, mVersion, NULL, 0, Event, Size);
    if ((Status != EFI_INCOMPATIBLE_VERSION) || (mVersion == 1)) {
      return Status;
    }

    mVersion--;
  } while (TRUE);
}

STATIC
BOOLEAN
Ghosted (CONST UINT8 *Matrix)
{
  UINTN Col;
  UINTN Other;
  UINT8 Rows;

  // Three corners suffice: a shared row plus another key in either
  // column can produce a phantom fourth key on a diode-less matrix.
  for (Col = 0; Col < COLUMNS; Col++) {
    for (Other = 0; Other < Col; Other++) {
      Rows = Matrix[Col] | Matrix[Other];
      if ((Matrix[Col] & Matrix[Other]) && (Rows & (Rows - 1))) {
        return TRUE;
      }
    }
  }

  return FALSE;
}

// Chromebook V30 matrix, US layout. Zero entries are modifiers or keys
// without a UEFI equivalent. Top-row actions act as function keys.
STATIC CONST CHAR8 mChars[8][COLUMNS] = {
  { [3]='b', [5]='n', [8]='=', [16]='/', [17]='7' },
  { [3]='g', [6]='h', [8]='\'', [11]='\b', [16]='*', [17]='8' },
  { [1]='\t', [3]='t', [5]=']', [6]='y', [8]='[', [16]='-', [17]='9' },
  { [1]='`', [3]='5', [4]='s', [6]='-', [8]='6', [11]='\\', [16]='6', [17]='+' },
  { [1]='a', 'd', 'f', [5]='k', 'j', [8]=';', 'l', [11]='\r', [16]='.', '3' },
  { [1]='1', ',', '.', '/', 'c', ' ', [8]='x', 'v', [11]='m', [16]='5', '2' },
  { [1]='z', '3', '4', '2', '8', '0', [8]='7', '9', [16]='4', '1' },
  { [1]='u', 'i', 'o', 'p', 'q', 'w', [8]='e', 'r', [16]='0', '\r' }
};

STATIC CONST UINT16 mScan[8][COLUMNS] = {
  { [1]=SCAN_F11, [2]=SCAN_F1, [4]=SCAN_F10 },
  { [1]=SCAN_ESC, [2]=SCAN_F4, [4]=SCAN_F7, [5]=SCAN_F12, [9]=SCAN_F9 },
  { [2]=SCAN_F3, [4]=SCAN_F6, [9]=SCAN_DELETE, [11]=SCAN_F8 },
  { [2]=SCAN_F2 },
  { [4]=SCAN_F5 },
  [6]={ [11]=SCAN_DOWN, [12]=SCAN_RIGHT },
  [7]={ [11]=SCAN_UP, [12]=SCAN_LEFT }
};

STATIC CHAR16
ShiftChar (CHAR8 Ch)
{
  CONST CHAR8 *Plain = "1234567890-=[]\\;',./`";
  CONST CHAR8 *Shift = "!@#$%^&*()_+{}|\"<>?~";
  UINTN Index;

  for (Index = 0; Plain[Index] != 0; Index++) {
    if (Plain[Index] == Ch) {
      return Shift[Index];
    }
  }

  return AsciiCharToUpper (Ch);
}

STATIC
UINT32
Modifiers (CONST UINT8 *Matrix)
{
  UINT32 State = EFI_SHIFT_STATE_VALID;

  if (Matrix[7] & BIT5) { State |= EFI_LEFT_SHIFT_PRESSED; }
  if (Matrix[7] & BIT7) { State |= EFI_RIGHT_SHIFT_PRESSED; }
  if (Matrix[14] & BIT1) { State |= EFI_LEFT_CONTROL_PRESSED; }
  if (Matrix[14] & BIT3) { State |= EFI_RIGHT_CONTROL_PRESSED; }
  if (Matrix[13] & BIT6) { State |= EFI_LEFT_ALT_PRESSED; }
  if (Matrix[10] & BIT0) { State |= EFI_RIGHT_ALT_PRESSED; }
  if (Matrix[0] & BIT3) { State |= EFI_LEFT_LOGO_PRESSED; }
  return State;
}

STATIC
BOOLEAN
QueueKey (UINTN Row, UINTN Col, UINT32 State)
{
  EFI_KEY_DATA Key = { 0 };
  EFI_KEY_DATA *Match;
  UINTN Index;
  CHAR8 Ch = mChars[Row][Col];

  Key.Key.ScanCode = mScan[Row][Col];
  if ((Key.Key.ScanCode == SCAN_NULL) && (Ch == 0)) {
    return FALSE;
  }

  Key.KeyState.KeyShiftState = State;
  Key.Key.UnicodeChar = (State & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) ?
                        ShiftChar (Ch) : Ch;
  mQueue[(mHead + mCount) % ARRAY_SIZE (mQueue)] = Key;
  mCount++;

  for (Index = 0; Index < ARRAY_SIZE (mNotify); Index++) {
    Match = &mNotify[Index].Match;
    if ((mNotify[Index].Callback != NULL) &&
        (CompareMem (&Match->Key, &Key.Key, sizeof (EFI_INPUT_KEY)) == 0) &&
        ((Match->KeyState.KeyShiftState == 0) || (Match->KeyState.KeyShiftState == State))) {
      mNotify[Index].Callback (&Key);
    }
  }

  return TRUE;
}

STATIC
VOID
ProcessMatrix (CONST UINT8 *Data, UINTN Size)
{
  UINT8 Matrix[COLUMNS] = { 0 };
  UINTN Col;
  UINTN Row;
  UINT32 State;

  // Older command versions return fewer columns.
  CopyMem (Matrix, Data, Size);
  if (Ghosted (Matrix)) {
    mRepeatTicks = 0;
    return;
  }

  if (!(Matrix[mRepeatCol] & (1U << mRepeatRow))) {
    mRepeatTicks = 0;
  }

  State = Modifiers (Matrix);
  for (Col = 0; Col < COLUMNS; Col++) {
    for (Row = 0; Row < ARRAY_SIZE (mChars); Row++) {
      if ((Matrix[Col] & ~mPrevious[Col] & (1U << Row)) && QueueKey (Row, Col, State)) {
        mRepeatCol = Col;
        mRepeatRow = Row;
        mRepeatTicks = 500 / POLL_MS;
      }
    }
  }

  CopyMem (mPrevious, Matrix, COLUMNS);
}

STATIC VOID EFIAPI
Poll (EFI_EVENT Event, VOID *Context)
{
  UINT8 Data[1 + COLUMNS];
  UINTN Size;
  UINTN Index;
  EFI_STATUS Status;

  // With three-corner filtering each active key has a unique row or
  // column. Reserve enough FIFO space for a whole snapshot before reading.
  for (Index = 0; Index < EVENTS_PER_POLL; Index++) {
    if (ARRAY_SIZE (mQueue) - mCount < COLUMNS + ARRAY_SIZE (mChars)) {
      return;
    }

    if (!mMore) {
      Status = EventsPending (&mMore);
      if (EFI_ERROR (Status)) {
        mRepeatTicks = 0;
        mMore = FALSE;
        return;
      }

      if (!mMore) {
        break;
      }
    }

    Status = NextEvent (Data, &Size);
    if (Status == EFI_NOT_READY) {
      mMore = FALSE;
      break;
    }

    if (EFI_ERROR (Status) || (Size == 0)) {
      mRepeatTicks = 0;
      mMore = FALSE;
      return;
    }

    // Version 1 lacks the more-events flag. Read until unavailable.
    mMore = (mVersion == 1) || ((Data[0] & MKBP_MORE_EVENTS) != 0);
    if (((Data[0] & ~MKBP_MORE_EVENTS) == MKBP_KEY_MATRIX) && (Size > 1)) {
      ProcessMatrix (&Data[1], Size - 1);
    }

    if (!mMore) {
      break;
    }
  }

  // Never repeat ahead of a queued release or fill the FIFO while a
  // boot application is busy.
  if (!mMore && (mCount == 0) && (mRepeatTicks != 0) && (--mRepeatTicks == 0)) {
    QueueKey (mRepeatRow, mRepeatCol, Modifiers (mPrevious));
    mRepeatTicks = 40 / POLL_MS;
  }
}

STATIC EFI_STATUS EFIAPI
Reset (EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, BOOLEAN Verify)
{
  EFI_TPL OldTpl = gBS->RaiseTPL (TPL_NOTIFY);

  mHead = 0;
  mCount = 0;
  mRepeatTicks = 0;
  ZeroMem (mPrevious, sizeof (mPrevious));
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Dequeue (EFI_KEY_DATA *Data)
{
  EFI_TPL OldTpl;
  EFI_STATUS Status = EFI_NOT_READY;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (mCount != 0) {
    *Data = mQueue[mHead];
    mHead = (mHead + 1) % ARRAY_SIZE (mQueue);
    mCount--;
    Status = EFI_SUCCESS;
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC EFI_STATUS EFIAPI
ReadKey (EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, EFI_INPUT_KEY *Key)
{
  EFI_KEY_DATA Data;
  EFI_STATUS Status;
  CHAR16 Letter;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = Dequeue (&Data);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // SimpleTextIn has no separate modifier state. Follow UsbKbDxe for
  // Ctrl+A through Ctrl+Z while preserving the full key for ReadKeyEx.
  *Key = Data.Key;
  if (Data.KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) {
    Letter = CharToUpper (Key->UnicodeChar);
    if ((Letter >= L'A') && (Letter <= L'Z')) {
      Key->UnicodeChar = Letter - L'A' + 1;
    }
  }

  return EFI_SUCCESS;
}

STATIC VOID EFIAPI
Wait (EFI_EVENT Event, VOID *Context)
{
  if (mCount != 0) {
    gBS->SignalEvent (Event);
  }
}

STATIC EFI_STATUS EFIAPI
ResetEx (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, BOOLEAN Verify)
{
  return Reset (NULL, Verify);
}

STATIC EFI_STATUS EFIAPI
ReadEx (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, EFI_KEY_DATA *Data)
{
  return (Data == NULL) ? EFI_INVALID_PARAMETER : Dequeue (Data);
}

STATIC EFI_STATUS EFIAPI
SetState (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, EFI_KEY_TOGGLE_STATE *State)
{
  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI
Register (
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, EFI_KEY_DATA *Data,
  EFI_KEY_NOTIFY_FUNCTION Callback, VOID **Handle
  )
{
  UINTN Index;

  if (!Data || !Callback || !Handle) {
    return EFI_INVALID_PARAMETER;
  }

  for (Index = 0; Index < ARRAY_SIZE (mNotify); Index++) {
    if (mNotify[Index].Callback == NULL) {
      mNotify[Index].Match = *Data;
      mNotify[Index].Callback = Callback;
      *Handle = &mNotify[Index];
      return EFI_SUCCESS;
    }
  }

  return EFI_OUT_OF_RESOURCES;
}

STATIC EFI_STATUS EFIAPI
Unregister (EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *This, VOID *Handle)
{
  UINTN Index;

  for (Index = 0; Index < ARRAY_SIZE (mNotify); Index++) {
    if ((Handle == &mNotify[Index]) && (mNotify[Index].Callback != NULL)) {
      mNotify[Index].Callback = NULL;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL mInput = { Reset, ReadKey, NULL };
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL mEx = { ResetEx, ReadEx, NULL, SetState, Register, Unregister };

EFI_STATUS EFIAPI
KeyboardInit (EFI_HANDLE Image, EFI_SYSTEM_TABLE *SystemTable)
{
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_HANDLE Handle = NULL;
  EFI_EVENT Timer = NULL;
  EFI_STATUS Status;

  Vendor.Header.Type = HARDWARE_DEVICE_PATH;
  Vendor.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&Vendor.Header, sizeof (Vendor));
  CopyGuid (&Vendor.Guid, &gEfiCallerIdGuid);
  Path = AppendDevicePathNode (NULL, &Vendor.Header);
  if (Path == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, Wait, NULL, &mInput.WaitForKey);
  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, Wait, NULL, &mEx.WaitForKeyEx);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Poll, NULL, &Timer);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Timer, TimerPeriodic, POLL_MS * 10000);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle, &gEfiDevicePathProtocolGuid, Path,
                    &gEfiSimpleTextInProtocolGuid, &mInput, &gEfiSimpleTextInputExProtocolGuid, &mEx, NULL
                    );
  }

  if (EFI_ERROR (Status)) {
    if (Timer) { gBS->CloseEvent (Timer); }
    if (mInput.WaitForKey) { gBS->CloseEvent (mInput.WaitForKey); }
    if (mEx.WaitForKeyEx) { gBS->CloseEvent (mEx.WaitForKeyEx); }
    FreePool (Path);
    return Status;
  }

  EfiBootManagerUpdateConsoleVariable (ConIn, Path, NULL);
  return EFI_SUCCESS;
}
