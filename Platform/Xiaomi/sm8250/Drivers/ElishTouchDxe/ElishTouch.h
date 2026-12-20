/** @file
  Xiaomi Pad 5 Pro touchscreen transport and controller interface.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef ELISH_TOUCH_H_
#define ELISH_TOUCH_H_

#include <Uefi.h>

#define ELISH_SPI_MAX_TRANSFER  257U
#define ELISH_TOUCH_MAX_X       1599U
#define ELISH_TOUCH_MAX_Y       2559U

EFI_STATUS
ElishSpiStart (
  VOID
  );

EFI_STATUS
ElishSpiConfigure (
  VOID
  );

VOID
ElishSpiStop (
  VOID
  );

EFI_STATUS
ElishSpiTransfer (
  IN CONST UINT8  *Tx,
  OUT UINT8       *Rx OPTIONAL,
  IN UINTN        Length
  );

EFI_STATUS
ElishTouchStart (
  IN CONST UINT8  *Firmware,
  IN UINTN        FirmwareSize
  );

EFI_STATUS
ElishTouchCheckFirmware (
  VOID
  );

EFI_STATUS
ElishTouchRead (
  IN OUT UINT8   *Contact,
  OUT UINT16     *X,
  OUT UINT16     *Y
  );

#endif
