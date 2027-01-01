// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <Uefi.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Soc.h>

#define BUTTON_BANK       3
#define POLL_PERIOD_100NS 200000
#define MAX_KEY_NOTIFY    64

/* The D-pad repeats while it is held: after half a second, ten times a second. */
#define REPEAT_BUTTONS    (BIT0 | BIT1 | BIT2 | BIT3)
#define REPEAT_DELAY      25
#define REPEAT_PERIOD     5

/* All these lines are active low, as in the upstream board device tree. */
STATIC CONST struct {
  UINT8            Pin;
  EFI_INPUT_KEY    Key;
} mButtons[] = {
  { GPIO_PIN_PB0, { SCAN_UP,    0 } },
  { GPIO_PIN_PB1, { SCAN_DOWN,  0 } },
  { GPIO_PIN_PB2, { SCAN_LEFT,  0 } },
  { GPIO_PIN_PB3, { SCAN_RIGHT, 0 } },
  { GPIO_PIN_PB6, { SCAN_NULL,  CHAR_CARRIAGE_RETURN } },  // A
  { GPIO_PIN_PB7, { SCAN_ESC,   0 } },                    // B
  { GPIO_PIN_PA7, { SCAN_F2,    0 } },                    // Menu
};

STATIC UINT32  mPrevious;
STATIC UINT32  mStable;
STATIC UINT32  mPending;
STATIC UINTN   mHeld;       // polls since the last press

STATIC struct {
  EFI_INPUT_KEY              Key;
  EFI_KEY_NOTIFY_FUNCTION    Callback;
} mNotifications[MAX_KEY_NOTIFY];

/* The handle of a key combination that these buttons cannot make. */
STATIC UINT8  mNeverPressed;

STATIC struct {
  VENDOR_DEVICE_PATH          Device;
  EFI_DEVICE_PATH_PROTOCOL    End;
} mDevicePath = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0xd873390f, 0x5043, 0x4a62, { 0xa3, 0xa4, 0xe9, 0xf6, 0xbe, 0x9d, 0xf6, 0x93 } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } },
};

STATIC
VOID
EFIAPI
PollButtons (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32        Current;
  UINT32        Stable;
  UINT32        NewPresses;
  UINTN         Index;
  UINTN         Slot;
  EFI_KEY_DATA  Data;

  Current = 0;
  for (Index = 0; Index < ARRAY_SIZE (mButtons); Index++) {
    if (!GpioPinReadActual (BUTTON_BANK, mButtons[Index].Pin)) {
      Current |= 1U << Index;
    }
  }

  /* Change a key's state only after two consecutive matching samples. */
  Stable = (mStable & (mPrevious ^ Current)) | (mPrevious & Current);
  NewPresses = Stable & ~mStable;
  mStable = Stable;
  mPrevious = Current;

  if ((NewPresses != 0) || ((Stable & REPEAT_BUTTONS) == 0)) {
    mHeld = 0;
  } else if (++mHeld >= REPEAT_DELAY) {
    mHeld     -= REPEAT_PERIOD;
    NewPresses = Stable & REPEAT_BUTTONS;
  }

  mPending |= NewPresses;

  for (Index = 0; Index < ARRAY_SIZE (mButtons); Index++) {
    if ((NewPresses & (1U << Index)) == 0) {
      continue;
    }

    for (Slot = 0; Slot < ARRAY_SIZE (mNotifications); Slot++) {
      if ((mNotifications[Slot].Callback != NULL) &&
          (mNotifications[Slot].Key.ScanCode == mButtons[Index].Key.ScanCode) &&
          (mNotifications[Slot].Key.UnicodeChar == mButtons[Index].Key.UnicodeChar))
      {
        Data = (EFI_KEY_DATA){ .Key = mButtons[Index].Key };
        mNotifications[Slot].Callback (&Data);
      }
    }
  }
}

STATIC
VOID
EFIAPI
WaitForKey (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mPending != 0) {
    gBS->SignalEvent (Event);
  }
}

STATIC
EFI_STATUS
EFIAPI
Reset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  EFI_TPL  Tpl;

  Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  mPending = 0;
  gBS->RestoreTPL (Tpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
ReadKey (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  EFI_TPL  Tpl;
  UINTN    Index;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  for (Index = 0; Index < ARRAY_SIZE (mButtons); Index++) {
    if ((mPending & (1U << Index)) != 0) {
      mPending &= ~(1U << Index);
      *Key = mButtons[Index].Key;
      gBS->RestoreTPL (Tpl);
      return EFI_SUCCESS;
    }
  }

  gBS->RestoreTPL (Tpl);
  return EFI_NOT_READY;
}

STATIC
EFI_STATUS
EFIAPI
ResetEx (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  return Reset (NULL, ExtendedVerification);
}

STATIC
EFI_STATUS
EFIAPI
ReadKeyEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  KeyData->KeyState = (EFI_KEY_STATE){ 0 };
  return ReadKey (NULL, &KeyData->Key);
}

