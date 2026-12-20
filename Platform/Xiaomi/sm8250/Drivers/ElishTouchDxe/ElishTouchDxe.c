/** @file
  Expose the elish touchscreen as a UEFI Absolute Pointer device.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "ElishTouch.h"

#include <Guid/EventGroup.h>
#include <Pi/PiFirmwareFile.h>
#include <Protocol/AbsolutePointer.h>

#include <Library/DebugLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define TOUCH_POLL_100NS  100000U
#define TOUCH_QUEUE_SIZE  16U
#define TOUCH_MAX_ERRORS  3U
#define TOUCH_RESET_AFTER 25U
#define TOUCH_IDLE_POLLS  250U
#define TOUCH_RECOVERY_COOLDOWN_POLLS  50U
#define TOUCH_RETRY_POLLS              100U

STATIC CONST EFI_GUID mFirmwareGuid = {
  0x33a82e6a, 0xa536, 0x4863, { 0x95, 0x5f, 0xf0, 0x64, 0xf6, 0xc0, 0xbb, 0x99 }
};

STATIC EFI_ABSOLUTE_POINTER_MODE mMode = {
  .AbsoluteMaxX = ELISH_TOUCH_MAX_X,
  .AbsoluteMaxY = ELISH_TOUCH_MAX_Y,
};

STATIC EFI_ABSOLUTE_POINTER_STATE mCurrent;
STATIC EFI_ABSOLUTE_POINTER_STATE mQueue[TOUCH_QUEUE_SIZE];
STATIC UINTN                      mHead;
STATIC UINTN                      mCount;
STATIC UINTN                      mErrors;
STATIC UINTN                      mIdlePolls;
STATIC UINTN                      mRetryPolls;
STATIC VOID                      *mFirmware;
STATIC UINTN                      mFirmwareSize;
STATIC UINT8                      mContact;
STATIC BOOLEAN                    mNeedsRecovery;
STATIC BOOLEAN                    mStopped;

STATIC
EFI_STATUS
EFIAPI
ResetPointer (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  EFI_TPL OldTpl;

  (VOID)This;
  (VOID)ExtendedVerification;
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  mHead = 0;
  mCount = 0;
  mContact = 0;
  mCurrent.ActiveButtons = 0;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GetPointerState (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  OUT EFI_ABSOLUTE_POINTER_STATE    *State
  )
{
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  (VOID)This;
  if (State == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  Status = EFI_NOT_READY;
  if (mCount != 0) {
    *State = mQueue[mHead];
    mHead = (mHead + 1) % TOUCH_QUEUE_SIZE;
    mCount--;
    Status = EFI_SUCCESS;
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mPointer = {
  .Reset    = ResetPointer,
  .GetState = GetPointerState,
  .Mode     = &mMode,
};

STATIC
VOID
EFIAPI
WaitForInput (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Context;
  if (mCount != 0) {
    gBS->SignalEvent (Event);
  }
}

STATIC
VOID
EFIAPI
PollTouch (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;
  UINT32      Buttons;
  UINT16      X;
  UINT16      Y;

  (VOID)Event;
  (VOID)Context;
  if (mStopped) {
    return;
  }

  if (mRetryPolls != 0) {
    mRetryPolls--;
  }

  if (mNeedsRecovery) {
    if (mRetryPolls != 0) {
      return;
    }

    DEBUG ((DEBUG_INFO, "ElishTouch: reloading NT36523 firmware\n"));
    Status = ElishSpiConfigure ();
    if (!EFI_ERROR (Status)) {
      Status = ElishTouchStart (mFirmware, mFirmwareSize);
    } else {
      DEBUG ((DEBUG_ERROR, "ElishTouch: could not reconfigure SE4: %r\n", Status));
    }
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "ElishTouch: recovery failed: %r\n", Status));
      mRetryPolls = TOUCH_RETRY_POLLS;
    } else {
      mErrors = 0;
      mIdlePolls = 0;
      mNeedsRecovery = FALSE;
      mRetryPolls = TOUCH_RECOVERY_COOLDOWN_POLLS;
    }

    return;
  }

  X = (UINT16)mCurrent.CurrentX;
  Y = (UINT16)mCurrent.CurrentY;
  Status = ElishTouchRead (&mContact, &X, &Y);
  if (EFI_ERROR (Status)) {
    mIdlePolls = 0;
    mErrors++;
    if (mErrors < TOUCH_MAX_ERRORS) {
      return;
    }

    mContact = 0;
    mNeedsRecovery = mErrors >= TOUCH_RESET_AFTER;
  } else {
    mErrors = 0;
    if (mContact != 0) {
      mIdlePolls = 0;
    } else if (++mIdlePolls == TOUCH_IDLE_POLLS) {
      mIdlePolls = 0;
      mNeedsRecovery = EFI_ERROR (ElishTouchCheckFirmware ());
    }
  }

  Buttons = (mContact != 0) ? EFI_ABSP_TouchActive : 0;
  if ((Buttons == mCurrent.ActiveButtons) && (X == mCurrent.CurrentX) && (Y == mCurrent.CurrentY)) {
    return;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  mCurrent.CurrentX = X;
  mCurrent.CurrentY = Y;
  mCurrent.ActiveButtons = Buttons;
  if (mCount == TOUCH_QUEUE_SIZE) {
    mHead = (mHead + 1) % TOUCH_QUEUE_SIZE;
    mCount--;
  }

  mQueue[(mHead + mCount) % TOUCH_QUEUE_SIZE] = mCurrent;
  mCount++;
  gBS->RestoreTPL (OldTpl);
}

STATIC
VOID
EFIAPI
StopAtExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  mStopped = TRUE;
}

EFI_STATUS
EFIAPI
ElishTouchDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;
  EFI_EVENT   Timer;
  EFI_EVENT   Exit;

  (VOID)ImageHandle;
  (VOID)SystemTable;
  Status = GetSectionFromFv (&mFirmwareGuid, EFI_SECTION_RAW, 0, &mFirmware, &mFirmwareSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ElishTouch: firmware section: %r\n", Status));
    return Status;
  }

  Status = ElishSpiStart ();
  if (!EFI_ERROR (Status)) {
    Status = ElishTouchStart (mFirmware, mFirmwareSize);
  } else {
    DEBUG ((DEBUG_ERROR, "ElishTouch: QUP0 SE4 setup: %r\n", Status));
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ElishTouch: initialization failed: %r\n", Status));
    FreePool (mFirmware);
    ElishSpiStop ();
    return Status;
  }

  Timer = NULL;
  Exit = NULL;
  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, WaitForInput, NULL, &mPointer.WaitForInput);
  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTouch, NULL, &Timer);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEventEx (
                    EVT_NOTIFY_SIGNAL, TPL_NOTIFY, StopAtExitBootServices, NULL,
                    &gEfiEventExitBootServicesGuid, &Exit
                    );
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Timer, TimerPeriodic, TOUCH_POLL_100NS);
  }

  if (!EFI_ERROR (Status)) {
    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gEfiAbsolutePointerProtocolGuid, &mPointer, NULL);
  }

  if (EFI_ERROR (Status)) {
    if (Timer != NULL) {
      gBS->CloseEvent (Timer);
    }

    if (Exit != NULL) {
      gBS->CloseEvent (Exit);
    }

    if (mPointer.WaitForInput != NULL) {
      gBS->CloseEvent (mPointer.WaitForInput);
    }

    FreePool (mFirmware);
    ElishSpiStop ();
  }

  return Status;
}
