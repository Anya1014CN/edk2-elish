/** @file
  Novatek NT36523 SRAM boot and single-contact input for elish.

  Hardware reference: Novatek's Android nt36523 driver and lgs3137's elish-touch.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "ElishTouch.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/TimerLib.h>

#define NVT_RESET           0x03F0FEU
#define NVT_FAST_READ       0x03F310U
#define NVT_ENGINEERING_RST 0x7FFF80U
#define NVT_TRIM_ID         0x03F004U
#define NVT_OLD_TRIM_ID     0x01F64EU
#define NVT_EVENT_BUFFER    0x02FE00U
#define NVT_HOST_COMMAND    (NVT_EVENT_BUFFER + 0x50U)
#define NVT_RESET_STATE     (NVT_EVENT_BUFFER + 0x60U)
#define NVT_RESET_REK       0xA1U
#define NVT_REK_FINISHED    0xA2U
#define NVT_RESET_MAX       0xAFU
#define NVT_FW_INFO         (NVT_EVENT_BUFFER + 0x78U)
#define NVT_BOOT_READY      0x03F10DU
#define NVT_AUTO_COPY       0x03F7E8U
#define NVT_COPY_STATUS     0x03F7F1U
#define NVT_CRC_ENABLE      0x03F30EU
#define NVT_CRC_RESULT      0x03F133U
#define NVT_MAX_ADDRESS     0x7FFFFFU
#define NVT_POINT_BYTES     65U
#define NVT_CONTACTS        10U
#define NVT_PARTITIONS      32U
#define NVT_CHUNK           (ELISH_SPI_MAX_TRANSFER - 1)
#define NVT_INFO_START      0x30U
#define NVT_INFO_BYTES      16U

typedef struct {
  UINT32  Offset;
  UINT32  Address;
  UINT32  LastByte;
  UINT32  Crc;
} NVT_PARTITION;

typedef struct {
  UINT32  Destination;
  UINT32  Length;
  UINT32  Checksum;
} NVT_CRC_BANK;

STATIC CONST NVT_CRC_BANK mCrcBanks[] = {
  { 0x03F128U, 0x03F118U, 0x03F100U },  // ILM
  { 0x03F12CU, 0x03F130U, 0x03F104U },  // DLM
};

STATIC
EFI_STATUS
SetPage (
  IN UINT32  Address
  )
{
  UINT8 Tx[] = { 0xFF, (UINT8)(Address >> 15), (UINT8)(Address >> 7) };
  return ElishSpiTransfer (Tx, NULL, sizeof (Tx));
}

STATIC
EFI_STATUS
ReadRegister (
  IN UINT32  Address,
  OUT UINT8  *Data,
  IN UINTN   Length
  )
{
  UINT8       Tx[NVT_POINT_BYTES + 2] = { 0 };
  UINT8       Rx[sizeof (Tx)];
  EFI_STATUS  Status;

  if (Length > NVT_POINT_BYTES) {
    return EFI_INVALID_PARAMETER;
  }

  Status = SetPage (Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Tx[0] = (UINT8)(Address & 0x7FU);
  Status = ElishSpiTransfer (Tx, Rx, Length + 2);
  if (!EFI_ERROR (Status)) {
    CopyMem (Data, Rx + 2, Length);
  }

  return Status;
}

STATIC
EFI_STATUS
WriteRegister (
  IN UINT32       Address,
  IN CONST UINT8  *Data,
  IN UINTN        Length
  )
{
  UINT8       Tx[ELISH_SPI_MAX_TRANSFER];
  EFI_STATUS  Status;

  if (Length > NVT_CHUNK) {
    return EFI_INVALID_PARAMETER;
  }

  Status = SetPage (Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Tx[0] = (UINT8)(Address & 0x7FU) | 0x80U;
  CopyMem (Tx + 1, Data, Length);
  return ElishSpiTransfer (Tx, NULL, Length + 1);
}

STATIC
EFI_STATUS
WriteValue (
  IN UINT32  Address,
  IN UINT32  Value,
  IN UINTN   Length
  )
{
  UINT8 Data[4];

  WriteUnaligned32 ((UINT32 *)Data, Value);
  return WriteRegister (Address, Data, Length);
}

STATIC
EFI_STATUS
BootloaderReset (
  VOID
  )
{
  EFI_STATUS Status;

  Status = WriteValue (NVT_RESET, 0x69, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MicroSecondDelay (5000);
  return WriteValue (NVT_FAST_READ, 0, 1);
}

STATIC
EFI_STATUS
IdentifyController (
  VOID
  )
{
  CONST UINT32  TrimAddresses[] = { NVT_TRIM_ID, NVT_OLD_TRIM_ID };
  EFI_STATUS    Status;
  UINT8         Id[6];

  Status = WriteValue (NVT_ENGINEERING_RST, 0x5A, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MicroSecondDelay (11000);
  for (UINTN Index = 0; Index < ARRAY_SIZE (TrimAddresses); Index++) {
    for (UINTN Attempt = 0; Attempt < 3; Attempt++) {
      Status = BootloaderReset ();
      if (EFI_ERROR (Status)) {
        return Status;
      }

      Status = ReadRegister (TrimAddresses[Index], Id, sizeof (Id));
      if (EFI_ERROR (Status)) {
        return Status;
      }

      if ((Id[3] == 0x23) && (Id[4] == 0x65) && (Id[5] == 0x03)) {
        return EFI_SUCCESS;
      }
    }
  }

  DEBUG ((DEBUG_ERROR, "ElishTouch: unsupported NT36523 trim ID %02x %02x %02x\n", Id[3], Id[4], Id[5]));
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ParseFirmware (
  IN CONST UINT8     *Image,
  IN UINTN           ImageSize,
  OUT NVT_PARTITION  *Parts,
  OUT UINTN          *Count,
  OUT BOOLEAN        *Cascade
  )
{
  UINT32       HeaderEnd;
  UINTN        FirstInfoEnd;
  UINTN        InfoCount;
  UINTN        OverlayCount;
  BOOLEAN      FoundHeader;
  CONST UINT8  *Record;

  if ((ImageSize < 4096) || (ImageSize > 0x100000) ||
      (CompareMem (Image + ImageSize - 3, "NVT", 3) != 0)) {
    return EFI_COMPROMISED_DATA;
  }

  HeaderEnd = ReadUnaligned32 ((CONST UINT32 *)Image);
  *Cascade = (Image[0x20] & BIT1) != 0;
  FirstInfoEnd = *Cascade ? HeaderEnd / 2 : HeaderEnd;
  if ((HeaderEnd >= ImageSize) || (FirstInfoEnd < NVT_INFO_START) ||
      (((FirstInfoEnd | HeaderEnd) & (NVT_INFO_BYTES - 1)) != 0)) {
    return EFI_COMPROMISED_DATA;
  }

  InfoCount = (FirstInfoEnd - NVT_INFO_START) / NVT_INFO_BYTES + (*Cascade ? 1 : 0);
  OverlayCount = ((Image[0x28] & BIT4) != 0) ? (Image[0x28] & 0xFU) : 0;
  *Count = ARRAY_SIZE (mCrcBanks) + InfoCount + OverlayCount;
  if (*Count > NVT_PARTITIONS) {
    return EFI_COMPROMISED_DATA;
  }

  FoundHeader = FALSE;
  for (UINTN Index = 0; Index < *Count; Index++) {
    NVT_PARTITION *Part = &Parts[Index];

    if (Index < ARRAY_SIZE (mCrcBanks)) {
      Record = Image + 12 * Index;
      Part->Offset = ReadUnaligned32 ((CONST UINT32 *)Record);
      Part->Address = ReadUnaligned32 ((CONST UINT32 *)(Record + 4));
      Part->LastByte = ReadUnaligned32 ((CONST UINT32 *)(Record + 8));
      Part->Crc = ReadUnaligned32 ((CONST UINT32 *)(Image + 0x18 + 4 * Index));
      if (Part->LastByte == 0) {
        return EFI_COMPROMISED_DATA;
      }
    } else {
      UINTN InfoIndex = Index - ARRAY_SIZE (mCrcBanks);

      if (InfoIndex < InfoCount) {
        if (*Cascade && (InfoIndex == InfoCount - 1)) {
          Record = Image + HeaderEnd - NVT_INFO_BYTES;
        } else {
          if (FoundHeader) {
            return EFI_COMPROMISED_DATA;
          }

          Record = Image + NVT_INFO_START + NVT_INFO_BYTES * InfoIndex;
        }
      } else {
        UINTN Offset = Parts[1].Offset + NVT_INFO_BYTES * (InfoIndex - InfoCount);
        if (Offset > ImageSize - NVT_INFO_BYTES) {
          return EFI_COMPROMISED_DATA;
        }

        Record = Image + Offset;
      }

      Part->Address = ReadUnaligned32 ((CONST UINT32 *)Record);
      Part->LastByte = ReadUnaligned32 ((CONST UINT32 *)(Record + 4));
      Part->Offset = ReadUnaligned32 ((CONST UINT32 *)(Record + 8));
      Part->Crc = ReadUnaligned32 ((CONST UINT32 *)(Record + 12));
      FoundHeader = (Part->Offset < HeaderEnd) && (Part->LastByte != 0);
    }

    // The header stores an inclusive last byte. Zero marks an unused record.
    if ((Part->LastByte != 0) &&
        ((Part->Offset >= ImageSize) || (Part->LastByte >= ImageSize - Part->Offset) ||
         (Part->Address > NVT_MAX_ADDRESS) || (Part->LastByte > NVT_MAX_ADDRESS - Part->Address))) {
      return EFI_COMPROMISED_DATA;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ConfigureCrcBank (
  IN CONST NVT_CRC_BANK   *Bank,
  IN CONST NVT_PARTITION  *Part
  )
{
  EFI_STATUS Status;

  Status = WriteValue (Bank->Destination, Part->Address, 3);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WriteValue (Bank->Length, Part->LastByte, 3);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return WriteValue (Bank->Checksum, Part->Crc, 4);
}

STATIC
EFI_STATUS
WaitRegister (
  IN UINT32  Address,
  IN UINT8   Min,
  IN UINT8   Max,
  IN UINTN   Retries,
  IN UINTN   Delay
  )
{
  UINT8       Value;
  EFI_STATUS  Status;

  for (UINTN Attempt = 0; Attempt < Retries; Attempt++) {
    Status = ReadRegister (Address, &Value, 1);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if ((Value >= Min) && (Value <= Max)) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (Delay);
  }

  DEBUG ((DEBUG_ERROR, "ElishTouch: register %06x did not become ready\n", Address));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DownloadFirmware (
  IN CONST UINT8          *Image,
  IN CONST NVT_PARTITION  *Parts,
  IN UINTN                Count,
  IN BOOLEAN              Cascade
  )
{
  EFI_STATUS  Status;
  UINT8       Value;

  Status = BootloaderReset ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN Index = 0; Index < ARRAY_SIZE (mCrcBanks); Index++) {
    Status = ConfigureCrcBank (&mCrcBanks[Index], &Parts[Index]);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  if (Cascade) {
    Status = WriteValue (NVT_AUTO_COPY, 0x69, 1);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  for (UINTN Index = 0; Index < Count; Index++) {
    CONST NVT_PARTITION *Part = &Parts[Index];
    if (Part->LastByte == 0) {
      continue;
    }

    for (UINT32 Offset = 0; Offset <= Part->LastByte; Offset += NVT_CHUNK) {
      UINT32 Length = MIN (NVT_CHUNK, Part->LastByte + 1 - Offset);
      Status = WriteRegister (Part->Address + Offset, Image + Part->Offset + Offset, Length);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }
  }

  if (Cascade) {
    Status = WaitRegister (NVT_COPY_STATUS, 0, 0, 200, 1000);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Status = ReadRegister (NVT_CRC_ENABLE, &Value, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WriteValue (NVT_CRC_ENABLE, Value | BIT7, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WriteValue (NVT_RESET_STATE, 0, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WriteValue (NVT_HOST_COMMAND, 0xAE, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WriteValue (NVT_BOOT_READY, 1, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MicroSecondDelay (5000);
  Status = WaitRegister (NVT_RESET_STATE, NVT_RESET_REK, NVT_RESET_MAX, 50, 10000);
  if (EFI_ERROR (Status) && !EFI_ERROR (ReadRegister (NVT_CRC_RESULT, &Value, 1))) {
    DEBUG ((DEBUG_ERROR, "ElishTouch: firmware boot failed, CRC status %02x\n", Value));
  }

  return Status;
}

STATIC
EFI_STATUS
ReadFirmwareInfo (
  OUT UINT8  *Info,
  IN UINTN   Length
  )
{
  EFI_STATUS Status;

  Status = ReadRegister (NVT_FW_INFO, Info, Length);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (((Info[0] ^ Info[1]) != 0xFF) || (Info[0] == 0) || (Info[0] == 0xFF)) {
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ElishTouchCheckFirmware (
  VOID
  )
{
  UINT8 Version[2];

  return ReadFirmwareInfo (Version, sizeof (Version));
}

EFI_STATUS
ElishTouchStart (
  IN CONST UINT8  *Firmware,
  IN UINTN        FirmwareSize
  )
{
  EFI_STATUS     Status;
  NVT_PARTITION  Parts[NVT_PARTITIONS];
  UINTN          Count;
  BOOLEAN        Cascade;
  UINT8          Info[8];

  Status = ParseFirmware (Firmware, FirmwareSize, Parts, &Count, &Cascade);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = IdentifyController ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN Attempt = 0; Attempt < 2; Attempt++) {
    Status = DownloadFirmware (Firmware, Parts, Count, Cascade);
    if (!EFI_ERROR (Status)) {
      break;
    }

    DEBUG ((DEBUG_ERROR, "ElishTouch: NT36523 download attempt %u: %r\n", (UINT32)Attempt + 1, Status));
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  // REK means baseline calibration has started. Give it time to finish
  // before the input poller interprets blank coordinate frames as a fault.
  Status = WaitRegister (NVT_RESET_STATE, NVT_REK_FINISHED, NVT_RESET_MAX, 30, 10000);
  if (EFI_ERROR (Status) && (Status != EFI_TIMEOUT)) {
    return Status;
  }

  Status = ReadFirmwareInfo (Info, sizeof (Info));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((DEBUG_INFO, "ElishTouch: NT36523 firmware %02x ready (%u x %u)\n",
          Info[0], (Info[4] << 8) | Info[5], (Info[6] << 8) | Info[7]));
  return EFI_SUCCESS;
}

EFI_STATUS
ElishTouchRead (
  IN OUT UINT8  *Contact,
  OUT UINT16    *X,
  OUT UINT16    *Y
  )
{
  UINT8       Frame[NVT_POINT_BYTES];
  UINT8       Sum;
  UINT8       NextContact;
  BOOLEAN     Uniform;
  BOOLEAN     EsdReset;
  BOOLEAN     Watchdog;
  EFI_STATUS  Status;

  Status = ReadRegister (NVT_EVENT_BUFFER, Frame, sizeof (Frame));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // The elish idle lockup can return a repeated byte even with valid FWINFO.
  Uniform = TRUE;
  EsdReset = TRUE;
  Watchdog = TRUE;
  for (UINTN Index = 0; Index < 8; Index++) {
    Uniform = Uniform && (Frame[Index] == Frame[0]);
    if (Index < 6) {
      EsdReset = EsdReset && (Frame[Index] == 0x77);
      Watchdog = Watchdog && ((Frame[Index] == 0xFD) || (Frame[Index] == 0xFE));
    }
  }

  if (EsdReset || Watchdog) {
    return EFI_DEVICE_ERROR;
  }

  if (Uniform) {
    if (Frame[0] != 0xFF) {
      return EFI_DEVICE_ERROR;
    }

    *Contact = 0;
    return EFI_SUCCESS;
  }

  Sum = 0;
  for (UINTN Index = 0; Index < ARRAY_SIZE (Frame); Index++) {
    Sum = (UINT8)(Sum + Frame[Index]);
  }

  if (Sum != 0) {
    return EFI_CRC_ERROR;
  }

  NextContact = 0;
  for (UINTN Index = 0; Index < NVT_CONTACTS; Index++) {
    CONST UINT8 *Point = Frame + 6 * Index;
    UINT8 Id = Point[0] >> 3;
    UINT8 State = Point[0] & 7;
    UINT16 PointX = (UINT16)((Point[1] << 4) | (Point[3] >> 4));
    UINT16 PointY = (UINT16)((Point[2] << 4) | (Point[3] & 0xF));

    if ((Id == 0) || (Id > NVT_CONTACTS) || ((State != 1) && (State != 2)) ||
        (PointX > ELISH_TOUCH_MAX_X + 1) || (PointY > ELISH_TOUCH_MAX_Y + 1)) {
      continue;
    }

    if ((NextContact == 0) || (Id == *Contact)) {
      NextContact = Id;
      *X = MIN (PointX, ELISH_TOUCH_MAX_X);
      *Y = MIN (PointY, ELISH_TOUCH_MAX_Y);
    }

    if (Id == *Contact) {
      break;
    }
  }

  *Contact = NextContact;
  return EFI_SUCCESS;
}