STATIC
EFI_STATUS
EFIAPI
SetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  /* No lock keys and no lights: nothing to set, and no fault either. */
  return (KeyToggleState == NULL) ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            Callback,
  OUT VOID                               **NotifyHandle
  )
{
  UINTN  Index;
  UINTN  Free;

  if ((KeyData == NULL) || (Callback == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((KeyData->KeyState.KeyShiftState & ~EFI_SHIFT_STATE_VALID) ||
      (KeyData->KeyState.KeyToggleState & ~EFI_TOGGLE_STATE_VALID))
  {
    /*
     * A combination these buttons cannot make (Ctrl+Alt+F12).  Not an error:
     * the console splitter gives every key it knows to a new device, and at
     * the first error it leaves the device out, together with the keys the
     * boot countdown waits for.
     */
    *NotifyHandle = &mNeverPressed;
    return EFI_SUCCESS;
  }

  Free = ARRAY_SIZE (mNotifications);
  for (Index = 0; Index < ARRAY_SIZE (mNotifications); Index++) {
    if ((mNotifications[Index].Callback == Callback) &&
        (mNotifications[Index].Key.ScanCode == KeyData->Key.ScanCode) &&
        (mNotifications[Index].Key.UnicodeChar == KeyData->Key.UnicodeChar))
    {
      *NotifyHandle = &mNotifications[Index];
      return EFI_SUCCESS;
    }

    if ((mNotifications[Index].Callback == NULL) && (Free == ARRAY_SIZE (mNotifications))) {
      Free = Index;
    }
  }

  if (Free == ARRAY_SIZE (mNotifications)) {
    return EFI_OUT_OF_RESOURCES;
  }

  mNotifications[Free].Key = KeyData->Key;
  mNotifications[Free].Callback = Callback;
  *NotifyHandle = &mNotifications[Free];
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotifyHandle
  )
{
  UINTN  Index;

  if (NotifyHandle == &mNeverPressed) {
    return EFI_SUCCESS;
  }

  for (Index = 0; Index < ARRAY_SIZE (mNotifications); Index++) {
    if ((NotifyHandle == &mNotifications[Index]) && (mNotifications[Index].Callback != NULL)) {
      mNotifications[Index].Callback = NULL;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL  mTextIn = { Reset, ReadKey };
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  mTextInEx = {
  ResetEx, ReadKeyEx, NULL, SetState, RegisterKeyNotify, UnregisterKeyNotify
};

EFI_STATUS
EFIAPI
VitaProButtonsEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  EFI_EVENT   PollEvent;
  UINTN       Index;

  /* Ungate GPIO3 and its debounce clock. */
  MmioWrite32 (CRU_CLKGATE_CON (18), BIT19 | BIT20);
  for (Index = 0; Index < ARRAY_SIZE (mButtons); Index++) {
    GpioPinSetDirection (BUTTON_BANK, mButtons[Index].Pin, GPIO_PIN_INPUT);
    GpioPinSetPull (BUTTON_BANK, mButtons[Index].Pin, GPIO_PIN_PULL_UP);
    GpioPinSetFunction (BUTTON_BANK, mButtons[Index].Pin, 0);
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, WaitForKey, NULL, &mTextIn.WaitForKey);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mTextInEx.WaitForKeyEx = mTextIn.WaitForKey;
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollButtons, NULL, &PollEvent);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mTextIn.WaitForKey);
    return Status;
  }

  Status = gBS->SetTimer (PollEvent, TimerPeriodic, POLL_PERIOD_100NS);
  if (!EFI_ERROR (Status)) {
    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle,
                    &gEfiDevicePathProtocolGuid, &mDevicePath,
                    &gEfiSimpleTextInProtocolGuid, &mTextIn,
                    &gEfiSimpleTextInputExProtocolGuid, &mTextInEx,
                    &gEfiConsoleInDeviceGuid, NULL,
                    NULL
                    );
  }

  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (PollEvent);
    gBS->CloseEvent (mTextIn.WaitForKey);
  }

  return Status;
}
